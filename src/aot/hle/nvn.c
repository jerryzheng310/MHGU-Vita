// NVN entry points for the AOT slice: the names the game asks for through nvnBootstrapLoader or
// nvnDeviceGetProcAddress, bound to host functions that keep a real object graph and answer NVN protocol state.
//
// WHAT THIS IS.  A device, memory pools, buffers, textures, a window, syncs, queues and command buffers, each
// with a real lifetime: created by its Initialize, identified inside the guest by a handle, released by its
// Finalize.  Every call is counted, and the first call of each name is logged with its arguments, so the log
// states what the game asked for rather than what this slice wishes it asked for.
//
// WHAT THIS IS NOT.  There is no NVN renderer and no NVN-to-GXM translation layer in this file.  Draws are
// protocol no-ops, command memory is accounted but no command stream is encoded into it, and texel transfers
// are protocol no-ops.  Queue submission follows null-backend semantics: work is accepted, no GPU work is
// produced, and fences are satisfied immediately through the real SceEventFlag each sync owns.  Present only
// counts frames.  The native v64 renderer lives in gxm_scene.c and is not driven from here.
//
// WHY NO HOST POINTER IS EVER WRITTEN INTO GUEST MEMORY.  references/MHGURecomp/runtime/nvn/objects.c keeps
// its host object inside the guest blob (SET_HOST / HOST) and finds it again with G2H.  That is right there: it
// runs the game natively, so a guest address IS a host address.  It is wrong in this port.  Guest memory here
// is a set of sceKernel blocks behind the bridge in src/aot/include/aot_memory.h: a guest address is not a
// native address, it is only reachable through LD8/LD16/LD32/LD64 and ST8..ST64, or inside a borrow this
// thread opened, and a raw host pointer left in a guest object is a pointer the guest would dereference.  So:
//
//   * A guest NVN object holds a HANDLE at offset 0 -- (kind << 24) | (slot + 1), never a pointer and never 0.
//     It is written with one checked ST32 and read back with one checked LD32, and it is the only byte of the
//     guest's object this file ever touches.
//   * The state lives in the fixed static tables below, one per kind, never grown and never malloc'd:
//     device 1, memory pool 64, buffer 256, texture 1024, texture pool 16, window 4,
//     sync 64, command buffer 8, program 8192.  A full table is
//     a logged failure and an honest 0 for the NVNboolean-returning Initialize, not an overrun.
//   * A handle that does not validate (kind mismatch, slot past the table, slot not in use, or a value that is
//     not the handle that slot was given) is a logged failure: the call is counted, nothing is dereferenced,
//     and the entry point answers 0 / writes 0 through its out parameter rather than inventing a value.  The one
//     deliberate exception is nvnDeviceGetInteger, whose answers are fixed driver constants that do not depend
//     on any object (its own comment says so).
//   * Builders are not objects and have no handle: they are the guest's own structs, written and read field by
//     field with ST32/LD32/ST8/LD8 at the offsets the reference documents (device@0 flags@8 ...).  Only the low
//     word of an address field is used, because every address on this guest is 32 bits; SetDefaults zeroes both
//     halves first, so the high word is a real 0 and not stale guest bytes.
//
// Every NVN name in this file is spelled exactly as references/MHGURecomp/runtime/nvn/*.c spells it.  The names
// the task asked for that the reference does NOT define (this title evidently never imports them; they are here
// for the nvnDeviceGetProcAddress path) are: nvnDeviceBuilderCreate, nvnMemoryPoolBuilderCreate,
// nvnBufferBuilderCreate, nvnBufferBuilderSetSize, nvnBufferBuilderSetFlags, nvnTextureBuilderCreate,
// nvnTextureGetTextureID, nvnWindowBuilderCreate, nvnWindowBuilderSetNumBuffers, nvnWindowPresentTexture,
// nvnSyncIncrement, nvnCommandBufferBindElementBuffer, nvnCommandBufferBindVertexAttribFormat.  Each of those
// says in its own comment what it does and, where the reference's layout leaves no field to write, that the
// value is recorded in the log only.  nvnDeviceBuilderSetGraphicsPriority / SetFeatures / SetDefault /
// SetMaxTextureCount were asked for "if referenced": the reference references none of them (its device builder
// is the single flags word at offset 0), so defining them would be inventing entry points for a name this title
// never asks for; they are deliberately absent.  Likewise "nvnTextureBuilderSetSize" is the reference's three
// real names SetSize1D / SetSize2D / SetSize3D, which is what is defined below.
//
// THE UNIMPLEMENTED STUB.  A proc name with no implementation in this build is bound to one shared static
// nvn_unimplemented, which logs the name once and returns 0.  It exists because this project's hle_register is
// FATAL on a NULL implementation (runtime/dispatch.c: "hle_register: NULL name or implementation"), and an
// unimplemented proc is not a fatal condition; returning 0 for a getter we do not implement is the reference's
// own behaviour for a name it has no implementation for.  The seen table is the 256-entry bound proc table
// below: names are copied into it with a bounded byte copy, never strdup'd, and a name past its capacity is
// counted.
//
// Logging policy: one line per entry point name (the first call, with its arguments), plus the first draw and
// every 1000th -- never every one, because a frame of this game is thousands of draws and a per-draw line
// would make the log useless.  nvn_report() at the end of the file prints the counters; nothing in this slice
// calls it, and nothing else may be changed to call it.

/* Production keeps error reports and the actual capture/submit path.
 * Define MHGU_VERBOSE_PROBES=1 to collect per-call diagnostics. */
#ifndef MHGU_VERBOSE_PROBES
#define MHGU_VERBOSE_PROBES 0
#endif

#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>

#include <psp2/kernel/threadmgr/eventflag.h>
#include <psp2/kernel/threadmgr/thread.h>

#include "hle.h"
#include "os_mem.h"
#include "title_glyph_capture.h"
#include "title_gui_capture.h"
#include "../../platform/vita/title_font_atlas.h"
#include "../../platform/vita/title_player.h"
#include "../../platform/vita/title_texture_binding.h"
#include "../../runtime/sha256.h"
#include <psp2/io/fcntl.h>

// NVN sampler value state (64 bytes): 8 u32 (min/mag/wrap[3]/compare mode/compare func/reduction), 4 float
// (lod min/max/bias/max anisotropy) and 16 raw border bytes.  The bytes are the source's; no enum is rewritten.
typedef struct {
    uint32_t min_filter, mag_filter, wrap[3], compare_mode, compare_func, reduction;
    float lod_min, lod_max, lod_bias, max_aniso;
    uint32_t border[4];
} NvnSamplerState;
typedef char nvn_sampler_state_size[(sizeof(NvnSamplerState) == 64u) ? 1 : -1];
typedef char title_gui_sampler_state_size[(sizeof(TitleGuiSamplerState) == sizeof(NvnSamplerState)) ? 1 : -1];

// platform.h is deliberately not included here (see rt.h's note); the host clock is asked for by number,
// exactly as kernel.c does through its own include.
extern uint64_t plat_now_ns(void);

// Exported for a debug caller elsewhere in the process; no caller exists in this slice by design.
void nvn_report(void);

// ---- capacities, kinds and the handle encoding ----------------------------------------------------------
// A handle is what the guest keeps at offset 0 of its NVN object instead of a host pointer: the kind in the top
// byte and a 1-based slot below it, so 0 means "no object" and no handle can ever look like a host address.
#define NVN_HANDLE(kind, slot) (((uint32_t)(kind) << NVN_KIND_SHIFT) | ((uint32_t)(slot) + 1u))
#define NVN_KIND_SHIFT 24u
#define NVN_SLOT_MASK 0x00FFFFFFu
#define NVN_TEX_ID_MASK 0x000FFFFFu
#define NVN_TEXPOOL_MAX_COUNT 0x00100000u  // one past the largest id the packed texture handle can carry
#define NVN_SAMPLERPOOL_MAX_COUNT 4096u    // the 12-bit samplerID range; entries are host value copies

#define NVN_KIND_DEVICE 1u
#define NVN_KIND_POOL 2u
#define NVN_KIND_BUFFER 3u
#define NVN_KIND_TEXTURE 4u
#define NVN_KIND_WINDOW 5u
#define NVN_KIND_SYNC 6u
#define NVN_KIND_CMDBUF 7u
#define NVN_KIND_TEXPOOL 8u  // descriptor identity: never a GPU address, a host pointer or a descriptor read
#define NVN_KIND_PROGRAM 9u  // opaque program lifetime; never a host pointer or a shader-code address
#define NVN_KIND_QUEUE 10u   // queue lifetime; never a host pointer, native UID or queue descriptor
#define NVN_KIND_SAMPLER 11u       // sampler lifetime; guest +0 is an opaque handle, state is host-side
#define NVN_KIND_SAMPLERPOOL 12u   // sampler descriptor identity; never a GPU address or descriptor payload

#define NVN_MAX_DEVICES 1u     // NVN has exactly one device, so one record, and a second Initialize is a re-init
#define NVN_MAX_POOLS 64u
#define NVN_MAX_BUFFERS 32768u  // one root SPK load keeps 12,614..18,925 shader-data buffers alive (bind-map v21 +
                                  // descriptor census v10); full-table failure stays an honest false, never a fake handle
#define NVN_MAX_TEXTURES 1024u  // the game streams textures; 1024 live textures is the bound this build keeps
#define NVN_MAX_WINDOWS 4u
#define NVN_MAX_SYNCS 64u
#define NVN_MAX_CMDBUFS 8u
#define NVN_MAX_QUEUES 4u  // local fixed-BSS policy, not an NVN SDK limit
#define NVN_MAX_SAMPLERS 4096u
#define NVN_MAX_SAMPLERPOOLS 16u
#define NVN_MAX_SAMPLERREGS 4096u

// Queue handles carry a generation as well as a slot, so a stale guest word cannot name a later queue that
// reuses the same slot.  The kind remains in the top byte; the low bits are the slot.
#define NVN_QUEUE_SLOT_BITS 2u
#define NVN_QUEUE_SLOT_MASK ((1u << NVN_QUEUE_SLOT_BITS) - 1u)
#define NVN_QUEUE_GENERATION_MASK 0x3FFFFFu
#define NVN_QUEUE_HANDLE(slot, gen)                                                                     \
    (((uint32_t)NVN_KIND_QUEUE << NVN_KIND_SHIFT) |                                                  \
     (((gen) & NVN_QUEUE_GENERATION_MASK) << NVN_QUEUE_SLOT_BITS) | (slot))
typedef char nvn_queue_slot_bits_match[(1u << NVN_QUEUE_SLOT_BITS) == NVN_MAX_QUEUES ? 1 : -1];

// Sync handles use the same top-byte kind, but a 16-bit generation and an 8-bit slot so a stale guest word can
// never name a later sync after a slot is recycled.  NVN_MAX_SYNCS is 64, so the 8-bit slot holds slot+1.
#define NVN_SYNC_SLOT_BITS 8u
#define NVN_SYNC_SLOT_MASK ((1u << NVN_SYNC_SLOT_BITS) - 1u)
#define NVN_SYNC_GENERATION_MASK 0xFFFFu
#define NVN_SYNC_HANDLE(slot, gen)                                                                  \
    (((uint32_t)NVN_KIND_SYNC << NVN_KIND_SHIFT) |                                                 \
     (((gen) & NVN_SYNC_GENERATION_MASK) << NVN_SYNC_SLOT_BITS) | (((slot) + 1u) & NVN_SYNC_SLOT_MASK))
typedef char nvn_sync_slot_bits_match[(1u << NVN_SYNC_SLOT_BITS) > NVN_MAX_SYNCS ? 1 : -1];
#define NVN_MAX_TEXPOOLS 16u
#define NVN_MAX_PROGRAMS 8192u  // local preload policy, not an SDK limit; fixed BSS, never malloc'd per program
#define NVN_MAX_VSTREAMS 16u  // NVN's vertex stream bound; a bind past it is refused and logged
#define NVN_MAX_WINDOW_TEX 8u
#define NVN_TEX_STAGES 6u  // reference exec.c:695 tex[6][32]; this is the array's first index, not a stage mask
#define NVN_TEX_SLOTS 32u
#define NVN_PROG_STAGES 6u  // reference objects.c stage_mask: 1u << stage, stages 0..5
#define NVN_PROGRAM_HEADER_BYTES 0x80u  // 0x30 marker + 0x50 SPH, the only source header bytes read here
#define NVN_UBO_STAGES 6u   // reference exec.c:694 ubuf[6][18]
#define NVN_UBO_SLOTS 18u   // slot 0..17, not a program stage mask
#define NVN_SBO_SLOTS 16u   // reference exec.c:698 sbuf[6][16]: storage-buffer slots per shader stage
#define NVN_IMG_SLOTS 8u    // reference exec.c:699 img[6][8]: image slots per shader stage
#define NVN_TEXTUREVIEW_BYTES 0x28u  // reference nvn.h: NvnTextureView is 0x28 bytes (our guest view layout)
#define NVN_COPY_REGION_BYTES 24u    // reference nvn.h: TexRef.region is int32_t[6] = 24 bytes
#define NVN_RT_COLORS 8u

// Original title frame seams: the SetRenderTargets BLX returns to 0xdc1204, and the exact
// nvnWindowAcquireTexture BLX at 0xa6a2e4 returns to 0xa6a2e8.  The owner layout offsets are
// read only as checked guest fields; no native pointer is involved.
#define NVN_TITLE_GUI_RT_LR 0xDC1204u
#define NVN_TITLE_GUI_ACQUIRE_LR 0xA6A2E8u
#define NVN_TITLE_GUI_OWNER_OFF 0x34100u
#define NVN_TITLE_GUI_WINDOW_OFF 0x4740u
#define NVN_TITLE_GUI_SYNC_OFF 0x4700u
#define NVN_TITLE_GUI_SLOT_OFF 0x46FCu
#define NVN_TITLE_GUI_LOW_TABLE_OFF 0x48C0u
#define NVN_TITLE_GUI_LOW_SAVED_OFF 0x48CCu
#define NVN_TITLE_GUI_SLOT_SAVED_OFF 0x48D0u
#define NVN_TITLE_GUI_LOW_TEXTURE_OFF 0x3Cu

#define NVN_NAME_MAX 64u  // a proc name buffer: the longest NVN name this title asks for is well under this
#define NVN_PROC_MAX 256u  // the seen table: one entry per distinct proc name, no strdup

// ---- records (host-side; the guest never sees any of this) ----------------------------------------------
// Every record starts with used / handle / guest / id, which is what the table helpers below rely on.  `guest`
// is the address of the guest object blob this record was made for; it is an identity only and is never
// dereferenced.
typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t flags;  // nvnDeviceBuilderSetFlags's value, as the builder held it
} NvnDevice;

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t device;  // the builder's device word, verbatim (identity only, never dereferenced)
    uint32_t size, flags;
    uint64_t storage;  // GPU address of the pool's storage: in this port that is the guest address it was given
} NvnPool;

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t pool, pool_guest;  // the memory-pool handle and its guest object identity
    uint64_t pool_id;           // the parent memory pool's host lifetime id at Initialize
    uint32_t offset, size;
    uint64_t address;  // GPU address == the pool's storage + offset (the reference's rule: GPU == guest address)
} NvnBuffer;

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t target, format, flags, width, height, depth, levels, samples;
    uint32_t stride;             // builder+0x30's low word, as Initialize read it (source default 0)
    uint32_t pool, pool_guest;  // the memory-pool handle and its guest object identity
    uint64_t pool_id;           // the parent memory pool's host lifetime id at Initialize
    uint32_t offset;
    uint64_t address;
    uint8_t swizzle[4];           // builder+0x28..0x2B raw bytes, source default 2,3,4,5
    uint32_t depth_stencil_mode;  // builder+0x2C raw word, source default 0
} NvnTexture;

// Sparse identities of unviewed full-resolution textures for the title composite.
// No guest descriptor bytes or native handles are exposed to the GUI renderer.
#define NVN_TITLE_SOURCES 32u
typedef struct {
    uint32_t slot, handle;
    uint64_t lifetime;
} NvnTitleSource;
static uint64_t g_title_pool_generation;

// A texture pool is descriptor identity only.  The parent memory pool, offset and count are kept so the getters
// and lifetime checks can prove the pool still belongs to a live memory pool; descriptor_va is the parent
// storage + offset and is NEVER read (no 32-byte entry layout is assumed here).
typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint64_t title_generation;
    NvnTitleSource title_sources[NVN_TITLE_SOURCES];
    uint32_t parent_memory_pool_handle;
    uint32_t parent_memory_pool_guest;
    uint64_t parent_memory_pool_id;
    uint32_t offset, count;
    uint64_t descriptor_va;
} NvnTexPool;

// A sampler object holds only the 64-byte value state; the guest object's +0 word is its opaque handle.
typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    NvnSamplerState state;
} NvnSampler;

// A sampler pool is descriptor identity only.  Its parent/offset/count and descriptor_va are checked and kept
// for lifetime; no 32-byte guest compiled entry is read or written.  generation changes on Initialize/Finalize/
// reinit, so a stale pool identity can never be mistaken for a later lifetime of the same slot.
typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t parent_memory_pool_handle;
    uint32_t parent_memory_pool_guest;
    uint64_t parent_memory_pool_id;
    uint32_t offset, count;
    uint64_t descriptor_va;
    uint64_t generation;
} NvnSamplerPool;

// One (pool, samplerID) registration: a value copy of the source state plus an entry revision.  Replacing an
// entry only changes the newest value; an already published submission keeps its frozen profile.
typedef struct {
    bool used;
    uint32_t pool_handle;
    int32_t id;
    uint32_t sampler_handle;
    uint32_t sampler_guest;
    uint64_t entry_revision;
    NvnSamplerState state;
} NvnSamplerRegistration;

typedef struct {
    bool used;
    bool pending_clear;  // Finalize intent: checked guest +0 clear failed/partial; retry only by guest identity
    uint32_t handle, guest;
    uint64_t id;
    uint32_t num, active, interval, next;
    uint32_t native_window;  // builder+8 opaque guest value, never a SceUID
    uint32_t textures[NVN_MAX_WINDOW_TEX];  // the guest texture pointers the builder's array held, verbatim
    uint32_t tex_handle[NVN_MAX_WINDOW_TEX];
    uint64_t tex_id[NVN_MAX_WINDOW_TEX];
    uint32_t tex_format[NVN_MAX_WINDOW_TEX], tex_width[NVN_MAX_WINDOW_TEX], tex_height[NVN_MAX_WINDOW_TEX];
    uint32_t tex_depth[NVN_MAX_WINDOW_TEX], tex_levels[NVN_MAX_WINDOW_TEX], tex_samples[NVN_MAX_WINDOW_TEX];
    uint32_t slot_state[NVN_MAX_WINDOW_TEX];
    bool ever_copy[NVN_MAX_WINDOW_TEX];
    uint64_t last_copy_seq[NVN_MAX_WINDOW_TEX];
    uint32_t last_source_write_queue[NVN_MAX_WINDOW_TEX];
    uint64_t last_source_write_seq[NVN_MAX_WINDOW_TEX];
    int32_t crop[4];
} NvnWindow;

#define NVN_WINDOW_SLOT_FREE 0u
#define NVN_WINDOW_SLOT_ACQUIRED 1u
#define NVN_WINDOW_SLOT_COPY_PENDING 2u

#define NVN_SYNC_PHASE_LIVE 1u
#define NVN_SYNC_PHASE_FINALIZING 2u
#define NVN_SYNC_PHASE_DELETE_PENDING 3u
#define NVN_SYNC_PHASE_RELEASED_PENDING_GUEST_CLEAR 4u
#define NVN_SYNC_SRC_NONE 0u
#define NVN_SYNC_SRC_QUEUE_GPU 1u
#define NVN_SYNC_SRC_QUEUE_IDLE 2u
#define NVN_SYNC_SRC_WINDOW_COPY_IDLE 3u
#define NVN_SYNC_SRC_WINDOW_COPY_FINISHED 4u
#define NVN_SYNC_WAIT_RESULT_FAILED 3u
#define NVN_SYNC_FLAGS_FLUSH_FOR_CPU_BIT 1u

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t generation;
    uint32_t phase;
    bool published;      // guest +0 held this exact handle when the write succeeded
    bool event_owned;    // event_uid is a live SceEventFlag, including UID 0
    bool event_busy;     // one Set/Clear or Poll owns the native event at a time
    SceUID event_uid;
    uint32_t pins;       // HLE calls retaining this record; Finalize never deletes while nonzero
    uint32_t signal_revision;  // nonzero, never wrapped; rearm/ABA epoch
    uint32_t source_kind;
    uint32_t proof_queue_handle;
    uint32_t proof_queue_guest;
    uint64_t proof_queue_id;
    uint64_t proof_seq;
    uint32_t proof_window_handle, proof_window_guest;
    uint64_t proof_window_id;
    uint32_t proof_texture_handle, proof_texture_guest;
    uint64_t proof_texture_id;
    uint64_t proof_copy_seq;
    uint32_t proof_source_write_queue;
    uint64_t proof_source_write_seq;
    uint32_t waits;      // nvnSyncWait/QueueWaitSync diagnostic count
} NvnSync;

// Host-only queue record.  `handle` is the opaque guest word's full value (kind+generation+slot); `guest` is
// the guest object's identity only.  No native pointer, SceUID or guest private offset is kept in the guest
// blob.  The submission counters describe accepted work; the null backend produces no GPU completion.
typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t generation;
    uint32_t phase;
    bool published;  // guest +0 actually holds this handle; false while unpublished/pending
    uint64_t device_id;  // live device lifetime at claim; a retry must match it
    uint32_t device_guest;
    uint32_t flags;
    uint32_t cmd_size, compute_size, control_size;
    uint64_t queue_mem, queue_mem_size;
    uint32_t flush_threshold, priority;
    bool have_submission;
    bool last_submit_ok;
    bool last_submit_empty;
    bool completed_valid;
    uint64_t last_submitted_seq;
    uint64_t completed_seq;
    uint32_t submit_count, completed_count;
} NvnQueue;

// One source-stage record in a host NvnProgram.  code_addr is the complete 64-bit address from NVNshaderData;
// control_va is the complete 32-bit guest VA.  constant_span_valid records only whether the raw constant range
// was readable at SetShaders; no constant byte is copied and no shader is compiled here.
typedef struct {
    uint64_t code_addr;
    uint32_t control_va;
    uint32_t const_offset, const_size;
    uint32_t stage;
    uint32_t header_bytes;
    uint32_t constant_span_valid;
} NvnProgramStage;

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint64_t source_epoch;  // content generation; lifetime id above distinguishes reinit
    NvnProgramStage stages[NVN_PROG_STAGES];
    uint32_t stage_mask;
    uint32_t stage_count;
    uint32_t source_metadata_accepted;
} NvnProgram;

// Raw NVNvertexStreamState and NVNbufferRange words kept as command-buffer protocol state.  No consumer reads
// them in this build; they are recorded exactly as the binds supplied them, with no layout guess.
typedef struct {
    uint32_t stride, divisor;
} NvnVertexStream;
typedef char nvn_vertex_stream_size[(sizeof(NvnVertexStream) == 8u) ? 1 : -1];

typedef struct {
    uint64_t address, size;
    uint32_t resolved, reserved;
} NvnVertexBuffer;
typedef char nvn_vertex_buffer_size[(sizeof(NvnVertexBuffer) == 24u) ? 1 : -1];

// Per-recording observation of the exact original SetRenderTargets call.  The raw guest values
// are recorded with the arrays; the NvnTexture handle/id pair is host-side only and is
// revalidated through tex_of at the draw.  No public handle or host pointer leaves nvn.c.
typedef struct {
    uint32_t valid;       // raw count/arrays were captured and the needed arrays were read
    uint32_t n;
    uint32_t colors, views, depth, depth_view;
    uint32_t first_color, first_view;
    uint32_t first_view_valid;
    uint8_t first_view_prefix[TITLE_GUI_VIEW_PREFIX_BYTES];
    uint32_t depth_view_valid;
    uint8_t depth_view_prefix[TITLE_GUI_VIEW_PREFIX_BYTES];
    uint32_t color_handle, color_guest;
    uint64_t color_id;
    uint32_t depth_handle, depth_guest;
    uint64_t depth_id;
} NvnRtObservation;

// Successful exact original nvnWindowAcquireTexture observation (window=owner+0x4740,
// sync=owner+0x4700, out=owner+0x46fc at 0xa6a2c8..0xa6a2e4).  The opaque window/texture
// handles and lifetime ids are retained only to revalidate the live table records at the draw;
// the exported receipt carries guest values, slot/token and texture metadata, never a handle.
typedef struct {
    uint64_t token;
    uint32_t owner, window_guest, out_guest;
    uint32_t window_handle;
    uint64_t window_id;
    uint32_t slot;
    uint32_t texture_guest, texture_handle;
    uint64_t texture_id;
} NvnWindowAcquireObservation;

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint64_t mem;       // current command-memory chunk (guest address)
    uint64_t mem_size;  // chunk size in bytes
    uint64_t mem_used;  // bytes accounted as written; always 0, because no command stream is encoded
    uint64_t start;     // opaque non-zero command handle returned by EndRecording
    uint64_t ctrl_mem;
    uint32_t ctrl_mem_size;
    uint32_t callback, callback_data;  // stored out-of-memory callback; never invoked in this build
    bool recording;
    bool recording_failed;  // an unsupported/malformed/write-failed command poisoned this recording
    bool finalize_pending;  // Finalize asked while a memory callback pinned this record
    uint32_t pins;          // callback pins; a pinned record is never cleared or reused
    uint32_t title_pool_handle;
    uint64_t title_pool_generation;
    uint32_t program;           // last bound program guest pointer, validated at BindProgram
    // Authoritative vertex state.  BindVertexAttribState and BindVertexStreamState replace the whole
    // [0,count) range and clear the historical slots above count; BindVertexBuffer(s) keep the complete
    // 64-bit address and size per stream.  The raw words are never decoded into a guessed layout.
    uint32_t attribs;                         // active count from the last BindVertexAttribState, 0..16
    uint32_t attrib_state[NVN_MAX_VSTREAMS];  // raw packed NVNvertexAttribState words
    uint32_t stream_count;                    // active count from the last BindVertexStreamState, 0..16
    NvnVertexStream stream[NVN_MAX_VSTREAMS];  // raw stride/divisor
    NvnVertexBuffer vb[NVN_MAX_VSTREAMS];      // complete 64-bit address/size
    uint32_t streams;  // high-water mark of vertex stream slots this buffer has bound
    uint32_t ib_addr, ib_format;
    uint64_t ib_addr64;    // full BindElementBuffer address; recorded only, no consumer in this build
    uint32_t ib_resolved;  // whether that recorded address is a readable 32-bit guest span
    int32_t viewport[4], scissor[4];
    bool viewport_set, scissor_set;
    // Separate fixed-function value receipt for the title draw.  The two fields above keep their
    // original behavior; this copy is only exported through TitleGuiLiveState and never decodes
    // the raw state blobs into GXM state.
    TitleGuiFixedState fixed;
    // Current recording's sampler observation.  Host-side protocol state only: no sampler
    // descriptor is compiled and no guest memory is touched by these fields.  The pool
    // identity is revalidated under g_lock when stored and again when the draw copies it;
    // the combined handle is the exact stage 1 / index 0 NVNtextureHandle value, not a
    // preset or a GXM sampler.
    uint32_t sampler_pool_valid;      // 1 only while the bound pool and parent are live
    uint32_t sampler_pool_guest;      // NVNsamplerPool guest object at SetSamplerPool
    uint32_t sampler_pool_handle;     // host sampler-pool handle at that observation
    uint64_t sampler_pool_generation; // pool generation at that observation
    uint64_t sampler_pool_id;         // pool lifetime id at that observation
    uint32_t samplerreg_index;        // 0 = not found; else g_samplerregs[index-1]
    uint64_t samplerreg_revision;     // entry_revision captured with that index
    uint32_t frag_sampler_valid;      // authoritative stage 1 / index 0 BindTexture(s)
    uint64_t frag_sampler_handle;     // exact combined NVNtextureHandle
    NvnRtObservation rt;              // exact 0xdc1204 SetRenderTargets receipt, cleared on Begin/Call/Copy
} NvnCmdBuf;

// Command recording repeatedly takes this short-lived table lock. Keep the
// queue submission mutex separate. Yield the CPU when another thread owns
// the table so the holder can run even on a lower-priority Vita thread.
static atomic_flag g_lock=ATOMIC_FLAG_INIT;
static inline void nvn_table_enter(void) {
    while (atomic_flag_test_and_set_explicit(&g_lock,memory_order_acquire))
        sceKernelDelayThread(30);
}
static inline void nvn_table_leave(void) {
    atomic_flag_clear_explicit(&g_lock,memory_order_release);
}
static uint64_t g_next_id = 1;  // the monotonically increasing debug id every record gets (1-based)
static NvnWindowAcquireObservation g_window_acquire;  // guarded by g_lock; zero token = unavailable
static uint64_t g_window_acquire_seq;                // guarded by g_lock; 0/never wraps into token 0

// Process-lifetime raw source device modes, guarded by g_lock.  references/MHGURecomp/runtime/nvn/objects.c:57-63
// has two plain static uint32_t values: C initializes both to 0, Set stores the raw r1 word, Get returns it, and
// device Initialize/Finalize do not reset it.  The reference has no per-device copy, so neither does this port.
// The `_set` words are this port's own observation of whether the setter ever ran; they do not alter either mode.
static uint32_t g_window_origin_mode;
static uint32_t g_window_origin_mode_set;
static uint32_t g_depth_mode;
static uint32_t g_depth_mode_set;

// ---- the per-kind tables and their two accessors --------------------------------------------------------
// FN(handle) validates kind, slot and identity and returns the record or NULL: a bad handle never reaches a
// dereference.  NEWFN(guest) takes the first free slot, zeroes it, and stamps handle/guest/id under the lock.
#define NVN_TABLE(T, NAME, N, KIND, FN, NEWFN)                                                 \
    static T g_##NAME[N];                                                                      \
    static T *FN(uint32_t handle) {                                                            \
        uint32_t slot = (handle & NVN_SLOT_MASK) - 1u;                                         \
        if ((handle >> NVN_KIND_SHIFT) != (KIND) || slot >= (N)) return NULL;                  \
        return g_##NAME[slot].used && g_##NAME[slot].handle == handle ? &g_##NAME[slot] : NULL; \
    }                                                                                          \
    static T *NEWFN(uint32_t guest) {                                                          \
        T *r = NULL;                                                                           \
        nvn_table_enter();                                                           \
        for (uint32_t i = 0; i < (N); i++)                                                     \
            if (!g_##NAME[i].used) { r = &g_##NAME[i]; break; }                                \
        if (r != NULL) {                                                                       \
            memset(r, 0, sizeof *r);                                                            \
            r->used = true;                                                                    \
            r->handle = NVN_HANDLE((KIND), (uint32_t)(r - g_##NAME));                          \
            r->guest = guest;                                                                  \
            r->id = g_next_id++;                                                               \
        }                                                                                      \
        nvn_table_leave();                                                         \
        return r;                                                                              \
    }

NVN_TABLE(NvnDevice, devices, NVN_MAX_DEVICES, NVN_KIND_DEVICE, dev_of, dev_new)
NVN_TABLE(NvnPool, pools, NVN_MAX_POOLS, NVN_KIND_POOL, pool_of, pool_new)
/* Shader package initialization creates thousands of objects. A slot is
 * either in a single guest bucket or on the recycle list. All mutations
 * take place under g_lock, including validation of the parent pool. */
enum { NVN_OBJECT_BUCKETS = 4096 };
typedef struct {
    uint16_t head[NVN_OBJECT_BUCKETS];
    uint16_t free_head, created;
} NvnIndex;
_Static_assert(NVN_MAX_BUFFERS < UINT16_MAX && NVN_MAX_PROGRAMS < UINT16_MAX,
               "index links store one-based slot numbers");

static uint32_t object_bucket(uint32_t guest) {
    return (guest * 2654435761u) >> 20;
}

static uint16_t object_claim(NvnIndex *index, uint16_t *links, uint32_t capacity, uint32_t guest) {
    uint16_t n = index->free_head;
    if (n) index->free_head = links[n - 1u];
    else if (index->created < capacity) n = ++index->created;
    else return 0;
    uint16_t *head = &index->head[object_bucket(guest)];
    links[n - 1u] = *head;
    *head = n;
    return n;
}

static void object_drop(NvnIndex *index, uint16_t *links, uint16_t n, uint32_t guest) {
    uint16_t *p = &index->head[object_bucket(guest)];
    while (*p && *p != n) p = &links[*p - 1u];
    if (!*p) return;
    *p = links[n - 1u];
    links[n - 1u] = index->free_head;
    index->free_head = n;
}

static NvnIndex buffer_index, program_index;
static uint16_t buffer_links[NVN_MAX_BUFFERS], program_links[NVN_MAX_PROGRAMS];
static NvnBuffer g_buffers[NVN_MAX_BUFFERS];

static NvnBuffer *buf_of(uint32_t handle) {
    uint32_t slot = (handle & NVN_SLOT_MASK) - 1u;
    if ((handle >> NVN_KIND_SHIFT) != NVN_KIND_BUFFER || slot >= NVN_MAX_BUFFERS) return NULL;
    NvnBuffer *b = &g_buffers[slot];
    return b->used && b->handle == handle ? b : NULL;
}

static void buffer_drop_locked(NvnBuffer *b) {
    object_drop(&buffer_index, buffer_links, (uint16_t)(b - g_buffers + 1), b->guest);
    b->used = false;
}

static NvnBuffer *buffer_new_locked(uint32_t guest) {
    if (g_next_id == UINT64_MAX) return NULL;
    uint16_t n = object_claim(&buffer_index, buffer_links, NVN_MAX_BUFFERS, guest);
    if (!n) return NULL;
    NvnBuffer *b = &g_buffers[n - 1u];
    memset(b, 0, sizeof *b);
    b->used = true;
    b->handle = NVN_HANDLE(NVN_KIND_BUFFER, n - 1u);
    b->guest = guest;
    b->id = g_next_id++;
    return b;
}
NVN_TABLE(NvnTexture, textures, NVN_MAX_TEXTURES, NVN_KIND_TEXTURE, tex_of, tex_new)
NVN_TABLE(NvnWindow, windows, NVN_MAX_WINDOWS, NVN_KIND_WINDOW, win_of, win_new)

// Sync is deliberately not the generic NVN_TABLE: that lookup checks only kind+slot, which would let a stale
// guest handle name a later sync after the slot was recycled.  This table checks the full generated handle.
static NvnSync g_syncs[NVN_MAX_SYNCS];
static uint32_t g_sync_generation = 1u;

static NvnSync *sync_of(uint32_t handle) {
    uint32_t slot_plus_one = handle & NVN_SYNC_SLOT_MASK;
    uint32_t slot;

    if ((handle >> NVN_KIND_SHIFT) != NVN_KIND_SYNC || slot_plus_one == 0u) return NULL;
    slot = slot_plus_one - 1u;
    if (slot >= NVN_MAX_SYNCS) return NULL;
    return g_syncs[slot].used && g_syncs[slot].handle == handle ? &g_syncs[slot] : NULL;
}

static NvnSync *sync_by_guest_locked(uint32_t guest) {
    for (uint32_t i = 0; i < NVN_MAX_SYNCS; i++)
        if (g_syncs[i].used && g_syncs[i].guest == guest) return &g_syncs[i];
    return NULL;
}

NVN_TABLE(NvnCmdBuf, cmdbufs, NVN_MAX_CMDBUFS, NVN_KIND_CMDBUF, cmd_of, cmd_new)

// Texture-pool identity is kept outside the generic NVN_TABLE macro because Initialize must resolve an
// existing pool by its GUEST identity before taking a free slot: re-initializing the same guest object must
// not leave a second live handle.  The lookup below never locks; every caller holds g_lock, and so every read
// and write of this state is under that one lock.
static NvnTexPool g_texpools[NVN_MAX_TEXPOOLS];

static NvnSampler g_samplers[NVN_MAX_SAMPLERS];
static NvnSamplerPool g_samplerpools[NVN_MAX_SAMPLERPOOLS];
static NvnSamplerRegistration g_samplerregs[NVN_MAX_SAMPLERREGS];
static uint64_t g_sampler_generation;  // 0 means exhausted; incremented on pool init/finalize
static uint64_t g_sampler_revision;    // 0 means exhausted; incremented on every registration replace

static NvnTexPool *texpool_of(uint32_t handle) {
    uint32_t slot = (handle & NVN_SLOT_MASK) - 1u;
    if ((handle >> NVN_KIND_SHIFT) != NVN_KIND_TEXPOOL || slot >= NVN_MAX_TEXPOOLS) return NULL;
    return g_texpools[slot].used && g_texpools[slot].handle == handle ? &g_texpools[slot] : NULL;
}

// Reuse the record already owned by this guest object, else a free slot.  A new slot gets a fresh handle and
// zero state; an existing record keeps its handle/guest/id until Initialize has finished all validation and
// commits the new fields.  Called only with g_lock held.
static NvnTexPool *texpool_claim_locked(uint32_t guest) {
    NvnTexPool *free_slot = NULL;
    for (uint32_t i = 0; i < NVN_MAX_TEXPOOLS; i++) {
        if (g_texpools[i].used) {
            if (g_texpools[i].guest == guest) return &g_texpools[i];
        } else if (free_slot == NULL) {
            free_slot = &g_texpools[i];
        }
    }
    if (free_slot == NULL) return NULL;
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->used = true;
    free_slot->handle = NVN_HANDLE(NVN_KIND_TEXPOOL, (uint32_t)(free_slot - g_texpools));
    free_slot->guest = guest;
    free_slot->id = g_next_id++;
    return free_slot;
}



static NvnSampler *sampler_of(uint32_t handle) {
    uint32_t slot = (handle & NVN_SLOT_MASK) - 1u;
    if ((handle >> NVN_KIND_SHIFT) != NVN_KIND_SAMPLER || slot >= NVN_MAX_SAMPLERS) return NULL;
    return g_samplers[slot].used && g_samplers[slot].handle == handle ? &g_samplers[slot] : NULL;
}

static NvnSamplerPool *samplerpool_of(uint32_t handle) {
    uint32_t slot = (handle & NVN_SLOT_MASK) - 1u;
    if ((handle >> NVN_KIND_SHIFT) != NVN_KIND_SAMPLERPOOL || slot >= NVN_MAX_SAMPLERPOOLS) return NULL;
    return g_samplerpools[slot].used && g_samplerpools[slot].handle == handle ? &g_samplerpools[slot] : NULL;
}



static void samplerreg_clear_pool_locked(uint32_t pool_handle) {
    for (uint32_t i = 0; i < NVN_MAX_SAMPLERREGS; i++)
        if (g_samplerregs[i].used && g_samplerregs[i].pool_handle == pool_handle)
            memset(&g_samplerregs[i], 0, sizeof g_samplerregs[i]);
}

static uint64_t sampler_new_generation_locked(void) {
    if (g_sampler_generation == UINT64_MAX) return 0u;
    return ++g_sampler_generation;
}

static uint64_t sampler_new_revision_locked(void) {
    if (g_sampler_revision == UINT64_MAX) return 0u;
    return ++g_sampler_revision;
}

static NvnSampler *sampler_claim_locked(uint32_t guest) {
    NvnSampler *free_slot = NULL;
    for (uint32_t i = 0; i < NVN_MAX_SAMPLERS; i++) {
        if (g_samplers[i].used) {
            if (g_samplers[i].guest == guest) return &g_samplers[i];
        } else if (free_slot == NULL) {
            free_slot = &g_samplers[i];
        }
    }
    if (free_slot == NULL || g_next_id == UINT64_MAX) return NULL;
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->used = true;
    free_slot->handle = NVN_HANDLE(NVN_KIND_SAMPLER, (uint32_t)(free_slot - g_samplers));
    free_slot->guest = guest;
    free_slot->id = g_next_id++;
    return free_slot;
}

static NvnSamplerPool *samplerpool_claim_locked(uint32_t guest) {
    NvnSamplerPool *free_slot = NULL;
    uint64_t generation = sampler_new_generation_locked();
    if (generation == 0u) return NULL;
    for (uint32_t i = 0; i < NVN_MAX_SAMPLERPOOLS; i++) {
        if (g_samplerpools[i].used) {
            if (g_samplerpools[i].guest == guest) {
                g_samplerpools[i].generation = generation;
                return &g_samplerpools[i];
            }
        } else if (free_slot == NULL) {
            free_slot = &g_samplerpools[i];
        }
    }
    if (free_slot == NULL || g_next_id == UINT64_MAX) return NULL;
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->used = true;
    free_slot->handle = NVN_HANDLE(NVN_KIND_SAMPLERPOOL, (uint32_t)(free_slot - g_samplerpools));
    free_slot->guest = guest;
    free_slot->id = g_next_id++;
    free_slot->generation = generation;
    return free_slot;
}

static bool samplerreg_set_locked(NvnSamplerPool *sp, int32_t id, const NvnSamplerState *st,
                                  uint32_t sampler_handle, uint32_t sampler_guest) {
    NvnSamplerRegistration *free_slot = NULL, *r;
    uint64_t revision;
    if (sp == NULL || !sp->used || id < 0 || (uint32_t)id >= sp->count || st == NULL) return false;
    revision = sampler_new_revision_locked();
    if (revision == 0u) return false;
    for (uint32_t i = 0; i < NVN_MAX_SAMPLERREGS; i++) {
        NvnSamplerRegistration *c = &g_samplerregs[i];
        if (c->used) {
            if (c->pool_handle == sp->handle && c->id == id) { free_slot = c; break; }
        } else if (free_slot == NULL) {
            free_slot = c;
        }
    }
    if (free_slot == NULL) return false;
    r = free_slot;
    if (!r->used) memset(r, 0, sizeof *r);
    r->used = true;
    r->pool_handle = sp->handle;
    r->id = id;
    r->sampler_handle = sampler_handle;
    r->sampler_guest = sampler_guest;
    r->entry_revision = revision;
    r->state = *st;
    return true;
}

// The texture's own storage parent must be the same live memory-pool object recorded at Initialize, not just
// a record that reused its handle.  Called under g_lock; it computes the real data address from live fields.
static bool texture_parent_live_locked(const NvnTexture *t, uint64_t *start_out) {
    NvnPool *p;

    if (t->pool == 0u || t->pool_guest == 0u) return false;
    p = pool_of(t->pool);
    if (p == NULL || p->guest != t->pool_guest || p->id != t->pool_id) return false;
    if (p->storage == 0u || p->size == 0u || t->offset >= p->size) return false;
    if ((uint64_t)p->storage + (uint64_t)p->size > MHGU_AOT_GUEST_LIMIT) return false;
    if (start_out != NULL) *start_out = (uint64_t)p->storage + (uint64_t)t->offset;
    return true;
}

// ---- counters and the once-per-name logging rule --------------------------------------------------------
typedef enum {
    FAM_BIND = 0,  // nvnBootstrapLoader / nvnDeviceGetProcAddress
    FAM_DEVICE,
    FAM_POOL,
    FAM_BUFFER,
    FAM_TEXTURE,
    FAM_WINDOW,
    FAM_SYNC,
    FAM_CMDBUF,
    FAM_PROGRAM,
    FAM_DRAW,
    FAM_VERTEX,
    FAM_COUNT
} NvnFamily;

static const char *const g_family_name[FAM_COUNT] = {
    "bind", "device", "memory pool", "buffer", "texture", "window", "sync", "command buffer", "program",
    "draw", "vertex state",
};
static uint32_t g_family_calls[FAM_COUNT];
static uint32_t g_unimpl_calls;    // calls that landed on the shared stub (exact)
static uint32_t g_unimpl_unknown;  // stub calls whose fake address is not one nvn_proc registered (exact count,
                                   // first 8 named)
static uint32_t g_log_only;        // calls recorded in the log only, because the layout has no field for them
static uint32_t g_bad_handle;      // calls whose object handle did not validate (exact count, first 8 named)
static uint32_t g_repeat;          // the two repeat-anomaly lines (high address word, active > buffers): an exact
                                   // count of how often they happened, but only the first 16 are written

// Diagnostic counts have no ordering relationship with object lifetimes.
static uint32_t tally(NvnFamily f) {
    return __atomic_add_fetch(&g_family_calls[f], 1u, __ATOMIC_RELAXED);
}

// Capped logging, the same idea as movie.c's spend(): the counter always counts, only the first `cap` lines are
// written.  Used for the lines that describe a repeated anomaly, never for the once-per-name lines.
static bool spend(uint32_t *counter, uint32_t cap) { return (*counter)++ < cap; }

// One flag per entry point, at function scope: the first call of that name is logged with its arguments.  (A GNU
// statement expression, the same construct hle.h's ENV() uses.)
#define NVN_ONCE()                       \
    ({                                   \
        static bool once_;               \
        bool first_ = !once_;            \
        once_ = true;                    \
        first_;                          \
    })

// Round-3 bounded SetRenderTargets / window-acquire diagnostics (observation only).  Each counter
// always counts; the paired LOG lines are capped at the first 8 plus every 64th.  Nothing here feeds
// a predicate, changes a receipt, adds a lock or reads guest memory.
static uint32_t g_srt_diag_total;
static uint32_t g_srt_diag_lr;
static uint32_t g_rt_obs_diag;
static uint32_t g_wa_token_set;
static uint32_t g_wa_token_cleared;

// Round-5 bounded present diagnostics (observation only).  Each counter always counts; the paired
// LOG lines are capped at the first 8 plus every 64th.  No guest reads, no new lock, and nothing
// here feeds a predicate.  The copy/blit-class entries are deliberately NOT counted: both the
// local and the real-device logs already prove they were never called (every one of them logs
// once per name under NVN_ONCE, and neither log has a single such line).
static bool nvn_diag_hit(uint32_t *counter) {
    (*counter)++;
    return (*counter) <= 8u || ((*counter) & 63u) == 0u;
}
static uint32_t g_present_diag;

/* Round-6 bounded DrawArrays return-address histogram (observation only).  The observe path only
 * ever sees LR 0xDC0150, so a second draw call site would be invisible to every existing counter.
 * This notes EVERY DrawArrays call's LR into a fixed 16-slot table: linear scan, no allocation,
 * no eviction (a 17th distinct LR goes to an overflow counter instead of overwriting a slot).
 * Each logged line carries the running total, and the total itself is logged on its own bound,
 * so a run killed before any report still yields the numbers.  Counters are non-atomic like the
 * Round-3/5 diagnostics above; the insert path is written so two racers can at worst duplicate
 * or lose a slot entry, never write index >= NVN_DRAW_LR_SLOTS.  No guest reads, no new lock,
 * nothing feeds a predicate, no return value changes. */
#define NVN_DRAW_LR_SLOTS 16u
static struct { uint32_t lr; uint32_t count; } g_draw_lr_hist[NVN_DRAW_LR_SLOTS];
static uint32_t g_draw_lr_slots;
static uint32_t g_draw_lr_overflow;
static uint32_t g_draw_lr_total;

static void nvn_draw_lr_note(uint32_t lr, uint32_t cb, uint32_t mode, uint32_t first,
                             uint32_t count, uint32_t command) {
    uint32_t i;

    g_draw_lr_total++;
    if (g_draw_lr_total <= 8u || (g_draw_lr_total & 4095u) == 0u)
        LOG("[nvn-diag] DrawArrays total #%u\n", (unsigned)g_draw_lr_total);
    for (i = 0u; i < g_draw_lr_slots; i++) {
        if (g_draw_lr_hist[i].lr != lr) continue;
        g_draw_lr_hist[i].count++;
        if (g_draw_lr_hist[i].count <= 8u || (g_draw_lr_hist[i].count & 4095u) == 0u)
            LOG("[nvn-diag] DrawArrays lr %08x #%u total %u\n", (unsigned)lr,
                (unsigned)g_draw_lr_hist[i].count, (unsigned)g_draw_lr_total);
        return;
    }
    if (g_draw_lr_slots < NVN_DRAW_LR_SLOTS) {
        uint32_t s = g_draw_lr_slots;  /* two racers on the same s write the same slot and the
                                        * same s+1: benign for a diagnostic table */
        g_draw_lr_hist[s].lr = lr;
        g_draw_lr_hist[s].count = 1u;
        g_draw_lr_slots = s + 1u;
        /* NEW-LR lines carry the call arguments so a hidden call site is identifiable at once. */
        LOG("[nvn-diag] DrawArrays NEW lr %08x #1 total %u cb %08x mode %u first %u count %u "
            "command %08x\n", (unsigned)lr, (unsigned)g_draw_lr_total, (unsigned)cb,
            (unsigned)mode, (unsigned)first, (unsigned)count, (unsigned)command);
        return;
    }
    g_draw_lr_overflow++;
    if (g_draw_lr_overflow <= 8u || (g_draw_lr_overflow & 63u) == 0u)
        LOG("[nvn-diag] DrawArrays lr histogram full, untracked lr %08x overflow #%u total %u\n",
            (unsigned)lr, (unsigned)g_draw_lr_overflow, (unsigned)g_draw_lr_total);
}

// ---- guest memory, touched only through the bridge ------------------------------------------------------
// A guest string copied the way movie.c copies a metadata key: byte loads, bounded, never a borrow and never a
// host pointer into guest memory.  A name longer than the buffer is truncated, and the truncated text simply
// fails to match an implementation, which the stub then reports under that text.
static void guest_name(uint32_t addr, char *buf, size_t size) {
    size_t i = 0;
    if (addr == 0u) {
        buf[0] = '\0';
        return;
    }
    for (; i + 1 < size; i++)
        if ((buf[i] = (char)LD8(addr + (uint32_t)i)) == '\0') break;
    buf[i] = '\0';
}

// A bounded name copy: explicit length, always NUL-terminated, no strdup and no format machinery (so a name that
// fills the buffer is a documented truncation, not a surprise from a library call).
static void copy_name(char *dst, size_t dst_size, const char *src) {
    size_t i = 0;
    for (; i + 1 < dst_size && src[i] != '\0'; i++) dst[i] = src[i];
    dst[i] = '\0';
}

// Zero a guest builder field range.  The guest address is not a host pointer, so this is a short loop of checked
// 32-bit stores, not memset.  Every range here is the size the reference zeroes (0x18 to 0x58) and a multiple of
// four; anything larger is refused rather than walked off the end of a guest struct this file cannot size.
static void guest_zero(uint32_t addr, uint32_t bytes) {
    if (bytes > 0x100u || (bytes & 3u) != 0u) return;
    for (uint32_t off = 0; off < bytes; off += 4u) ST32(addr + off, 0u);
}

// The one guest write an Initialize makes: the handle into the object blob's first word.  A 0 blob address is
// refused up front in every Initialize below, so this never turns a bad pointer into a fatal bridge fault.
static void publish(uint32_t guest, uint32_t handle) { ST32(guest, handle); }

// A guest span is usable only if every live view it crosses grants the required permission.  Computed in
// 64-bit, walked view by view, and no byte is dereferenced before this check: an invalid pointer becomes a
// logged refusal instead of a bridge abort.  (The same convention as input.c's event_span_writable.)
extern bool mhgu_aot_cached_span(uint32_t guest, uint32_t size, uint32_t perm);
static bool check_span(uint32_t guest, uint32_t size, uint32_t perm, bool storage) {
    uint64_t need = (uint64_t)guest + (uint64_t)size;
    uint64_t cur = guest;
    if (guest == 0u || size == 0u || need > MHGU_AOT_GUEST_LIMIT) return false;
    if (mhgu_aot_cached_span(guest, size, perm)) return true;
    while (cur < need) {
        mhgu_aot_region_info info;
        if (storage) {
            // Returning a buffer VA does not access its entire extent.
            // Honor existing permissions and guard gaps. The bridge commits
            // real pages on first access, including for a mapped buffer.
            uint32_t gap;
            uint64_t bytes;
            if (mhgu_aot_query_map((uint32_t)cur, &info, &gap, &bytes) != 1) return false;
        } else if (mhgu_aot_query((uint32_t)cur, &info).status != MHGU_AOT_OK) return false;
        if (info.guest > cur) return false;
        if ((info.perm & perm) != perm) return false;
        if ((uint64_t)info.guest + (uint64_t)info.size <= cur) return false;  // no progress: refuse
        cur = (uint64_t)info.guest + (uint64_t)info.size;
    }
    return true;
}

static bool guest_span(uint32_t guest, uint32_t size, uint32_t perm) {
    return check_span(guest, size, perm, false);
}

static bool guest_u32(uint32_t guest, uint32_t *out) {
    if (!guest_span(guest, 4u, MHGU_AOT_PERM_R)) return false;
    *out = LD32(guest);
    return true;
}

// base+off as a checked 64-bit sum: a 32-bit pointer that would wrap above 4 GiB must fail
// instead of becoming a readable low address in guest_u32().
static bool guest_u32_add(uint32_t base, uint32_t off, uint32_t *out) {
    uint64_t addr = (uint64_t)base + (uint64_t)off;
    if (addr > (uint64_t)UINT32_MAX) return false;
    return guest_u32((uint32_t)addr, out);
}

// ---- queue records and opaque handles -------------------------------------------------------------------
// Queue callers are serialized by g_queue_submit_mutex across Initialize/Finalize/submit/present/query.  g_lock
// only protects the short table accesses; no native wait is made while it is held.
#define NVN_QUEUE_PHASE_RESERVED 1u
#define NVN_QUEUE_PHASE_LIVE 2u
#define NVN_QUEUE_PHASE_PUBLISH_PENDING 3u
#define NVN_QUEUE_PHASE_FINALIZING 4u
#define NVN_QUEUE_PHASE_RELEASED_PENDING_CLEAR 5u

static NvnQueue g_queues[NVN_MAX_QUEUES];
static uint32_t g_queue_generation = 1u;
static uint32_t g_present_count;  // frames accepted by nvnQueuePresentTexture; null backend counts, never displays
static pthread_mutex_t g_queue_submit_mutex = PTHREAD_MUTEX_INITIALIZER;

static void nvn_queue_lock_submit(void) {
    int rc = pthread_mutex_lock(&g_queue_submit_mutex);
    if (rc != 0) FATAL("nvn queue submit mutex lock failed (%d)\n", rc);
}

static void nvn_queue_unlock_submit(void) {
    int rc = pthread_mutex_unlock(&g_queue_submit_mutex);
    if (rc != 0) FATAL("nvn queue submit mutex unlock failed (%d)\n", rc);
}

static void nvn_queue_lock_table(void) { nvn_table_enter(); }
static void nvn_queue_unlock_table(void) { nvn_table_leave(); }

// The handle's low bits name the slot and the full value includes the generation; the identity check therefore
// rejects a stale handle even after that slot is reused.  Caller holds g_lock for a stable table read.
static NvnQueue *queue_of(uint32_t handle) {
    uint32_t slot = handle & NVN_QUEUE_SLOT_MASK;

    if ((handle >> NVN_KIND_SHIFT) != NVN_KIND_QUEUE || slot >= NVN_MAX_QUEUES) return NULL;
    return g_queues[slot].used && g_queues[slot].handle == handle ? &g_queues[slot] : NULL;
}

static NvnQueue *queue_by_guest_locked(uint32_t guest) {
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++)
        if (g_queues[i].used && g_queues[i].guest == guest) return &g_queues[i];
    return NULL;
}

// Caller holds g_lock.  A guest object can own at most one live/pending record; a new slot gets a new generation
// and a new opaque handle.  Generation exhaustion fails closed instead of wrapping.
static NvnQueue *queue_claim_locked(uint32_t guest) {
    NvnQueue *free_slot = NULL;
    uint32_t slot, gen;

    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        if (g_queues[i].used) {
            if (g_queues[i].guest == guest) return NULL;
        } else if (free_slot == NULL) {
            free_slot = &g_queues[i];
        }
    }
    if (free_slot == NULL || g_queue_generation == 0u ||
        g_queue_generation > NVN_QUEUE_GENERATION_MASK)
        return NULL;
    slot = (uint32_t)(free_slot - g_queues);
    gen = g_queue_generation++;
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->used = true;
    free_slot->guest = guest;
    free_slot->id = g_next_id++;
    free_slot->generation = gen;
    free_slot->handle = NVN_QUEUE_HANDLE(slot, gen);
    free_slot->phase = NVN_QUEUE_PHASE_RESERVED;
    return free_slot;
}

// The only guest write a queue object gets: its opaque handle, or zero on successful Finalize.  A failure is a
// real refusal, never a fallback to a host pointer or a partially published descriptor.
static bool queue_publish(uint32_t guest, uint32_t handle) {
    if (!guest_span(guest, 4u, MHGU_AOT_PERM_W)) return false;
    return mhgu_aot_write(guest, 4u, &handle).status == MHGU_AOT_OK;
}

static bool nvn_queue_builder_span(uint32_t b, uint32_t off, uint32_t bytes, uint32_t perm) {
    if (b == 0u || off > 0x30u || bytes > 0x30u - off || b > UINT32_MAX - off) return false;
    return guest_span(b + off, bytes, perm);
}

// A call this file could only record in words (the log), never in a field.  Counted under the lock so the report's
// figure is exact.
static void note_log_only(void) {
    nvn_table_enter();
    g_log_only++;
    nvn_table_leave();
}

// A GPU address arriving as a 64-bit argument: the existing 7u32 draw summary is a 32-bit-GPU-address record,
// so it can carry only the low word.  The full value is kept by the public vertex-state record, which marks a
// non-zero high word unresolved rather than presenting a truncated VA.
static uint32_t gpu_addr(uint64_t addr, const char *what) {
    if (addr != (uint64_t)(uint32_t)addr && spend(&g_repeat, 16u))
        LOG("[nvn] %s: address %016llx has a non-zero high word; the 7u32 draw summary keeps only the low "
            "word, while the vertex-state record keeps the full value marked unresolved\n", what,
            (unsigned long long)addr);
    return (uint32_t)addr;
}

// A recorded 64-bit GPU address is a usable 32-bit guest span only if the whole range is mapped readable.  The
// raw address/size are never rewritten: this predicate only fills the public `resolved` flag.  A high word or a
// short/unmapped range leaves the raw value in place and resolved false (unsupported, not a truncated VA).
static bool vertex_span_resolved(uint64_t address, uint64_t bytes) {
    uint64_t end;
    if (address == 0u || bytes == 0u || address > (uint64_t)UINT32_MAX || bytes > (uint64_t)UINT32_MAX)
        return false;
    end = address + bytes;
    if (end > MHGU_AOT_GUEST_LIMIT || end < address) return false;
    return guest_span((uint32_t)address, (uint32_t)bytes, MHGU_AOT_PERM_R);
}

// Index type is kept raw.  This only sizes the span for the resolved flag; no index byte is read or converted.


// ---- the NVNformat table --------------------------------------------------------------------------------
// The shape of one block: its size in bytes and its size in texels.  Transcribed from
// references/MHGURecomp/runtime/nvn/formats.c, where these three numbers ARE the whole table (C(bpb) is a 1x1
// block, B(bpb, w, h) a w-by-h one); the grouping and the comments are the source's.  A format id outside the
// table is reported as unknown rather than guessed, so a wrong format shows up in the log instead of producing a
// silent, plausible-looking storage size.
typedef struct {
    uint8_t bytes, bw, bh;
} NvnFmt;

static const NvnFmt g_formats[] = {
    [0x00] = {0, 1, 1},
    [0x01] = {1, 1, 1}, [0x02] = {1, 1, 1}, [0x03] = {1, 1, 1}, [0x04] = {1, 1, 1},  // R8
    [0x05] = {2, 1, 1}, [0x06] = {2, 1, 1}, [0x07] = {2, 1, 1}, [0x08] = {2, 1, 1}, [0x09] = {2, 1, 1},  // R16
    [0x0A] = {4, 1, 1}, [0x0B] = {4, 1, 1}, [0x0C] = {4, 1, 1},                                       // R32
    [0x0D] = {2, 1, 1}, [0x0E] = {2, 1, 1}, [0x0F] = {2, 1, 1}, [0x10] = {2, 1, 1},                    // RG8
    [0x11] = {4, 1, 1}, [0x12] = {4, 1, 1}, [0x13] = {4, 1, 1}, [0x14] = {4, 1, 1}, [0x15] = {4, 1, 1},  // RG16
    [0x16] = {8, 1, 1}, [0x17] = {8, 1, 1}, [0x18] = {8, 1, 1},                                       // RG32
    [0x19] = {3, 1, 1}, [0x1A] = {3, 1, 1}, [0x1B] = {3, 1, 1}, [0x1C] = {3, 1, 1},                    // RGB8
    [0x1D] = {6, 1, 1}, [0x1E] = {6, 1, 1}, [0x1F] = {6, 1, 1}, [0x20] = {6, 1, 1}, [0x21] = {6, 1, 1},  // RGB16
    [0x22] = {12, 1, 1}, [0x23] = {12, 1, 1}, [0x24] = {12, 1, 1},                                    // RGB32
    [0x25] = {4, 1, 1}, [0x26] = {4, 1, 1}, [0x27] = {4, 1, 1}, [0x28] = {4, 1, 1},                    // RGBA8
    [0x29] = {8, 1, 1}, [0x2A] = {8, 1, 1}, [0x2B] = {8, 1, 1}, [0x2C] = {8, 1, 1}, [0x2D] = {8, 1, 1},  // RGBA16
    [0x2E] = {16, 1, 1}, [0x2F] = {16, 1, 1}, [0x30] = {16, 1, 1},                                    // RGBA32
    [0x31] = {1, 1, 1},   // stencil8
    [0x32] = {2, 1, 1},   // depth16
    [0x33] = {4, 1, 1}, [0x34] = {4, 1, 1},  // depth
    [0x35] = {4, 1, 1}, [0x36] = {8, 1, 1},  // depth-stencil
    [0x37] = {4, 1, 1}, [0x38] = {4, 1, 1},  // RGBX8 / RGBA8 sRGB
    [0x39] = {2, 1, 1}, [0x3A] = {2, 1, 1}, [0x3B] = {2, 1, 1}, [0x3C] = {2, 1, 1},  // RGBA4, RGB5, RGB5A1,
                                                                                     // RGB565
    [0x3D] = {4, 1, 1}, [0x3E] = {4, 1, 1}, [0x3F] = {4, 1, 1}, [0x40] = {4, 1, 1},  // RGB10A2(UI),
                                                                                     // R11G11B10F, RGB9E5
    [0x41] = {8, 4, 4}, [0x42] = {8, 4, 4}, [0x43] = {16, 4, 4}, [0x44] = {16, 4, 4},
    [0x45] = {8, 4, 4}, [0x46] = {8, 4, 4}, [0x47] = {16, 4, 4}, [0x48] = {16, 4, 4},
    [0x49] = {8, 4, 4}, [0x4A] = {8, 4, 4}, [0x4B] = {16, 4, 4}, [0x4C] = {16, 4, 4},
    [0x4D] = {16, 4, 4}, [0x4E] = {16, 4, 4}, [0x4F] = {16, 4, 4}, [0x50] = {16, 4, 4},
    // integer-to-float vertex formats
    [0x51] = {1, 1, 1}, [0x52] = {1, 1, 1}, [0x53] = {2, 1, 1}, [0x54] = {2, 1, 1}, [0x55] = {4, 1, 1},
    [0x56] = {4, 1, 1}, [0x57] = {2, 1, 1}, [0x58] = {2, 1, 1}, [0x59] = {4, 1, 1}, [0x5A] = {4, 1, 1},
    [0x5B] = {8, 1, 1}, [0x5C] = {8, 1, 1}, [0x5D] = {3, 1, 1}, [0x5E] = {3, 1, 1}, [0x5F] = {6, 1, 1},
    [0x60] = {6, 1, 1}, [0x61] = {12, 1, 1}, [0x62] = {12, 1, 1}, [0x63] = {4, 1, 1}, [0x64] = {4, 1, 1},
    [0x65] = {8, 1, 1}, [0x66] = {8, 1, 1}, [0x67] = {16, 1, 1}, [0x68] = {16, 1, 1},
    [0x69] = {4, 1, 1}, [0x6A] = {4, 1, 1}, [0x6B] = {4, 1, 1}, [0x6C] = {4, 1, 1},
    [0x6D] = {4, 1, 1}, [0x6E] = {4, 1, 1}, [0x6F] = {4, 1, 1}, [0x70] = {4, 1, 1},  // RGBX8
    [0x71] = {8, 1, 1}, [0x72] = {8, 1, 1}, [0x73] = {8, 1, 1}, [0x74] = {8, 1, 1}, [0x75] = {8, 1, 1},  // RGBX16
    [0x76] = {16, 1, 1}, [0x77] = {16, 1, 1}, [0x78] = {16, 1, 1},                                    // RGBX32
    // ASTC (linear then sRGB)
    [0x79] = {16, 4, 4}, [0x7A] = {16, 5, 4}, [0x7B] = {16, 5, 5}, [0x7C] = {16, 6, 5}, [0x7D] = {16, 6, 6},
    [0x7E] = {16, 8, 5}, [0x7F] = {16, 8, 6}, [0x80] = {16, 8, 8}, [0x81] = {16, 10, 5}, [0x82] = {16, 10, 6},
    [0x83] = {16, 10, 8}, [0x84] = {16, 10, 10}, [0x85] = {16, 12, 10}, [0x86] = {16, 12, 12},
    [0x87] = {16, 4, 4}, [0x88] = {16, 5, 4}, [0x89] = {16, 5, 5}, [0x8A] = {16, 6, 5}, [0x8B] = {16, 6, 6},
    [0x8C] = {16, 8, 5}, [0x8D] = {16, 8, 6}, [0x8E] = {16, 8, 8}, [0x8F] = {16, 10, 5}, [0x90] = {16, 10, 6},
    [0x91] = {16, 10, 8}, [0x92] = {16, 10, 10}, [0x93] = {16, 12, 10}, [0x94] = {16, 12, 12},
    [0x95] = {2, 1, 1}, [0x96] = {2, 1, 1}, [0x97] = {2, 1, 1},  // BGR5, BGR5A1, A1BGR5
    [0x98] = {4, 1, 1}, [0x99] = {4, 1, 1}, [0x9A] = {4, 1, 1}, [0x9B] = {4, 1, 1},  // BGRX8, BGRA8 (+sRGB)
};
#define NVN_FORMAT_COUNT (sizeof g_formats / sizeof *g_formats)

// The table is a compile-time contract: one designator per NVNformat the reference defines.  A missing
// designator would shorten the array and a negative array size is the compile error, so the count cannot drift
// away from the source silently.
typedef char nvn_format_table_check[sizeof g_formats / sizeof *g_formats == 0x9C ? 1 : -1];

// NULL for a format id this table does not know (0x00 is a real entry: the reference's own zero-bit format).
static const NvnFmt *fmt_of(uint32_t format) {
    if (format >= NVN_FORMAT_COUNT) return NULL;
    return g_formats[format].bw ? &g_formats[format] : NULL;
}

// ---- Tegra X1 block-linear storage arithmetic -------------------------------------------------------------
// Ported as pure math from the reference (runtime/nvn/tegra.c, with builder_layout from objects.c): a GOB is
// 64 bytes by 8 rows, blocks stack GOBs vertically (block height) and in depth, and every mip level shrinks
// its block height with the level.  No byte is moved here; the SIZE must be the real one, because answering 0
// told the game its block-linear textures need no storage and its own pool bookkeeping was built on that zero.
// and its own pool bookkeeping was then built on that zero.
typedef struct {
    uint32_t width, height, depth, layers, levels;
    uint32_t bpb, bw, bh;      // the format's block shape (NvnFmt)
    uint32_t bh_log2, bd_log2;  // level-0 GOBs per block, log2
} NvnTexGeom;

static uint32_t nvn_div_up(uint32_t a, uint32_t b) { return b != 0u ? (a + b - 1u) / b : 0u; }

static uint32_t nvn_gob_height_log2(uint32_t height_blocks) {
    uint32_t gobs = nvn_div_up(height_blocks, 8u), log2 = 0u;
    while ((1u << log2) < gobs && log2 < 4u) log2++;
    return log2;
}

static uint32_t nvn_gob_depth_log2(uint32_t depth) {
    uint32_t log2 = 0u;
    while ((1u << log2) < depth && log2 < 5u) log2++;
    return log2;
}

static uint64_t nvn_level_bytes(const NvnTexGeom *g, uint32_t level) {
    uint32_t w = g->width >> level, h = g->height >> level, d = g->depth >> level;
    uint32_t wb, hb, bh, bd;
    uint64_t width_gobs;
    if (w == 0u) w = 1u;
    if (h == 0u) h = 1u;
    if (d == 0u) d = 1u;
    wb = nvn_div_up(w, g->bw);
    hb = nvn_div_up(h, g->bh);
    bh = g->bh_log2;
    while (bh > 0u && (8u << (bh - 1u)) >= hb) bh--;
    bd = g->bd_log2;
    while (bd > 0u && (1u << (bd - 1u)) >= d) bd--;
    width_gobs = ((uint64_t)wb * (uint64_t)g->bpb + 63u) / 64u;
    return width_gobs * 512ull * (1ull << bh) * (1ull << bd) *
           (uint64_t)nvn_div_up(hb, 8u << bh) * (uint64_t)nvn_div_up(d, 1u << bd);
}

static uint64_t nvn_block_linear_bytes(const NvnTexGeom *g) {
    uint64_t size = 0u;
    uint32_t i;
    for (i = 0u; i < g->levels; i++) size += nvn_level_bytes(g, i);
    if (g->layers > 1u) {  // layers are aligned to the level-0 block size (tegra_layer_size)
        uint64_t align = 512ull << g->bh_log2;
        size = ((size + align - 1u) / align) * align;
    }
    return size * (uint64_t)(g->layers != 0u ? g->layers : 1u);
}

// The reference's builder_layout: target decides which builder word is height, depth or the layer count
// (1D and 1D-array have height 1; a 1D array's layers are its height; a cube map has 6 faces), and a
// packaged layout's low word overrides the block height when it is a legal log2 (<= 5).
static bool nvn_builder_geom(uint32_t b, NvnTexGeom *g) {
    uint32_t target, height, depth, levels;
    const NvnFmt *f;
    if (b == 0u || !guest_span(b, 0x44u, MHGU_AOT_PERM_R)) return false;
    target = LD32(b + 0xCu);
    f = fmt_of(LD32(b + 0x20u));
    if (f == NULL) return false;
    memset(g, 0, sizeof *g);
    g->width = LD32(b + 0x10u);
    height = LD32(b + 0x14u);
    depth = LD32(b + 0x18u);
    levels = LD32(b + 0x1Cu);
    g->height = (target == 0u || target == 3u) ? 1u : height;
    g->depth = target == 2u ? depth : 1u;
    g->layers = 1u;
    if (target == 3u) g->layers = height;
    else if (target == 4u || target == 6u || target == 9u) g->layers = depth;
    else if (target == 8u) g->layers = 6u;
    if (g->layers == 0u) g->layers = 1u;
    g->levels = levels != 0u ? levels : 1u;
    g->bpb = f->bytes;
    g->bw = f->bw;
    g->bh = f->bh;
    g->bh_log2 = nvn_gob_height_log2(nvn_div_up(g->height, f->bh));
    g->bd_log2 = g->depth > 1u ? nvn_gob_depth_log2(g->depth) : 0u;
    if (guest_span(b + 0x50u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t pl = LD32(b + 0x50u);
        if (pl != 0u && pl <= 5u) g->bh_log2 = pl;
    }
    return g->width != 0u && g->height != 0u;
}

// ---- the device_integer table ---------------------------------------------------------------------------
// Copied verbatim from the reference's objects.c.  These are fixed driver constants (API version, alignment and
// limit figures the title reads at boot), not values derived from any device this build creates -- which is why
// nvnDeviceGetInteger answers from it even when the device handle does not validate: the constants are still
// true, and refusing to answer would withhold real information the guest can use.
static uint32_t device_integer(uint32_t which) {
    static const uint32_t v[] = {
        [0] = 53, [1] = 207,  // API version
        [2] = 14, [3] = 65536, [4] = 256, [5] = 8, [6] = 16, [7] = 4, [8] = 16, [9] = 32,
        [10] = 16, [11] = 4, [12] = 4, [13] = 4, [14] = 16, [15] = 32, [16] = 32,
        [17] = 256, [18] = 256,  // reserved texture / sampler descriptors
        [19] = 4, [20] = 8, [21] = 0x10000, [22] = 0x1000,
        [23] = 256, [24] = 256, [25] = 4096, [26] = 0x20000, [27] = 16,
        [28] = 1536, [29] = 1024, [30] = 64, [31] = 1536,
        [32] = 0x7FFFFFFF, [33] = 65535, [34] = 65535,
        [35] = 8, [36] = 1048576, [37] = 4096, [38] = 16, [39] = 0x10000,
        [40] = 1, [41] = 1, [42] = 1,  // min/max filtering, stencil8, ASTC
        [43] = 0x40000, [44] = 15, [45] = 2048,
        [46] = 1, [47] = 5, [48] = 1, [49] = 15,
        [50] = 256, [51] = 1, [52] = 0, [53] = 0, [54] = 0, [55] = 256, [56] = 1, [57] = 0x1000,
        [58] = 1, [59] = 1, [60] = 1, [61] = 1, [62] = 1, [63] = 1, [64] = 1,
    };
    return which < sizeof v / sizeof *v ? v[which] : 0;
}

// ---- the proc table: name -> fake address, and the one shared unimplemented stub -------------------------
typedef struct {
    char name[NVN_NAME_MAX];  // copied with the bounded copy_name below: no strdup, and the text never outlives
                              // this table
    uint32_t addr;            // the HLE_BASE + 16 * i address hle_register handed out for it
    bool bound;               // true: an implementation in this file; false: the shared stub
    bool logged;              // the stub has already named it once
} NvnProc;

static NvnProc g_procs[NVN_PROC_MAX];
static uint32_t g_procs_n;      // slots used; guarded by g_lock
static uint32_t g_proc_overflow;  // names past the table, counted and not remembered

static NvnProc *proc_find_locked(const char *name) {
    for (uint32_t i = 0; i < g_procs_n; i++)
        if (strcmp(g_procs[i].name, name) == 0) return &g_procs[i];
    return NULL;
}

// Names cmdbuf.c itself implements as no-ops.  A missing name that starts with "nvnCommandBuffer" is a command
// this port cannot represent; if ARG0 is a live command buffer the recording is poisoned so EndRecording can
// never publish a silently shortened list.  The list is source-proven, not a guess at unknown API semantics.
static bool nvn_cb_source_noop_name(const char *name) {
    static const char *const names[] = {
        "nvnCommandBufferSetDebugLabel",
        "nvnCommandBufferSetCommandMemoryCallbackEnabled",
        "nvnCommandBufferBindSeparateSamplers",
        "nvnCommandBufferBindSeparateSampler",
        "nvnCommandBufferBindTransformFeedbackBuffers",
        "nvnCommandBufferBindTransformFeedbackBuffer",
        "nvnCommandBufferBindCoverageModulationTable",
        "nvnCommandBufferSetRenderEnableConditional",
        "nvnCommandBufferSetRasterizerDiscard",
        "nvnCommandBufferSetConservativeRasterEnable",
        "nvnCommandBufferSetConservativeRasterDilate",
        "nvnCommandBufferSetSubpixelPrecisionBias",
        "nvnCommandBufferSetViewportSwizzles",
        "nvnCommandBufferSetStencilCullCriteria",
        "nvnCommandBufferSetColorReductionEnable",
        "nvnCommandBufferSetColorReductionThresholds",
        "nvnCommandBufferSetTiledCacheAction",
        "nvnCommandBufferSetTiledCacheTileSize",
        "nvnCommandBufferSetShaderScratchMemory",
        "nvnCommandBufferSetPatchSize",
        "nvnCommandBufferSetInnerTessellationLevels",
        "nvnCommandBufferSetOuterTessellationLevels",
        "nvnCommandBufferSetProgramSubroutines",
        "nvnCommandBufferSaveZCullData",
        "nvnCommandBufferRestoreZCullData",
        "nvnCommandBufferDiscardDepthStencil",
        "nvnCommandBufferMultiDrawArraysIndirectCount",
        "nvnCommandBufferMultiDrawElementsIndirectCount",
        "nvnCommandBufferDrawTransformFeedback",
        "nvnCommandBufferDrawTexture",
        "nvnCommandBufferBeginTransformFeedback",
        "nvnCommandBufferEndTransformFeedback",
        "nvnCommandBufferPauseTransformFeedback",
        "nvnCommandBufferResumeTransformFeedback",
        "nvnCommandBufferTiledDownsample",
        "nvnCommandBufferTiledDownsampleTextureView",
        "nvnCommandBufferResolveDepthBuffer",
        "nvnCommandBufferReportValue",
        "nvnCommandBufferResetCounter",
        "nvnCommandBufferInsertDebugMarker",
        "nvnCommandBufferInsertDebugMarkerDynamic",
        "nvnCommandBufferInsertDebugMarkerStatic",
        "nvnCommandBufferPushDebugGroup",
        "nvnCommandBufferPushDebugGroupDynamic",
        "nvnCommandBufferPushDebugGroupStatic",
        "nvnCommandBufferPopDebugGroup",
        "nvnCommandBufferPopDebugGroupId",
        "nvnCommandBufferGetCopyRowStride",
        "nvnCommandBufferGetCopyImageStride",
        NULL
    };
    for (uint32_t i = 0u; names[i] != NULL; i++)
        if (strcmp(names[i], name) == 0) return true;
    return false;
}

// Called by the shared stub after it resolved the name.  Reading ARG0 is safe: guest_u32 validates the span
// first, and only a live command buffer with this exact guest identity is marked.
static void cmd_mark_failed_guest(uint32_t guest) {
    uint32_t handle;
    if (guest == 0u || !guest_u32(guest, &handle)) return;
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_of(handle);
        if (cb != NULL && cb->used && cb->guest == guest) cb->recording_failed = true;
    }
    nvn_table_leave();
}

// The one shared stub every name without an implementation is bound to.  It learns WHICH name it was called for
// from c->pc: the dispatcher (runtime/dispatch.c) reads the slot at HLE_BASE + 16 * i and tail-calls the handler
// with pc untouched, so the fake address is still this call's identity here.  The name is taken from the HLE
// registry first (hle_slot_name): a name whose registration overflowed the seen-table below still names itself
// exactly -- the v207 log printed "slot411" eight times because the seen-table had filled while the registry
// held the name.  Logged once per name, out of the bounded table above; a fake address that is not one of ours
// is reported by number, also bounded.
static void nvn_unimplemented(Cpu *c) {
    char name[NVN_NAME_MAX];
    bool log_now = false, known = false;
    const char *slot_name = hle_slot_name(c->pc);

    if (slot_name != NULL && strlen(slot_name) < sizeof name)
        snprintf(name, sizeof name, "%s", slot_name);
    else if (c->pc >= HLE_BASE)
        snprintf(name, sizeof name, "slot%u", (unsigned)((c->pc - HLE_BASE) / 16u));
    else
        snprintf(name, sizeof name, "pc %08x", (unsigned)c->pc);
    nvn_table_enter();
    for (uint32_t i = 0; i < g_procs_n; i++)
        if (!g_procs[i].bound && g_procs[i].addr == c->pc) {
            copy_name(name, sizeof name, g_procs[i].name);
            log_now = !g_procs[i].logged;
            g_procs[i].logged = true;
            known = true;
            break;
        }
    g_unimpl_calls++;
    nvn_table_leave();
    if (log_now)
        LOG("[nvn] %s: no implementation in this build; the guest gets 0 and the call is counted (this line is "
            "once per name)\n", name);
    else if (!known && spend(&g_unimpl_unknown, 8u))
        LOG("[nvn] unimplemented stub reached at %08x (%s), which is not a name nvn_proc bound; answering 0\n",
            (unsigned)c->pc, name);
    if (strncmp(name, "nvnCommandBuffer", 16u) == 0 && !nvn_cb_source_noop_name(name))
        cmd_mark_failed_guest(c->r[0]);
    RET(0);
}

// name -> implementation, bounded.  The reference's nvn_proc is one line: hle_register(name,
// hle_lookup_impl(name)).  The NULL case needs the stub here because this project's hle_register is FATAL on a
// NULL implementation (runtime/dispatch.c: "hle_register: NULL name or implementation"), while an unimplemented
// proc is not fatal: the guest asked for a name this build does not have, which is worth one log line and a 0.
// That 0 is the reference's own behaviour for a name it has no implementation for.
static uint32_t nvn_proc(const char *name) {
    HostFn impl;
    uint32_t addr;
    bool first = false;
    NvnProc *slot;

    if (name == NULL || name[0] == '\0') return 0u;  // the reference answers an empty name with 0
    impl = hle_lookup_impl(name);
    if (impl == NULL) impl = nvn_unimplemented;
    addr = hle_register(name, impl);  // copies the name (dispatch.c strdups it): our buffers stay ours
    nvn_table_enter();
    slot = proc_find_locked(name);
    if (slot == NULL && g_procs_n < NVN_PROC_MAX) {
        slot = &g_procs[g_procs_n++];
        copy_name(slot->name, sizeof slot->name, name);
        slot->addr = addr;
        slot->bound = impl != nvn_unimplemented;
        first = true;
    } else if (slot == NULL) {
        g_proc_overflow++;
    }
    nvn_table_leave();
    if (first)
        LOG("[nvn] proc \"%s\" -> %08x (%s)\n", name, (unsigned)addr,
            slot->bound ? "implemented in this file" : "no implementation: shared stub, answers 0");
    return addr;
}

// nvnBootstrapLoader(const char *): the name comes from guest memory, into a 64-byte stack buffer.  The proc
// address returned is the fake HLE address hle_register assigned, which is what the guest will call through.
HLE_FUNC("nvnBootstrapLoader", nvn_bootstrap_loader) {
    char name[NVN_NAME_MAX];
    tally(FAM_BIND);
    guest_name(ARG(0), name, sizeof name);
    RET(nvn_proc(name));
}

// void *nvnDeviceGetProcAddress(const NVNdevice *, const char *): the name is the SECOND argument (the device is
// an identity this file does not need for a lookup, exactly as in the reference).
HLE_FUNC("nvnDeviceGetProcAddress", nvn_device_get_proc_address) {
    char name[NVN_NAME_MAX];
    tally(FAM_BIND);
    guest_name(ARG(1), name, sizeof name);
    RET(nvn_proc(name));
}

// ---- device ---------------------------------------------------------------------------------------------
// The builder is the guest's own struct and holds one word in the reference's layout: flags@0
// (nvnDeviceBuilderSetDefaults writes 0 there and nothing else in it).  Read back here with LD32 at Initialize.
HLE_FUNC("nvnDeviceBuilderSetDefaults", nvn_device_builder_set_defaults) {
    uint32_t b = ARG(0);
    tally(FAM_DEVICE);
    ST32(b, 0u);
    if (NVN_ONCE()) LOG("[nvn] nvnDeviceBuilderSetDefaults(%08x): flags := 0\n", (unsigned)b);
    RET(0u);  // void in NVN; r0 still holds the first argument on entry, so it is cleared rather than left
}

HLE_FUNC("nvnDeviceBuilderSetFlags", nvn_device_builder_set_flags) {
    uint32_t b = ARG(0), flags = ARG(1);
    tally(FAM_DEVICE);
    ST32(b, flags);
    if (NVN_ONCE()) LOG("[nvn] nvnDeviceBuilderSetFlags(%08x, %#x): flags recorded\n", (unsigned)b, (unsigned)flags);
    RET(0u);
}

// void nvnDeviceBuilderCreate(NVNdeviceBuilder *): not in the reference (this title never asks for it), kept for
// the proc-address path.  Real NVN's Create finalises the builder; every Set* above already writes the guest
// struct field by field, so there is nothing left to do but say so once.
HLE_FUNC("nvnDeviceBuilderCreate", nvn_device_builder_create) {
    tally(FAM_DEVICE);
    if (NVN_ONCE()) LOG("[nvn] nvnDeviceBuilderCreate(%08x): the builder's fields are already in guest memory\n",
                        (unsigned)ARG(0));
    RET(0u);
}

// NVNboolean nvnDeviceInitialize(NVNdevice *, const NVNdeviceBuilder *): plants the handle in the device blob and
// reports success.  It does NOT create a GPU device: no NVN renderer exists in this slice, and the Vita GPU path
// is src/platform/vita/native_gxm (a different layer that owns its own context), so the log states exactly what
// was made -- a device record -- and claims nothing about hardware.
HLE_FUNC("nvnDeviceInitialize", nvn_device_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1);
    uint32_t flags = builder ? LD32(builder) : 0u;
    NvnDevice *d;
    bool fresh;

    tally(FAM_DEVICE);
    if (guest == 0u) {
        if (NVN_ONCE()) LOG("[nvn] nvnDeviceInitialize(NULL): no object to initialize; answering false\n");
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnDevice *old = dev_of(LD32(guest));
        fresh = old == NULL;
        if (old != NULL && old->guest != guest) {  // the one slot is taken by another blob: a real failure
            nvn_table_leave();
            if (NVN_ONCE())
                LOG("[nvn] nvnDeviceInitialize(%08x): device %08x already exists and NVN has exactly one; "
                    "answering false\n", (unsigned)guest, (unsigned)old->guest);
            RET(0u);
            return;
        }
        d = old;
    }
    nvn_table_leave();
    if (d == NULL) d = dev_new(guest);  // takes the lock itself; a second call finds the record above
    if (d == NULL) {
        if (NVN_ONCE()) LOG("[nvn] nvnDeviceInitialize(%08x): no device record; answering false\n", (unsigned)guest);
        RET(0u);
        return;
    }
    d->flags = flags;
    publish(guest, d->handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceInitialize(%08x, %08x): device %u (debug id %llu) with builder flags %#x, %s; no GPU "
            "device is created here, only this record\n", (unsigned)guest, (unsigned)builder, (unsigned)d->handle,
            (unsigned long long)d->id, (unsigned)flags, fresh ? "first initialization of this blob" : "re-initialization");
    RET(1u);  // NVNboolean true
}

HLE_FUNC("nvnDeviceFinalize", nvn_device_finalize) {
    uint32_t guest = ARG(0);
    NvnDevice *d = guest ? dev_of(LD32(guest)) : NULL;

    tally(FAM_DEVICE);
    if (d == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnDeviceFinalize(%08x): no live device handle there; nothing to release\n", (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    d->used = false;
    nvn_table_leave();
    ST32(guest, 0u);  // a later use of the same blob is then "no handle", not a stale one
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceFinalize(%08x): device %u (debug id %llu) released\n", (unsigned)guest,
            (unsigned)d->handle, (unsigned long long)d->id);
    RET(0u);
}

// void nvnDeviceSetWindowOriginMode(NVNdevice *, NVNwindowOriginMode): the reference stores the raw r1 word in
// one process-lifetime static and ignores the device argument, so that is exactly what happens here.  Device
// Initialize/Finalize do not reset it, and an out-of-range value is kept raw for the native consumer to reject.
HLE_FUNC("nvnDeviceSetWindowOriginMode", nvn_device_set_window_origin_mode) {
    uint32_t mode = ARG(1);
    tally(FAM_DEVICE);
    nvn_table_enter();
    g_window_origin_mode = mode;
    g_window_origin_mode_set = 1u;
    nvn_table_leave();
    if (NVN_ONCE()) LOG("[nvn] window origin mode %u (raw, process lifetime)\n", (unsigned)mode);
    RET(0u);  // void in NVN; r0 would still hold the device argument, so it is cleared
}

HLE_FUNC("nvnDeviceGetWindowOriginMode", nvn_device_get_window_origin_mode) {
    uint32_t mode;
    tally(FAM_DEVICE);
    nvn_table_enter();
    mode = g_window_origin_mode;
    nvn_table_leave();
    RET(mode);
}

// void nvnDeviceSetDepthMode(NVNdevice *, NVNdepthMode): same two-static reference shape as the window origin.
HLE_FUNC("nvnDeviceSetDepthMode", nvn_device_set_depth_mode) {
    uint32_t mode = ARG(1);
    tally(FAM_DEVICE);
    nvn_table_enter();
    g_depth_mode = mode;
    g_depth_mode_set = 1u;
    nvn_table_leave();
    if (NVN_ONCE()) LOG("[nvn] depth mode %u (raw, process lifetime)\n", (unsigned)mode);
    RET(0u);  // void in NVN
}

HLE_FUNC("nvnDeviceGetDepthMode", nvn_device_get_depth_mode) {
    uint32_t mode;
    tally(FAM_DEVICE);
    nvn_table_enter();
    mode = g_depth_mode;
    nvn_table_leave();
    RET(mode);
}

// NVNboolean nvnDeviceRegisterFastClearColor/i/ui(...): the reference answers NVN_TRUE for the
// registration (objects.c:64-66) without storing anything.  The same answer here: no fast-clear table
// exists in this port to register into, and the reference itself accepts every value, so true is the
// faithful answer, not a faked acceptance (the null backend proves the value is not read back).
HLE_FUNC("nvnDeviceRegisterFastClearColor", nvn_device_register_fast_clear_color) {
    tally(FAM_DEVICE);
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceRegisterFastClearColor(%08x, ...): NVN_TRUE, as the reference answers for "
            "every value (it stores nothing)\n", (unsigned)ARG(0));
    RET(1u);
}

HLE_FUNC("nvnDeviceRegisterFastClearColori", nvn_device_register_fast_clear_colori) {
    tally(FAM_DEVICE);
    RET(1u);
}

HLE_FUNC("nvnDeviceRegisterFastClearColorui", nvn_device_register_fast_clear_colorui) {
    tally(FAM_DEVICE);
    RET(1u);
}

// NVNboolean nvnDeviceRegisterFastClearDepth(NVNdevice *, int, float): NVN_TRUE (objects.c:67, NVNS "if").
HLE_FUNC("nvnDeviceRegisterFastClearDepth", nvn_device_register_fast_clear_depth) {
    tally(FAM_DEVICE);
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceRegisterFastClearDepth(%08x, ...): NVN_TRUE, as the reference answers for "
            "every value\n", (unsigned)ARG(0));
    RET(1u);
}

// void nvnDeviceWalkDebugDatabase(NVNdevice *, walk function, user): the reference is a plain no-op
// (objects.c:71).  No debug database exists here to walk, and the walk callback is never invoked --
// exactly the reference's behaviour, not a silent divergence.
HLE_FUNC("nvnDeviceWalkDebugDatabase", nvn_device_walk_debug_database) {
    tally(FAM_DEVICE);
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceWalkDebugDatabase(%08x): no-op, as in the reference (no debug database in this "
            "build)\n", (unsigned)ARG(0));
    RET(0u);
}

// void nvnDeviceGetInteger(NVNdevice *, NVNdeviceInfo, int *): answered from the fixed driver table above.  The
// `which` value is checked, and an index past the table writes 0 exactly as the reference does; an unknown device
// handle is reported once but still answered, because the constants do not depend on the record.
// Above it, the debug / measurement / handle subset the game resolves by name (objects.c:43-70):
// SetDebugLabel, SetIntermediateShaderCache, InstallDebugCallback, ApplyDeferredFinalizes and
// FinalizeCommandHandle are the reference's own no-ops; GenerateDebugDomainId answers 1 and
// IsExternalDebuggerAttached answers 0; GetCurrentTimestampInNanoseconds is the host clock; the timestamp
// counter read converts the guest's 614.4 MHz tick word the same way (x625/384, in 64-bit); the four
// handle getters are the reference's bit extractions from the game's own ids.
HLE_FUNC("nvnDeviceSetDebugLabel", nvn_device_set_debug_label) {
    tally(FAM_DEVICE);
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceSetDebugLabel(%08x): no-op, as in the reference (no debug walk exists to read it)\n",
            (unsigned)ARG(0));
    RET(0u);
}

HLE_FUNC("nvnDeviceSetIntermediateShaderCache", nvn_device_set_intermediate_shader_cache) {
    tally(FAM_DEVICE);
    RET(0u);
}

HLE_FUNC("nvnDeviceInstallDebugCallback", nvn_device_install_debug_callback) {
    tally(FAM_DEVICE);
    RET(0u);
}

HLE_FUNC("nvnDeviceApplyDeferredFinalizes", nvn_device_apply_deferred_finalizes) {
    tally(FAM_DEVICE);
    RET(0u);
}

HLE_FUNC("nvnDeviceFinalizeCommandHandle", nvn_device_finalize_command_handle) {
    tally(FAM_DEVICE);
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceFinalizeCommandHandle(%08x): no-op, as in the reference\n", (unsigned)ARG(0));
    RET(0u);
}

HLE_FUNC("nvnDeviceGenerateDebugDomainId", nvn_device_generate_debug_domain_id) {
    tally(FAM_DEVICE);
    RET(1u);
}

HLE_FUNC("nvnDeviceIsExternalDebuggerAttached", nvn_device_is_external_debugger_attached) {
    tally(FAM_DEVICE);
    RET(0u);
}

// uint64_t nvnDeviceGetCurrentTimestampInNanoseconds(const NVNdevice *): the host clock, as the reference.
HLE_FUNC("nvnDeviceGetCurrentTimestampInNanoseconds", nvn_device_get_current_timestamp_in_ns) {
    uint64_t now;
    tally(FAM_DEVICE);
    now = plat_now_ns();
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceGetCurrentTimestampInNanoseconds(%08x): the host clock\n", (unsigned)ARG(0));
    RET64(now);
}

// uint64_t nvnDeviceGetTimestampInNanoseconds(const NVNdevice *, uint64_t gpu_ticks *): the guest tick word at
// +8 converts as the reference does (614.4 MHz: ns = ticks * 625 / 384), in 64-bit.
HLE_FUNC("nvnDeviceGetTimestampInNanoseconds", nvn_device_get_timestamp_in_ns) {
    uint32_t counter = ARG(1);
    uint64_t ticks = 0u;
    tally(FAM_DEVICE);
    if (counter != 0u && guest_span(counter + 8u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(counter + 8u), hi = LD32(counter + 12u);
        ticks = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(ticks * 625ull / 384ull);
}

HLE_FUNC("nvnDeviceGetTexelFetchHandle", nvn_device_get_texel_fetch_handle) {
    tally(FAM_DEVICE);
    RET64((uint64_t)(ARG(1) & 0xFFFFFu));
}

HLE_FUNC("nvnDeviceGetImageHandle", nvn_device_get_image_handle) {
    tally(FAM_DEVICE);
    RET64((uint64_t)(ARG(1) & 0xFFFFFu));
}

HLE_FUNC("nvnDeviceGetSeparateTextureHandle", nvn_device_get_separate_texture_handle) {
    tally(FAM_DEVICE);
    RET64((uint64_t)(ARG(1) & 0xFFFFFu));
}

HLE_FUNC("nvnDeviceGetSeparateSamplerHandle", nvn_device_get_separate_sampler_handle) {
    tally(FAM_DEVICE);
    RET64((uint64_t)((ARG(1) & 0xFFFu) << 20));
}

HLE_FUNC("nvnDeviceGetInteger", nvn_device_get_integer) {
    uint32_t device = ARG(0), which = ARG(1), out = ARG(2);
    uint32_t value = device_integer(which);
    bool known = device != 0u && dev_of(LD32(device)) != NULL;

    tally(FAM_DEVICE);
    if (!known && NVN_ONCE())
        LOG("[nvn] nvnDeviceGetInteger(%08x, %u, %08x): no live device record there; the answer comes from the "
            "fixed driver table anyway, it does not depend on the device\n", (unsigned)device, (unsigned)which,
            (unsigned)out);
    if (out == 0u) {
        if (NVN_ONCE()) LOG("[nvn] nvnDeviceGetInteger: null out parameter; nothing written\n");
        RET(0u);
        return;
    }
    ST32(out, value);
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceGetInteger(%u) -> %u (fixed driver constant, %s)\n", (unsigned)which, (unsigned)value,
            which < 0x41u ? "in the reference's table" : "past the reference's table: 0 by its own rule");
    RET(0u);  // void in NVN
}

// uint64_t nvnDeviceGetTextureHandle(const NVNdevice *, int textureID, int samplerID): the reference packs
// (textureID & 0xfffff) | ((samplerID & 0xfff) << 20) into a 64-bit value.  It is copied exactly, returned
// with RET64, and never interpreted as a GPU address or as this port's opaque object handle.
HLE_FUNC("nvnDeviceGetTextureHandle", nvn_device_get_texture_handle) {
    uint32_t texture_id = ARG(1), sampler_id = ARG(2);
    uint64_t handle;

    tally(FAM_DEVICE);
    handle = (uint64_t)(texture_id & NVN_TEX_ID_MASK) |
             ((uint64_t)(sampler_id & 0x00000FFFu) << 20);
    if (NVN_ONCE())
        LOG("[nvn] nvnDeviceGetTextureHandle(textureID %u, samplerID %u) -> %016llx (reference mask/pack, "
            "opaque handle)\n", (unsigned)texture_id, (unsigned)sampler_id, (unsigned long long)handle);
    RET64(handle);
}

// ---- memory pools ---------------------------------------------------------------------------------------
// Builder layout, from the reference: device@0 flags@8 storage@0x10 size@0x18 (0x20 bytes).  Only the low words
// are written, because every address and size on this guest is 32 bits; SetDefaults zeroes both halves.
HLE_FUNC("nvnMemoryPoolBuilderSetDefaults", nvn_memory_pool_builder_set_defaults) {
    uint32_t b = ARG(0);
    tally(FAM_POOL);
    guest_zero(b, 0x20u);
    ST32(b + 8u, 9u);  // the reference's default flags word, copied verbatim rather than reinterpreted
    if (NVN_ONCE()) LOG("[nvn] nvnMemoryPoolBuilderSetDefaults(%08x): zeroed, flags := 0x9\n", (unsigned)b);
    RET(0u);
}

HLE_FUNC("nvnMemoryPoolBuilderSetDevice", nvn_memory_pool_builder_set_device) {
    uint32_t b = ARG(0), device = ARG(1);
    tally(FAM_POOL);
    ST32(b, device);
    if (NVN_ONCE()) LOG("[nvn] nvnMemoryPoolBuilderSetDevice(%08x, device %08x)\n", (unsigned)b, (unsigned)device);
    RET(0u);
}

HLE_FUNC("nvnMemoryPoolBuilderSetStorage", nvn_memory_pool_builder_set_storage) {
    uint32_t b = ARG(0), memory = ARG(1), size = ARG(2);
    tally(FAM_POOL);
    ST32(b + 0x10u, memory);
    ST32(b + 0x18u, size);
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolBuilderSetStorage(%08x, %08x, %u)\n", (unsigned)b, (unsigned)memory,
            (unsigned)size);
    RET(0u);
}

HLE_FUNC("nvnMemoryPoolBuilderSetFlags", nvn_memory_pool_builder_set_flags) {
    uint32_t b = ARG(0), flags = ARG(1);
    tally(FAM_POOL);
    ST32(b + 8u, flags);
    if (NVN_ONCE()) LOG("[nvn] nvnMemoryPoolBuilderSetFlags(%08x, %#x)\n", (unsigned)b, (unsigned)flags);
    RET(0u);
}

// void nvnMemoryPoolBuilderCreate(NVNmemoryPoolBuilder *): not in the reference (kept for the proc-address
// path); the Set* calls already wrote the guest struct.
HLE_FUNC("nvnMemoryPoolBuilderCreate", nvn_memory_pool_builder_create) {
    tally(FAM_POOL);
    if (NVN_ONCE()) LOG("[nvn] nvnMemoryPoolBuilderCreate(%08x): the builder's fields are already in guest memory\n",
                        (unsigned)ARG(0));
    RET(0u);
}

// The memory-pool-builder getters the game resolves by name (objects.c:165-167): flags@8, memory@0x10,
// size@0x18 -- the guest builder's own words.  GetDevice already exists above.
HLE_FUNC("nvnMemoryPoolBuilderGetFlags", nvn_memory_pool_builder_get_flags) {
    uint32_t b = ARG(0);
    uint32_t v = 0u;
    tally(FAM_POOL);
    if (b != 0u && guest_span(b + 8u, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 8u);
    RET(v);
}

HLE_FUNC("nvnMemoryPoolBuilderGetMemory", nvn_memory_pool_builder_get_memory) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_POOL);
    if (b != 0u && guest_span(b + 0x10u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 0x10u), hi = LD32(b + 0x14u);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnMemoryPoolBuilderGetSize", nvn_memory_pool_builder_get_size) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_POOL);
    if (b != 0u && guest_span(b + 0x18u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 0x18u), hi = LD32(b + 0x1Cu);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnMemoryPoolSetDebugLabel", nvn_memory_pool_set_debug_label) {
    tally(FAM_POOL);
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolSetDebugLabel(%08x): no-op, as in the reference\n", (unsigned)ARG(0));
    RET(0u);
}

// NVNboolean nvnMemoryPoolInitialize(NVNmemoryPool *, const NVNmemoryPoolBuilder *): the pool's storage is the
// guest address the builder was given, and every GPU address this file hands out is exactly that address -- the
// reference's rule ("GPU address == guest address"), which holds here because there is no separate GPU space.
HLE_FUNC("nvnMemoryPoolInitialize", nvn_memory_pool_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1);
    NvnPool *p;

    tally(FAM_POOL);
    if (guest == 0u || builder == 0u) {
        if (NVN_ONCE()) LOG("[nvn] nvnMemoryPoolInitialize(%08x, %08x): null object or builder; answering false\n",
                            (unsigned)guest, (unsigned)builder);
        RET(0u);
        return;
    }
    p = pool_new(guest);
    if (p == NULL) {
        if (NVN_ONCE()) LOG("[nvn] nvnMemoryPoolInitialize(%08x): all %u pool records are in use; answering false\n",
                            (unsigned)guest, (unsigned)NVN_MAX_POOLS);
        RET(0u);
        return;
    }
    p->device = LD32(builder);
    p->flags = LD32(builder + 8u);
    p->storage = LD32(builder + 0x10u);
    p->size = LD32(builder + 0x18u);
    mhgu_aot_graphics_range(p->storage, p->size);
    publish(guest, p->handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolInitialize(%08x): pool %u (debug id %llu) storage %08x size %u flags %#x%s\n",
            (unsigned)guest, (unsigned)p->handle, (unsigned long long)p->id, (unsigned)p->storage, (unsigned)p->size,
            (unsigned)p->flags, p->storage == 0u ? " -- WARNING: storage address 0, every buffer in it will "
                                                   "answer 0" : "");
    RET(1u);  // NVNboolean true
}

// NVNbufferAddress nvnMemoryPoolGetBufferAddress(const NVNmemoryPool *): a 64-bit GPU address, so RET64.
HLE_FUNC("nvnMemoryPoolGetBufferAddress", nvn_memory_pool_get_buffer_address) {
    uint32_t guest = ARG(0);
    NvnPool *p = guest ? pool_of(LD32(guest)) : NULL;

    tally(FAM_POOL);
    if (p == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnMemoryPoolGetBufferAddress(%08x): no live pool handle there; answering 0\n",
                (unsigned)guest);
        RET64(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolGetBufferAddress(%08x) -> %08x (pool %u)\n", (unsigned)guest,
            (unsigned)p->storage, (unsigned)p->handle);
    RET64(p->storage);
}

// NVNaddress nvnMemoryPoolMap(const NVNmemoryPool *): the pool's storage address, exactly as the reference
// answers it (objects.c:180: RET(HOST(NvnPool, A(0))->storage)) -- a plain 32-bit R0, no flag test (see
// nvnBufferMap's note: Map only returns the storage address).  The memory-managed pools attach what this
// returns, so the shared stub's 0 left every nvn-pool-backed manager without a region: the device chain was
// manager 20023610 [+0x58]==0 -> allocator 0x9bc00c guard -> null destination -> crash at the first container
// load.  The handle is read through the checked LD32, and the record is matched under the same discipline as
// GetBufferAddress: a dead or re-initialized pool answers 0 rather than a range this call did not own.
HLE_FUNC("nvnMemoryPoolMap", nvn_memory_pool_map) {
    uint32_t guest = ARG(0);
    NvnPool *p = guest ? pool_of(LD32(guest)) : NULL;

    tally(FAM_POOL);
    if (p == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnMemoryPoolMap(%08x): no live pool handle there; answering 0\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolMap(%08x) -> %08x (pool %u)\n", (unsigned)guest, (unsigned)p->storage,
            (unsigned)p->handle);
    RET(p->storage);
}

HLE_FUNC("nvnMemoryPoolMapVirtual", nvn_memory_pool_map_virtual) {
    uint32_t guest = ARG(0);
    NvnPool *p = guest ? pool_of(LD32(guest)) : NULL;

    tally(FAM_POOL);
    if (p == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnMemoryPoolMapVirtual(%08x): no live pool handle there; answering 0\n", (unsigned)guest);
        RET(0u);
        return;
    }
    // The reference answers NVN_TRUE (objects.c:190) for the map-into-GPU-VA request.  In this port a
    // pool's GPU address IS its guest address (the rule nvn.c states at the top), so the virtual mapping
    // exists by construction and true is the honest answer, not a faked success.
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolMapVirtual(%08x): the pool's GPU address is its guest address by this "
            "port's rule; NVN_TRUE\n", (unsigned)guest);
    RET(1u);
}

// size_t nvnMemoryPoolGetSize(const NVNmemoryPool *): the record's size, exactly as the reference answers
// it (objects.c:181).  A dead or mismatched pool answers 0 with a capped line, never a size this call did
// not own.
HLE_FUNC("nvnMemoryPoolGetSize", nvn_memory_pool_get_size) {
    uint32_t guest = ARG(0);
    NvnPool *p = guest ? pool_of(LD32(guest)) : NULL;

    tally(FAM_POOL);
    if (p == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnMemoryPoolGetSize(%08x): no live pool handle there; answering 0\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolGetSize(%08x) -> %u (pool %u)\n", (unsigned)guest, (unsigned)p->size,
            (unsigned)p->handle);
    RET(p->size);
}

// uint32_t nvnMemoryPoolGetFlags(const NVNmemoryPool *): the record's flags, as the reference answers it
// (objects.c:182).
HLE_FUNC("nvnMemoryPoolGetFlags", nvn_memory_pool_get_flags) {
    uint32_t guest = ARG(0);
    NvnPool *p = guest ? pool_of(LD32(guest)) : NULL;

    tally(FAM_POOL);
    if (p == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnMemoryPoolGetFlags(%08x): no live pool handle there; answering 0\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolGetFlags(%08x) -> %#x (pool %u)\n", (unsigned)guest, (unsigned)p->flags,
            (unsigned)p->handle);
    RET(p->flags);
}

// void nvnMemoryPoolFlushMappedRange(const NVNmemoryPool *, ptrdiff_t, size_t): the reference hands the
// range to backend_pool_written (objects.c:184).  This port has no such backend hook and none is needed:
// every CPU write to a pool's storage went through the bridge's checked copy into native memory, and there
// is no CP15 cache line this call could maintain.  The honest port is the accepted no-op the reference's
// null backend itself uses (backend_null.c:16).
//
// The font blit reaches this entry point at 0xd82bd4 with (low+0x1c0, [low+0x14]) -- the CPU span the map
// helper handed out, whole -- and that call is cache maintenance only, never an upload (see the texel
// section at nvnTextureWriteTexels: the upload is 0xd0ad48).  One sentence of this comment used to claim
// no native backend reads a pool's storage in this build; that was true when every texel transfer was a
// protocol no-op.  A reviewed atlas upload now reads the low's span, which lives in this pool (low+0x1c0),
// so the claim is scoped to what it always proved: this call itself has no cache work to do.
HLE_FUNC("nvnMemoryPoolFlushMappedRange", nvn_memory_pool_flush_mapped_range) {
    uint32_t guest = ARG(0), offset = ARG(1), size = ARG(2);
    NvnPool *p = guest ? pool_of(LD32(guest)) : NULL;

    tally(FAM_POOL);
    if (p == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnMemoryPoolFlushMappedRange(%08x): no live pool handle there\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolFlushMappedRange(%08x, %u, %u): a CPU write here already reached native "
            "memory through the bridge; no cache maintenance exists to do (null backend's own answer)\n",
            (unsigned)guest, (unsigned)offset, (unsigned)size);
    RET(0u);
}

// void nvnMemoryPoolInvalidateMappedRange(...): the reference's is a plain no-op (objects.c:188).
HLE_FUNC("nvnMemoryPoolInvalidateMappedRange", nvn_memory_pool_invalidate_mapped_range) {
    uint32_t guest = ARG(0);

    tally(FAM_POOL);
    if (NVN_ONCE())
        LOG("[nvn] nvnMemoryPoolInvalidateMappedRange(%08x): no-op, as in the reference\n", (unsigned)guest);
    (void)guest;
    RET(0u);
}

HLE_FUNC("nvnMemoryPoolFinalize", nvn_memory_pool_finalize) {
    uint32_t guest = ARG(0), handle = 0u, pool_handle = 0u, child_guest[NVN_MAX_TEXPOOLS];
    uint32_t sampler_child_guest[NVN_MAX_SAMPLERPOOLS];
    uint32_t child_n = 0u, sampler_child_n = 0u;
    uint64_t pool_id = 0u;
    NvnPool *p;
    bool first = NVN_ONCE();

    tally(FAM_POOL);
    if (!guest_u32(guest, &handle) || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnMemoryPoolFinalize(%08x): the object's handle word is not a readable/writable guest "
                "4-byte span; nothing released\n", (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    p = pool_of(handle);
    if (p == NULL) {
        nvn_table_leave();
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnMemoryPoolFinalize(%08x): no live pool handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    pool_handle = p->handle;
    pool_id = p->id;
    p->used = false;
    for (uint32_t i = 0; i < NVN_MAX_TEXTURES; i++) {
        NvnTexture *t = &g_textures[i];
        if (!t->used || t->pool != pool_handle || t->pool_guest != p->guest || t->pool_id != pool_id)
            continue;
        // The parent storage is gone: the texture keeps its identity but no longer resolves an address.
        t->pool = 0u;
        t->pool_guest = 0u;
        t->pool_id = 0u;
        t->address = 0u;
    }
    for (uint32_t i = 0; i < NVN_MAX_BUFFERS; i++) {
        NvnBuffer *b = &g_buffers[i];
        if (!b->used || b->pool != pool_handle || b->pool_guest != p->guest || b->pool_id != pool_id)
            continue;
        b->pool = 0u;
        b->pool_guest = 0u;
        b->pool_id = 0u;
        b->address = 0u;
    }
    for (uint32_t i = 0; i < NVN_MAX_TEXPOOLS; i++) {
        NvnTexPool *tp = &g_texpools[i];
        if (!tp->used || tp->parent_memory_pool_handle != pool_handle ||
            tp->parent_memory_pool_guest != p->guest || tp->parent_memory_pool_id != pool_id)
            continue;
        tp->used = false;
        if (tp->guest != 0u && tp->guest != guest && child_n < NVN_MAX_TEXPOOLS)
            child_guest[child_n++] = tp->guest;
    }
    // Baseline nvnMemoryPoolFinalize frees only the memory pool (objects.c:178) and leaves sampler entries
    // behind.  This port deliberately invalidates child sampler pools and their value registrations as a
    // conservative lifetime policy; it is not claimed as baseline behavior.
    for (uint32_t i = 0; i < NVN_MAX_SAMPLERPOOLS; i++) {
        NvnSamplerPool *sp = &g_samplerpools[i];
        if (!sp->used || sp->parent_memory_pool_handle != pool_handle ||
            sp->parent_memory_pool_guest != p->guest || sp->parent_memory_pool_id != pool_id)
            continue;
        sp->used = false;
        samplerreg_clear_pool_locked(sp->handle);
        sp->generation = sampler_new_generation_locked();
        if (sp->guest != 0u && sp->guest != guest && sampler_child_n < NVN_MAX_SAMPLERPOOLS)
            sampler_child_guest[sampler_child_n++] = sp->guest;
    }
    nvn_table_leave();
    ST32(guest, 0u);
    for (uint32_t i = 0; i < child_n; i++) {
        if (guest_span(child_guest[i], 4u, MHGU_AOT_PERM_W)) {
            ST32(child_guest[i], 0u);
        } else if (spend(&g_bad_handle, 8u)) {
            LOG("[nvn] nvnMemoryPoolFinalize: dependent texture-pool object %08x is not a writable guest "
                "4-byte span; its guest handle was not cleared, but the host record is invalid\n",
                (unsigned)child_guest[i]);
        }
    }
    for (uint32_t i = 0; i < sampler_child_n; i++) {
        if (guest_span(sampler_child_guest[i], 4u, MHGU_AOT_PERM_W)) {
            ST32(sampler_child_guest[i], 0u);
        } else if (spend(&g_bad_handle, 8u)) {
            LOG("[nvn] nvnMemoryPoolFinalize: dependent sampler-pool object %08x is not a writable guest "
                "4-byte span; its guest handle was not cleared, but the host record is invalid\n",
                (unsigned)sampler_child_guest[i]);
        }
    }
    if (first)
        LOG("[nvn] nvnMemoryPoolFinalize(%08x): pool %u (debug id %llu) released; %u dependent texture "
            "pool(s) and %u sampler pool(s) invalidated\n", (unsigned)guest, (unsigned)pool_handle,
            (unsigned long long)pool_id, (unsigned)child_n, (unsigned)sampler_child_n);
    RET(0u);
}

// ---- texture pools (descriptor identity, not descriptor contents) -----------------------------------------
// nvnTexturePoolInitialize(pool, const NVNmemoryPool *, ptrdiff_t offset, int count): the reference keeps its
// private 32-byte descriptor entries host-side and writes pool@8, offset@16, count@24 into the guest object.
// This port writes ONLY the opaque handle at +0, as every other object here does.  The descriptor base
// (parent storage + offset) is kept as an identity only: it is range-checked against the live memory pool,
// never read, and no 32-byte entry layout is assumed.  A failed Initialize leaves an existing pool of the
// same guest object untouched; only after every check does it clear that pool's old registrations.
HLE_FUNC("nvnTexturePoolInitialize", nvn_texture_pool_initialize) {
    uint32_t guest = ARG(0), mem_guest = ARG(1);
    int32_t offset = (int32_t)ARG(2);
    int32_t count = (int32_t)ARG(3);
    uint32_t parent_handle = 0u, handle = 0u;
    uint32_t parent_storage = 0u, parent_size = 0u;
    uint64_t descriptor_va = 0u;
    bool first = NVN_ONCE();
    bool ok = false;

    tally(FAM_TEXTURE);
    if (guest == 0u || mem_guest == 0u || offset < 0 || count <= 0 ||
        (uint32_t)count > NVN_TEXPOOL_MAX_COUNT ||
        !guest_span(guest, 4u, MHGU_AOT_PERM_W) || !guest_u32(mem_guest, &parent_handle)) {
        if (first)
            LOG("[nvn] nvnTexturePoolInitialize(%08x, %08x, %d, %d): null object/parent, negative offset, "
                "count outside 1..%u, or an invalid guest span; answering false, no state changed\n",
                (unsigned)guest, (unsigned)mem_guest, (int)offset, (int)count,
                (unsigned)NVN_TEXPOOL_MAX_COUNT);
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnPool *mp = pool_of(parent_handle);
        if (mp != NULL && mp->guest == mem_guest) {
            uint64_t start = (uint64_t)mp->storage + (uint64_t)(uint32_t)offset;
            uint64_t end = (uint64_t)mp->storage + (uint64_t)mp->size;
            if (mp->storage != 0u && mp->size != 0u && (uint32_t)offset < mp->size && start < end &&
                end <= MHGU_AOT_GUEST_LIMIT) {
                NvnTexPool *tp = texpool_claim_locked(guest);
                if (tp != NULL) {
                    handle = tp->handle;
                    memset(tp->title_sources, 0, sizeof tp->title_sources);
                    tp->title_generation = ++g_title_pool_generation;
                    tp->parent_memory_pool_handle = parent_handle;
                    tp->parent_memory_pool_guest = mem_guest;
                    tp->parent_memory_pool_id = mp->id;
                    tp->offset = (uint32_t)offset;
                    tp->count = (uint32_t)count;
                    tp->descriptor_va = start;
                    parent_storage = mp->storage;
                    parent_size = mp->size;
                    descriptor_va = start;
                    ok = true;
                }
            }
        }
    }
    nvn_table_leave();
    if (!ok) {
        if (first)
            LOG("[nvn] nvnTexturePoolInitialize(%08x): the parent memory pool is not live, the descriptor base "
                "is outside it/overflows 32 bits, or all %u texture-pool records are in use; answering false, "
                "old pool state kept\n", (unsigned)guest, (unsigned)NVN_MAX_TEXPOOLS);
        RET(0u);
        return;
    }
    publish(guest, handle);
    if (first)
        LOG("[nvn] nvnTexturePoolInitialize(%08x): texture pool %u, parent memory pool %08x storage %08x "
            "size %u, offset %u, count %u, descriptor base %016llx; base is an identity only and no descriptor "
            "entry is read\n", (unsigned)guest, (unsigned)handle, (unsigned)parent_handle,
            (unsigned)parent_storage, (unsigned)parent_size, (unsigned)offset, (unsigned)count,
            (unsigned long long)descriptor_va);
    RET(1u);
}

HLE_FUNC("nvnTexturePoolSetDebugLabel", nvn_texture_pool_set_debug_label) {
    tally(FAM_TEXTURE);
    if (NVN_ONCE())
        LOG("[nvn] nvnTexturePoolSetDebugLabel(%08x): no-op, as in the reference\n", (unsigned)ARG(0));
    RET(0u);
}

HLE_FUNC("nvnTexturePoolFinalize", nvn_texture_pool_finalize) {
    uint32_t guest = ARG(0), handle = 0u, pool_handle = 0u;
    uint64_t pool_id = 0u;
    NvnTexPool *tp;
    bool first = NVN_ONCE();

    tally(FAM_TEXTURE);
    if (!guest_u32(guest, &handle) || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTexturePoolFinalize(%08x): the object's handle word is not a readable/writable guest "
                "4-byte span; nothing released\n", (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    tp = texpool_of(handle);
    if (tp == NULL) {
        nvn_table_leave();
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTexturePoolFinalize(%08x): no live texture-pool handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    pool_handle = tp->handle;
    pool_id = tp->id;
    tp->used = false;
    nvn_table_leave();
    ST32(guest, 0u);
    if (first)
        LOG("[nvn] nvnTexturePoolFinalize(%08x): texture pool %u (debug id %llu) released\n",
            (unsigned)guest, (unsigned)pool_handle,
            (unsigned long long)pool_id);
    RET(0u);
}

// The getters answer the ORIGINAL guest object, offset and count, never a host pointer and never descriptor
// contents.  The guest object's +0 word is read only after a real 4-byte span check; the lookup is under g_lock.
HLE_FUNC("nvnTexturePoolGetMemoryPool", nvn_texture_pool_get_memory_pool) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    bool found = false, first = NVN_ONCE();

    tally(FAM_TEXTURE);
    if (guest_u32(guest, &handle)) {
        nvn_table_enter();
        NvnTexPool *tp = texpool_of(handle);
        if (tp != NULL) {
            answer = tp->parent_memory_pool_guest;
            found = true;
        }
        nvn_table_leave();
    }
    if (!found && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnTexturePoolGetMemoryPool(%08x): no live texture-pool handle there; answering 0\n",
            (unsigned)guest);
    if (first)
        LOG("[nvn] nvnTexturePoolGetMemoryPool(%08x) -> %08x (the original guest memory-pool object, not a "
            "host pointer)\n", (unsigned)guest, (unsigned)answer);
    RET(answer);
}

HLE_FUNC("nvnTexturePoolGetMemoryOffset", nvn_texture_pool_get_memory_offset) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    bool found = false, first = NVN_ONCE();

    tally(FAM_TEXTURE);
    if (guest_u32(guest, &handle)) {
        nvn_table_enter();
        NvnTexPool *tp = texpool_of(handle);
        if (tp != NULL) {
            answer = tp->offset;
            found = true;
        }
        nvn_table_leave();
    }
    if (!found && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnTexturePoolGetMemoryOffset(%08x): no live texture-pool handle there; answering 0\n",
            (unsigned)guest);
    if (first)
        LOG("[nvn] nvnTexturePoolGetMemoryOffset(%08x) -> %u\n", (unsigned)guest, (unsigned)answer);
    RET(answer);
}

HLE_FUNC("nvnTexturePoolGetSize", nvn_texture_pool_get_size) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    bool found = false, first = NVN_ONCE();

    tally(FAM_TEXTURE);
    if (guest_u32(guest, &handle)) {
        nvn_table_enter();
        NvnTexPool *tp = texpool_of(handle);
        if (tp != NULL) {
            answer = tp->count;
            found = true;
        }
        nvn_table_leave();
    }
    if (!found && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnTexturePoolGetSize(%08x): no live texture-pool handle there; answering 0\n",
            (unsigned)guest);
    if (first)
        LOG("[nvn] nvnTexturePoolGetSize(%08x) -> %u descriptor id(s)\n", (unsigned)guest, (unsigned)answer);
    RET(answer);
}

// ---- samplers (reference objects.c:458-578; source value state, never a GPU compiled descriptor) -------------
static uint32_t f32_bits(float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof u);
    return u;
}

static bool builder_state_read(uint32_t builder, NvnSamplerState *st) {
    if (builder == 0u || builder > UINT32_MAX - 8u || !guest_span(builder + 8u, 64u, MHGU_AOT_PERM_R)) return false;
    return mhgu_aot_read(builder + 8u, 64u, st).status == MHGU_AOT_OK;
}

static bool builder_state_write(uint32_t builder, const NvnSamplerState *st) {
    if (builder == 0u || builder > UINT32_MAX - 8u || !guest_span(builder + 8u, 64u, MHGU_AOT_PERM_W)) return false;
    return mhgu_aot_write(builder + 8u, 64u, st).status == MHGU_AOT_OK;
}

static bool sampler_state_get(uint32_t guest, NvnSamplerState *st) {
    uint32_t handle;
    NvnSampler *s;
    bool ok = false;
    if (!guest_u32(guest, &handle)) return false;
    nvn_table_enter();
    s = sampler_of(handle);
    if (s != NULL && s->guest == guest) {
        *st = s->state;
        ok = true;
    }
    nvn_table_leave();
    return ok;
}

// SamplerBuilder: device@0 (u64 guest identity, high word 0) then the 64-byte state@8.  SetDefaults writes only
// state@8 and preserves the device, exactly as objects.c:462-470 memsets SD (= builder+8).
HLE_FUNC("nvnSamplerBuilderSetDevice", nvn_sampler_builder_set_device) {
    uint32_t b = ARG(0), device = ARG(1);
    if (b == 0u || !guest_span(b, 8u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b, device);
    ST32(b + 4u, 0u);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderGetDevice", nvn_sampler_builder_get_device) {
    uint32_t b = ARG(0);
    if (b == 0u || !guest_span(b, 8u, MHGU_AOT_PERM_R)) {
        RET(0u);
        return;
    }
    RET(LD32(b));
}

HLE_FUNC("nvnSamplerBuilderSetDefaults", nvn_sampler_builder_set_defaults) {
    NvnSamplerState st;
    memset(&st, 0, sizeof st);
    st.wrap[0] = st.wrap[1] = st.wrap[2] = 1u;  // REPEAT
    st.lod_max = 1000.0f;
    st.max_aniso = 1.0f;
    st.compare_func = 4u;
    (void)builder_state_write(ARG(0), &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetMinMagFilter", nvn_sampler_builder_set_min_mag_filter) {
    NvnSamplerState st;
    uint32_t b = ARG(0);
    if (!builder_state_read(b, &st) || !guest_span(b + 8u, 64u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    st.min_filter = ARG(1);
    st.mag_filter = ARG(2);
    (void)builder_state_write(b, &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetWrapMode", nvn_sampler_builder_set_wrap_mode) {
    NvnSamplerState st;
    uint32_t b = ARG(0);
    if (!builder_state_read(b, &st) || !guest_span(b + 8u, 64u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    st.wrap[0] = ARG(1);
    st.wrap[1] = ARG(2);
    st.wrap[2] = ARG(3);
    (void)builder_state_write(b, &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetLodClamp", nvn_sampler_builder_set_lod_clamp) {
    NvnSamplerState st;
    uint32_t b = ARG(0);
    if (!builder_state_read(b, &st) || !guest_span(b + 8u, 64u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    st.lod_min = ARGF(0);
    st.lod_max = ARGF(1);
    (void)builder_state_write(b, &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetLodBias", nvn_sampler_builder_set_lod_bias) {
    NvnSamplerState st;
    uint32_t b = ARG(0);
    if (!builder_state_read(b, &st) || !guest_span(b + 8u, 64u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    st.lod_bias = ARGF(0);
    (void)builder_state_write(b, &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetCompare", nvn_sampler_builder_set_compare) {
    NvnSamplerState st;
    uint32_t b = ARG(0);
    if (!builder_state_read(b, &st) || !guest_span(b + 8u, 64u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    st.compare_mode = ARG(1);
    st.compare_func = ARG(2);
    (void)builder_state_write(b, &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetBorderColor", nvn_sampler_builder_set_border_color) {
    NvnSamplerState st;
    uint32_t b = ARG(0), src = ARG(1);
    if (!builder_state_read(b, &st) || !guest_span(b + 8u, 64u, MHGU_AOT_PERM_W) ||
        !guest_span(src, 16u, MHGU_AOT_PERM_R)) {
        RET(0u);
        return;
    }
    if (mhgu_aot_read(src, 16u, st.border).status != MHGU_AOT_OK) {
        RET(0u);
        return;
    }
    (void)builder_state_write(b, &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetBorderColori", nvn_sampler_builder_set_border_colori) {
    nvn_sampler_builder_set_border_color(c);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetBorderColorui", nvn_sampler_builder_set_border_colorui) {
    nvn_sampler_builder_set_border_color(c);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetMaxAnisotropy", nvn_sampler_builder_set_max_anisotropy) {
    NvnSamplerState st;
    uint32_t b = ARG(0);
    if (!builder_state_read(b, &st) || !guest_span(b + 8u, 64u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    st.max_aniso = ARGF(0);
    (void)builder_state_write(b, &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetReductionFilter", nvn_sampler_builder_set_reduction_filter) {
    NvnSamplerState st;
    uint32_t b = ARG(0);
    if (!builder_state_read(b, &st) || !guest_span(b + 8u, 64u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    st.reduction = ARG(1);
    (void)builder_state_write(b, &st);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderSetLodSnap", nvn_sampler_builder_set_lod_snap) {
    RET(0u);  // reference no-op (objects.c:480)
}

HLE_FUNC("nvnSamplerBuilderGetMinMagFilter", nvn_sampler_builder_get_min_mag_filter) {
    NvnSamplerState st;
    uint32_t b = ARG(0), a = ARG(1), m = ARG(2);
    if (!builder_state_read(b, &st) || !guest_span(a, 4u, MHGU_AOT_PERM_W) || !guest_span(m, 4u, MHGU_AOT_PERM_W))
        RET(0u);
    else {
        ST32(a, st.min_filter);
        ST32(m, st.mag_filter);
        RET(0u);
    }
}

HLE_FUNC("nvnSamplerBuilderGetWrapMode", nvn_sampler_builder_get_wrap_mode) {
    NvnSamplerState st;
    uint32_t b = ARG(0), out = ARG(1);
    if (!builder_state_read(b, &st) || !guest_span(out, 12u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    for (uint32_t i = 0; i < 3u; i++) ST32(out + 4u * i, st.wrap[i]);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderGetLodClamp", nvn_sampler_builder_get_lod_clamp) {
    NvnSamplerState st;
    uint32_t b = ARG(0), a = ARG(1), m = ARG(2);
    if (!builder_state_read(b, &st) || !guest_span(a, 4u, MHGU_AOT_PERM_W) || !guest_span(m, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(a, f32_bits(st.lod_min));
    ST32(m, f32_bits(st.lod_max));
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderGetLodBias", nvn_sampler_builder_get_lod_bias) {
    NvnSamplerState st;
    if (!builder_state_read(ARG(0), &st)) {
        RETF(0.0f);
        return;
    }
    RETF(st.lod_bias);
}

HLE_FUNC("nvnSamplerBuilderGetCompare", nvn_sampler_builder_get_compare) {
    NvnSamplerState st;
    uint32_t b = ARG(0), a = ARG(1), m = ARG(2);
    if (!builder_state_read(b, &st) || !guest_span(a, 4u, MHGU_AOT_PERM_W) || !guest_span(m, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(a, st.compare_mode);
    ST32(m, st.compare_func);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderGetBorderColor", nvn_sampler_builder_get_border_color) {
    NvnSamplerState st;
    uint32_t out = ARG(1);
    if (!builder_state_read(ARG(0), &st) || !guest_span(out, 16u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    (void)mhgu_aot_write(out, 16u, st.border);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderGetBorderColori", nvn_sampler_builder_get_border_colori) {
    nvn_sampler_builder_get_border_color(c);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderGetBorderColorui", nvn_sampler_builder_get_border_colorui) {
    nvn_sampler_builder_get_border_color(c);
    RET(0u);
}

HLE_FUNC("nvnSamplerBuilderGetMaxAnisotropy", nvn_sampler_builder_get_max_anisotropy) {
    NvnSamplerState st;
    if (!builder_state_read(ARG(0), &st)) {
        RETF(0.0f);
        return;
    }
    RETF(st.max_aniso);
}

HLE_FUNC("nvnSamplerBuilderGetReductionFilter", nvn_sampler_builder_get_reduction_filter) {
    NvnSamplerState st;
    if (!builder_state_read(ARG(0), &st)) {
        RET(0u);
        return;
    }
    RET(st.reduction);
}

HLE_FUNC("nvnSamplerBuilderGetLodSnap", nvn_sampler_builder_get_lod_snap) {
    RETF(0.0f);
}

// Sampler objects: Initialize snapshots the builder's 64 value bytes into a host record; the guest object gets
// only an opaque handle.  Finalize never touches pool registrations, which are independent value copies.
HLE_FUNC("nvnSamplerInitialize", nvn_sampler_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1), handle = 0u;
    NvnSamplerState st;
    NvnSampler *s;
    tally(FAM_TEXTURE);
    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_W) || !builder_state_read(builder, &st)) {
        RET(0u);
        return;
    }
    nvn_table_enter();
    s = sampler_claim_locked(guest);
    if (s != NULL) {
        s->state = st;
        handle = s->handle;
    }
    nvn_table_leave();
    if (s == NULL) {
        RET(0u);
        return;
    }
    publish(guest, handle);
    RET(1u);
}

HLE_FUNC("nvnSamplerFinalize", nvn_sampler_finalize) {
    uint32_t guest = ARG(0), handle = 0u;
    NvnSampler *s;
    bool live = false;
    tally(FAM_TEXTURE);
    if (!guest_u32(guest, &handle) || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    nvn_table_enter();
    s = sampler_of(handle);
    if (s != NULL && s->guest == guest) {
        s->used = false;
        live = true;
    }
    nvn_table_leave();
    if (live) ST32(guest, 0u);
    RET(0u);
}

HLE_FUNC("nvnSamplerSetDebugLabel", nvn_sampler_set_debug_label) { RET(0u); }

HLE_FUNC("nvnSamplerGetMinMagFilter", nvn_sampler_get_min_mag_filter) {
    NvnSamplerState st;
    uint32_t a = ARG(1), m = ARG(2);
    if (!sampler_state_get(ARG(0), &st) || !guest_span(a, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(m, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(a, st.min_filter);
    ST32(m, st.mag_filter);
    RET(0u);
}

HLE_FUNC("nvnSamplerGetWrapMode", nvn_sampler_get_wrap_mode) {
    NvnSamplerState st;
    uint32_t out = ARG(1);
    if (!sampler_state_get(ARG(0), &st) || !guest_span(out, 12u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    for (uint32_t i = 0; i < 3u; i++) ST32(out + 4u * i, st.wrap[i]);
    RET(0u);
}

HLE_FUNC("nvnSamplerGetLodClamp", nvn_sampler_get_lod_clamp) {
    NvnSamplerState st;
    uint32_t a = ARG(1), m = ARG(2);
    if (!sampler_state_get(ARG(0), &st) || !guest_span(a, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(m, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(a, f32_bits(st.lod_min));
    ST32(m, f32_bits(st.lod_max));
    RET(0u);
}

HLE_FUNC("nvnSamplerGetLodBias", nvn_sampler_get_lod_bias) {
    NvnSamplerState st;
    if (!sampler_state_get(ARG(0), &st)) {
        RETF(0.0f);
        return;
    }
    RETF(st.lod_bias);
}

HLE_FUNC("nvnSamplerGetCompare", nvn_sampler_get_compare) {
    NvnSamplerState st;
    uint32_t a = ARG(1), m = ARG(2);
    if (!sampler_state_get(ARG(0), &st) || !guest_span(a, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(m, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(a, st.compare_mode);
    ST32(m, st.compare_func);
    RET(0u);
}

HLE_FUNC("nvnSamplerGetBorderColor", nvn_sampler_get_border_color) {
    NvnSamplerState st;
    uint32_t out = ARG(1);
    if (!sampler_state_get(ARG(0), &st) || !guest_span(out, 16u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    (void)mhgu_aot_write(out, 16u, st.border);
    RET(0u);
}

HLE_FUNC("nvnSamplerGetBorderColori", nvn_sampler_get_border_colori) {
    nvn_sampler_get_border_color(c);
    RET(0u);
}

HLE_FUNC("nvnSamplerGetBorderColorui", nvn_sampler_get_border_colorui) {
    nvn_sampler_get_border_color(c);
    RET(0u);
}

HLE_FUNC("nvnSamplerGetMaxAnisotropy", nvn_sampler_get_max_anisotropy) {
    NvnSamplerState st;
    if (!sampler_state_get(ARG(0), &st)) {
        RETF(0.0f);
        return;
    }
    RETF(st.max_aniso);
}

HLE_FUNC("nvnSamplerGetReductionFilter", nvn_sampler_get_reduction_filter) {
    NvnSamplerState st;
    if (!sampler_state_get(ARG(0), &st)) {
        RET(0u);
        return;
    }
    RET(st.reduction);
}

HLE_FUNC("nvnSamplerCompare", nvn_sampler_compare) {
    NvnSamplerState a, b;
    RET(sampler_state_get(ARG(0), &a) && sampler_state_get(ARG(1), &b) &&
                memcmp(&a, &b, sizeof a) == 0
            ? 1u
            : 0u);
}

HLE_FUNC("nvnSamplerGetDebugID", nvn_sampler_get_debug_id) { RET64(ARG(0)); }

// SamplerPool: source ABI is (pool, mempool, ptrdiff_t offset32, int count) in r0..r3.  The descriptor base is
// only an identity/range check; count*32 guest bytes are never read or written.  Register copies the 64-byte
// source value state, not a 32-byte GPU compiled descriptor.
HLE_FUNC("nvnSamplerPoolInitialize", nvn_sampler_pool_initialize) {
    uint32_t guest = ARG(0), mem_guest = ARG(1), parent_handle = 0u, handle = 0u;
    int32_t offset = (int32_t)ARG(2), count = (int32_t)ARG(3);
    bool ok = false;
    tally(FAM_TEXTURE);
    if (guest == 0u || mem_guest == 0u || offset < 0 || count <= 0 ||
        (uint32_t)count > NVN_SAMPLERPOOL_MAX_COUNT || !guest_span(guest, 4u, MHGU_AOT_PERM_W) ||
        !guest_u32(mem_guest, &parent_handle)) {
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnPool *mp = pool_of(parent_handle);
        if (mp != NULL && mp->guest == mem_guest) {
            uint64_t start = (uint64_t)mp->storage + (uint64_t)(uint32_t)offset;
            uint64_t bytes = (uint64_t)(uint32_t)count * 32u;
            uint64_t end = start + bytes;
            if (mp->storage != 0u && mp->size != 0u && (uint32_t)offset < mp->size &&
                bytes <= (uint64_t)mp->size - (uint64_t)(uint32_t)offset && end >= start &&
                end <= MHGU_AOT_GUEST_LIMIT) {
                NvnSamplerPool *sp = samplerpool_claim_locked(guest);
                if (sp != NULL) {
                    handle = sp->handle;
                    samplerreg_clear_pool_locked(handle);
                    sp->parent_memory_pool_handle = parent_handle;
                    sp->parent_memory_pool_guest = mem_guest;
                    sp->parent_memory_pool_id = mp->id;
                    sp->offset = (uint32_t)offset;
                    sp->count = (uint32_t)count;
                    sp->descriptor_va = start;
                    ok = true;
                }
            }
        }
    }
    nvn_table_leave();
    if (!ok) {
        RET(0u);
        return;
    }
    publish(guest, handle);
    RET(1u);
}

// Baseline nvnSamplerPoolFinalize is a no-op (objects.c:560); this port invalidates the pool and clears its
// value registrations as an explicit conservative lifetime policy.  Reinit likewise gets a new generation.
HLE_FUNC("nvnSamplerPoolFinalize", nvn_sampler_pool_finalize) {
    uint32_t guest = ARG(0), handle = 0u;
    NvnSamplerPool *sp;
    bool live = false;
    tally(FAM_TEXTURE);
    if (!guest_u32(guest, &handle) || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    nvn_table_enter();
    sp = samplerpool_of(handle);
    if (sp != NULL && sp->guest == guest) {
        sp->used = false;
        samplerreg_clear_pool_locked(sp->handle);
        sp->generation = sampler_new_generation_locked();
        live = true;
    }
    nvn_table_leave();
    if (live) ST32(guest, 0u);
    RET(0u);
}

HLE_FUNC("nvnSamplerPoolSetDebugLabel", nvn_sampler_pool_set_debug_label) { RET(0u); }

HLE_FUNC("nvnSamplerPoolGetMemoryPool", nvn_sampler_pool_get_memory_pool) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    if (guest_u32(guest, &handle)) {
        nvn_table_enter();
        NvnSamplerPool *sp = samplerpool_of(handle);
        if (sp != NULL && sp->guest == guest) answer = sp->parent_memory_pool_guest;
        nvn_table_leave();
    }
    RET(answer);
}

HLE_FUNC("nvnSamplerPoolGetMemoryOffset", nvn_sampler_pool_get_memory_offset) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    if (guest_u32(guest, &handle)) {
        nvn_table_enter();
        NvnSamplerPool *sp = samplerpool_of(handle);
        if (sp != NULL && sp->guest == guest) answer = sp->offset;
        nvn_table_leave();
    }
    RET(answer);
}

HLE_FUNC("nvnSamplerPoolGetSize", nvn_sampler_pool_get_size) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    if (guest_u32(guest, &handle)) {
        nvn_table_enter();
        NvnSamplerPool *sp = samplerpool_of(handle);
        if (sp != NULL && sp->guest == guest) answer = sp->count;
        nvn_table_leave();
    }
    RET(answer);
}

HLE_FUNC("nvnSamplerPoolRegisterSampler", nvn_sampler_pool_register_sampler) {
    uint32_t pool_guest = ARG(0), sampler_guest = ARG(2), pool_handle = 0u, sampler_handle = 0u;
    int32_t id = (int32_t)ARG(1);
    bool ok = false;
    tally(FAM_TEXTURE);
    if (guest_u32(pool_guest, &pool_handle) && guest_u32(sampler_guest, &sampler_handle)) {
        nvn_table_enter();
        NvnSamplerPool *sp = samplerpool_of(pool_handle);
        NvnSampler *s = sampler_of(sampler_handle);
        if (sp != NULL && sp->guest == pool_guest && s != NULL && s->guest == sampler_guest)
            ok = samplerreg_set_locked(sp, id, &s->state, sampler_handle, sampler_guest);
        nvn_table_leave();
    }
    if (!ok && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnSamplerPoolRegisterSampler(%08x, id %d, %08x): pool/sampler not live or id outside "
            "0..%u; no entry changed\n", (unsigned)pool_guest, (int)id, (unsigned)sampler_guest,
            (unsigned)NVN_SAMPLERPOOL_MAX_COUNT);
    RET(0u);
}

HLE_FUNC("nvnSamplerPoolRegisterSamplerBuilder", nvn_sampler_pool_register_sampler_builder) {
    uint32_t pool_guest = ARG(0), builder = ARG(2), pool_handle = 0u;
    int32_t id = (int32_t)ARG(1);
    NvnSamplerState st;
    bool ok = false;
    tally(FAM_TEXTURE);
    if (guest_u32(pool_guest, &pool_handle) && builder_state_read(builder, &st)) {
        nvn_table_enter();
        NvnSamplerPool *sp = samplerpool_of(pool_handle);
        if (sp != NULL && sp->guest == pool_guest)
            ok = samplerreg_set_locked(sp, id, &st, 0u, builder);
        nvn_table_leave();
    }
    if (!ok && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnSamplerPoolRegisterSamplerBuilder(%08x, id %d, %08x): builder/pool invalid or id "
            "outside 0..%u; no entry changed\n", (unsigned)pool_guest, (int)id, (unsigned)builder,
            (unsigned)NVN_SAMPLERPOOL_MAX_COUNT);
    RET(0u);
}

// ---- programs -------------------------------------------------------------------------------------------
// The host program is a fixed BSS record; the guest NVNprogram holds only its opaque handle at +0.  The id is a
// lifetime identity, while source_epoch advances only when SetShaders replaces the source array.  The source
// metadata is validated and stored for the object's lifetime; no shader is compiled or executed.
static NvnProgram g_programs[NVN_MAX_PROGRAMS];

static NvnProgram *prog_of(uint32_t handle) {
    uint32_t slot = (handle & NVN_SLOT_MASK) - 1u;
    if ((handle >> NVN_KIND_SHIFT) != NVN_KIND_PROGRAM || slot >= NVN_MAX_PROGRAMS) return NULL;
    return g_programs[slot].used && g_programs[slot].handle == handle ? &g_programs[slot] : NULL;
}

// Claim the slot already owned by this guest object, else a free slot.  A new lifetime gets a fresh monotonic
// id and zero source state.  Called only with g_lock held.
static NvnProgram *program_claim_locked(uint32_t guest) {
    NvnProgram *p = NULL;
    if (g_next_id == UINT64_MAX) return NULL;  // never wrap a lifetime id
    for (uint16_t n = program_index.head[object_bucket(guest)]; n; n = program_links[n - 1u]) {
        if (g_programs[n - 1u].guest == guest) {
            p = &g_programs[n - 1u];
            break;
        }
    }
    if (!p) {
        uint16_t n = object_claim(&program_index, program_links, NVN_MAX_PROGRAMS, guest);
        if (!n) return NULL;
        p = &g_programs[n - 1u];
    }
    memset(p, 0, sizeof *p);
    p->used = true;
    p->handle = NVN_HANDLE(NVN_KIND_PROGRAM, (uint32_t)(p - g_programs));
    p->guest = guest;
    p->id = g_next_id++;
    return p;
}

// Read and validate one source stage from the guest descriptor/header/control.  Only the baseline-proven
// subset is accepted: marker 0x12345678, SPH0 at +0x30, the baseline stage codes, and control fields at
// +0x6FC/+0x700.  No opcode is scanned, no code length is inferred, and no Nvidia code is decoded.
static bool program_read_stage(uint64_t code_addr, uint32_t control, NvnProgramStage *out,
                               uint32_t *stage_out) {
    uint8_t header[NVN_PROGRAM_HEADER_BYTES];
    uint32_t marker, sph0, code, stage_code, ctl[2];
    NvnProgramStage st;
    uint64_t cstart, cend;
    mhgu_aot_result rr;

    if (code_addr == 0u || code_addr > (uint64_t)UINT32_MAX || control == 0u) return false;
    code = (uint32_t)code_addr;
    if (!guest_span(code, (uint32_t)sizeof header, MHGU_AOT_PERM_R)) return false;
    rr = mhgu_aot_read(code, (uint32_t)sizeof header, header);
    if (rr.status != MHGU_AOT_OK) return false;
    memcpy(&marker, header, sizeof marker);
    if (marker != 0x12345678u) return false;
    memcpy(&sph0, header + 0x30u, sizeof sph0);
    stage_code = (sph0 >> 10) & 0xfu;
    switch (stage_code) {
    case 1u: *stage_out = 0u; break;  // vertex
    case 5u: *stage_out = 1u; break;  // fragment
    case 4u: *stage_out = 2u; break;  // geometry
    case 2u: *stage_out = 3u; break;  // tess control
    case 3u: *stage_out = 4u; break;  // tess eval
    default: return false;             // no unproven compute/default fallback
    }
    if (control > UINT32_MAX - 0x704u || !guest_span(control, 0x704u, MHGU_AOT_PERM_R)) return false;
    rr = mhgu_aot_read(control + 0x6FCu, 8u, ctl);
    if (rr.status != MHGU_AOT_OK) return false;
    memset(&st, 0, sizeof st);
    st.code_addr = code_addr;
    st.control_va = control;
    st.const_size = ctl[0];
    st.const_offset = ctl[1];
    st.stage = *stage_out;
    st.header_bytes = NVN_PROGRAM_HEADER_BYTES;
    st.constant_span_valid = st.const_size == 0u ? 1u : 0u;
    if (st.const_size != 0u) {
        cstart = (uint64_t)code + (uint64_t)st.const_offset;
        cend = cstart + (uint64_t)st.const_size;
        if (cend < cstart) return false;
        if (cstart <= (uint64_t)UINT32_MAX && guest_span((uint32_t)cstart, st.const_size, MHGU_AOT_PERM_R))
            st.constant_span_valid = 1u;
    }
    *out = st;
    return true;
}

// Read the complete descriptor array before touching the program.  The base stride is 16 for NVNshaderData and
// 24 for NVNshaderDataExt; only +0 (u64 data) and +8 (u32 control) are consumed.  The Ext +16 debug field is not
// read and is not a flag.  A bad descriptor leaves every old stage untouched.
static void program_set_shaders_common(Cpu *c, uint32_t stride) {
    uint32_t guest = ARG(0), data = ARG(2), handle = 0u;
    int32_t n = (int32_t)ARG(1);
    NvnProgramStage tmp[NVN_PROG_STAGES];
    uint32_t stage_count = 0u, seen = 0u;
    uint64_t program_id = 0u;
    NvnProgram *p;
    bool ok = false;
    bool first = NVN_ONCE();

    memset(tmp, 0, sizeof tmp);
    if (guest == 0u || n < 0 || n > (int32_t)NVN_PROG_STAGES) goto done;
    if (n != 0) {
        uint64_t bytes = (uint64_t)(uint32_t)n * (uint64_t)stride;
        if (data == 0u || bytes > (uint64_t)UINT32_MAX ||
            !guest_span(data, (uint32_t)bytes, MHGU_AOT_PERM_R))
            goto done;
    }
    if (!guest_u32(guest, &handle)) goto done;
    nvn_table_enter();
    p = prog_of(handle);
    if (p == NULL || !p->used || p->guest != guest) {
        nvn_table_leave();
        goto done;
    }
    program_id = p->id;
    nvn_table_leave();
    for (int32_t i = 0; i < n; i++) {
        uint32_t off = (uint32_t)i * stride;
        uint64_t code = LD64(data + off);
        uint32_t control = LD32(data + off + 8u);
        NvnProgramStage st;
        uint32_t stage;
        if (!program_read_stage(code, control, &st, &stage) || (seen & (1u << stage)) != 0u) goto done;
        seen |= 1u << stage;
        tmp[stage] = st;
        stage_count++;
    }
    nvn_table_enter();
    p = prog_of(handle);
    if (p == NULL || !p->used || p->guest != guest || p->id != program_id ||
        p->source_epoch == UINT64_MAX) {
        nvn_table_leave();
        goto done;
    }
    p->source_epoch++;
    memcpy(p->stages, tmp, sizeof tmp);
    p->stage_mask = seen;
    p->stage_count = stage_count;
    p->source_metadata_accepted = 1u;
    nvn_table_leave();
    ok = true;
done:
    if (first)
        LOG("[nvn] %s(%08x, %d, %08x): %s; source metadata only, no shader is compiled and no native pipeline "
            "is ready\n", stride == 16u ? "nvnProgramSetShaders" : "nvnProgramSetShadersExt", (unsigned)guest,
            (int)n, (unsigned)data, ok ? "array accepted atomically" : "failed closed, old stages kept");
    RET(ok ? 1u : 0u);
}

HLE_FUNC("nvnProgramInitialize", nvn_program_initialize) {
    uint32_t guest = ARG(0), handle = 0u;
    uint64_t id = 0u;
    NvnProgram *p;
    bool first = NVN_ONCE();

    tally(FAM_PROGRAM);
    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        if (first) LOG("[nvn] nvnProgramInitialize(%08x): not a writable guest object; answering false\n",
                       (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    p = program_claim_locked(guest);
    if (p != NULL) {
        handle = p->handle;
        id = p->id;
        publish(guest, handle);
    }
    nvn_table_leave();
    if (p == NULL) {
        if (first) LOG("[nvn] nvnProgramInitialize(%08x): program table full or id exhausted; answering false\n",
                       (unsigned)guest);
        RET(0u);
        return;
    }
    if (first)
        LOG("[nvn] nvnProgramInitialize(%08x): program %u (debug id %llu), opaque guest handle only; no host "
            "pointer and no shader compiled\n", (unsigned)guest, (unsigned)handle, (unsigned long long)id);
    RET(1u);
}

HLE_FUNC("nvnProgramSetDebugLabel", nvn_program_set_debug_label) {
    tally(FAM_PROGRAM);
    if (NVN_ONCE())
        LOG("[nvn] nvnProgramSetDebugLabel(%08x): no-op, as in the reference\n", (unsigned)ARG(0));
    RET(0u);
}

HLE_FUNC("nvnProgramFinalize", nvn_program_finalize) {
    uint32_t guest = ARG(0), handle = 0u, old_handle = 0u;
    uint64_t old_id = 0u;
    NvnProgram *p;
    bool first = NVN_ONCE();

    tally(FAM_PROGRAM);
    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W)) {
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnProgramFinalize(%08x): not a readable/writable guest object; nothing released\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    if (guest_u32(guest, &handle)) {
        p = prog_of(handle);
        if (p != NULL && p->used && p->guest == guest) {
            old_handle = p->handle;
            old_id = p->id;
            object_drop(&program_index, program_links, (uint16_t)(p - g_programs + 1), guest);
            memset(p, 0, sizeof *p);
        }
    }
    ST32(guest, 0u);
    nvn_table_leave();
    if (first)
        LOG("[nvn] nvnProgramFinalize(%08x): old handle %u id %llu invalidated; guest +0 is 0\n",
            (unsigned)guest, (unsigned)old_handle, (unsigned long long)old_id);
    RET(0u);
}

HLE_FUNC("nvnProgramSetShaders", nvn_program_set_shaders) {
    tally(FAM_PROGRAM);
    program_set_shaders_common(c, 16u);
}

HLE_FUNC("nvnProgramSetShadersExt", nvn_program_set_shaders_ext) {
    tally(FAM_PROGRAM);
    program_set_shaders_common(c, 24u);
}

// NVNboolean nvnProgramSetSubroutineLinkage(NVNprogram *, ...): the reference is a bare `RET(1)` and reads none of
// its arguments (objects.c:591) -- subroutine linkage is driver-side state it does not model, so there is no field
// to store and this port stores none either: nothing is compiled, no link is claimed, and SetShaders /
// SetShadersExt / source_metadata_accepted are untouched by this entry point.  What it does keep is this port's
// own identity rule: the program word must resolve to a live program record, or the answer is an honest false
// rather than the reference's unconditional true.
HLE_FUNC("nvnProgramSetSubroutineLinkage", nvn_program_set_subroutine_linkage) {
    uint32_t guest = ARG(0), handle = 0u;
    NvnProgram *p;
    bool ok = false;

    tally(FAM_PROGRAM);
    if (guest_u32(guest, &handle)) {
        nvn_table_enter();
        p = prog_of(handle);
        ok = p != NULL && p->used && p->guest == guest;
        nvn_table_leave();
    }
    if (ok) {
        if (NVN_ONCE())
            LOG("[nvn] nvnProgramSetSubroutineLinkage(%08x): reference no-op (objects.c:591); answering true, "
                "nothing stored, nothing linked\n", (unsigned)guest);
        RET(1u);
        return;
    }
    if (spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnProgramSetSubroutineLinkage(%08x): no live program record at that guest identity; "
            "answering false\n", (unsigned)guest);
    RET(0u);
}

// Called under g_lock. Every overwrite invalidates the old key, including
// image/view registrations. A full observation table only loses evidence.
static void title_source_set_locked(NvnTexPool *pool, uint32_t slot, const NvnTexture *texture) {
    NvnTitleSource *free_entry = NULL;
    for (unsigned i = 0; i < NVN_TITLE_SOURCES; ++i) {
        NvnTitleSource *entry = &pool->title_sources[i];
        if (entry->slot == slot) entry->lifetime = 0u;
        if (!entry->lifetime && !free_entry) free_entry = entry;
    }
    if (free_entry && texture && texture->width == 1920u && texture->height == 1080u)
        *free_entry = (NvnTitleSource){slot, texture->handle, texture->id};
}

static uint64_t title_source_get_locked(const NvnCmdBuf *cb, uint32_t slot) {
    NvnTexPool *pool = texpool_of(cb->title_pool_handle);
    if (!pool || !pool->title_generation || pool->title_generation != cb->title_pool_generation ||
        slot >= pool->count) return 0u;
    NvnPool *mem = pool_of(pool->parent_memory_pool_handle);
    if (!mem || mem->guest != pool->parent_memory_pool_guest ||
        mem->id != pool->parent_memory_pool_id) return 0u;
    for (unsigned i = 0; i < NVN_TITLE_SOURCES; ++i) {
        const NvnTitleSource *entry = &pool->title_sources[i];
        if (!entry->lifetime || entry->slot != slot) continue;
        NvnTexture *texture = tex_of(entry->handle);
        if (texture && texture->id == entry->lifetime && texture_parent_live_locked(texture, NULL))
            return texture->id;
    }
    return 0u;
}

// RegisterTexture and RegisterImage are the same reference path (both call register_texture), so both are
// implemented from one helper.  The id is int32 and must be in [0, count); the texture object pointer must be
// a readable 4-byte guest span and its +0 word must name a live texture.
static void texture_pool_register_common(Cpu *c, bool image, bool first) {
    uint32_t pool_guest = ARG(0), id_raw = ARG(1), texture_guest = ARG(2), view = ARG(3);
    int32_t id = (int32_t)id_raw;
    uint32_t pool_handle = 0u, texture_handle = 0u;
    bool ok = false;

    if (pool_guest != 0u && guest_u32(pool_guest, &pool_handle)) {
        if (!texture_guest || !guest_u32(texture_guest, &texture_handle)) texture_handle = 0u;
        nvn_table_enter();
        NvnTexPool *pool = texpool_of(pool_handle);
        NvnTexture *texture = tex_of(texture_handle);
        NvnPool *pool_mem = NULL;
        if (pool != NULL && pool->guest == pool_guest)
            pool_mem = pool->parent_memory_pool_handle ? pool_of(pool->parent_memory_pool_handle) : NULL;
        ok = pool != NULL && texture != NULL && id >= 0 && (uint32_t)id < pool->count &&
             pool_mem != NULL && pool_mem->guest == pool->parent_memory_pool_guest &&
             pool_mem->id == pool->parent_memory_pool_id && texture->guest == texture_guest &&
             texture_parent_live_locked(texture, NULL);
        if (pool && pool->guest == pool_guest && id_raw < pool->count)
            title_source_set_locked(pool, id_raw, ok && !image && !view ? texture : NULL);
        nvn_table_leave();
    }
    if (first)
        LOG("[nvn] nvnTexturePoolRegister%s(%08x, id %d, texture %08x, view %08x): %s; tracking full-size "
            "unviewed title identities only\n", image ? "Image" : "Texture",
            (unsigned)pool_guest, (int)id, (unsigned)texture_guest, (unsigned)view,
            ok ? "key valid" : "REFUSED (key/span/range/lifetime invalid)");
}


HLE_FUNC("nvnTexturePoolRegisterTexture", nvn_texture_pool_register_texture) {
    bool first = NVN_ONCE();
    tally(FAM_TEXTURE);
    texture_pool_register_common(c, false, first);
    RET(0u);
}

HLE_FUNC("nvnTexturePoolRegisterImage", nvn_texture_pool_register_image) {
    bool first = NVN_ONCE();
    tally(FAM_TEXTURE);
    texture_pool_register_common(c, true, first);
    RET(0u);
}


// ---- buffers --------------------------------------------------------------------------------------------
// Builder layout, from the reference: device@0 pool@8 offset@0x10 size@0x18 (0x20 bytes).
HLE_FUNC("nvnBufferBuilderSetDefaults", nvn_buffer_builder_set_defaults) {
    uint32_t b = ARG(0);
    tally(FAM_BUFFER);
    guest_zero(b + 8u, 0x18u);  // the device word at 0 is left alone, as the reference leaves it
    if (NVN_ONCE()) LOG("[nvn] nvnBufferBuilderSetDefaults(%08x): pool/offset/size zeroed\n", (unsigned)b);
    RET(0u);
}

HLE_FUNC("nvnBufferBuilderSetDevice", nvn_buffer_builder_set_device) {
    uint32_t b = ARG(0), device = ARG(1);
    tally(FAM_BUFFER);
    ST32(b, device);
    if (NVN_ONCE()) LOG("[nvn] nvnBufferBuilderSetDevice(%08x, device %08x)\n", (unsigned)b, (unsigned)device);
    RET(0u);
}

HLE_FUNC("nvnBufferBuilderSetStorage", nvn_buffer_builder_set_storage) {
    uint32_t b = ARG(0), pool = ARG(1), offset = ARG(2), size = ARG(3);
    tally(FAM_BUFFER);
    ST32(b + 8u, pool);
    ST32(b + 0x10u, offset);
    ST32(b + 0x18u, size);
    if (NVN_ONCE())
        LOG("[nvn] nvnBufferBuilderSetStorage(%08x, pool %08x, offset %u, size %u)\n", (unsigned)b, (unsigned)pool,
            (unsigned)offset, (unsigned)size);
    RET(0u);
}

// void nvnBufferBuilderSetSize(NVNbufferBuilder *, size_t): not in the reference (kept for the proc-address
// path); it writes the one size word the reference's builder keeps at 0x18, the same word SetStorage writes.
HLE_FUNC("nvnBufferBuilderSetSize", nvn_buffer_builder_set_size) {
    uint32_t b = ARG(0), size = ARG(1);
    tally(FAM_BUFFER);
    ST32(b + 0x18u, size);
    if (NVN_ONCE()) LOG("[nvn] nvnBufferBuilderSetSize(%08x, %u)\n", (unsigned)b, (unsigned)size);
    RET(0u);
}

// void nvnBufferBuilderSetFlags(NVNbufferBuilder *, int): not in the reference, and the reference's buffer
// builder has no flags word at all -- device@0, pool@8, offset@0x10, size@0x18 fill its 0x20 bytes, and writing
// one more word would corrupt a guest struct this file cannot size.  The value is therefore recorded in the log
// only and counted in g_log_only, which nvn_report prints.
HLE_FUNC("nvnBufferBuilderSetFlags", nvn_buffer_builder_set_flags) {
    uint32_t b = ARG(0), flags = ARG(1);
    tally(FAM_BUFFER);
    note_log_only();
    if (NVN_ONCE())
        LOG("[nvn] nvnBufferBuilderSetFlags(%08x, %#x): the reference's buffer builder has no flags field, so this "
            "is recorded in the log only and has no effect\n", (unsigned)b, (unsigned)flags);
    RET(0u);
}

// void nvnBufferBuilderCreate(NVNbufferBuilder *): not in the reference (kept for the proc-address path).
HLE_FUNC("nvnBufferBuilderCreate", nvn_buffer_builder_create) {
    tally(FAM_BUFFER);
    if (NVN_ONCE()) LOG("[nvn] nvnBufferBuilderCreate(%08x): the builder's fields are already in guest memory\n",
                        (unsigned)ARG(0));
    RET(0u);
}

// NVNboolean nvnBufferInitialize(NVNbuffer *, const NVNbufferBuilder *): the address is the pool's storage plus
// the builder's offset, computed once here so a later bind cannot disagree with it.
HLE_FUNC("nvnBufferInitialize", nvn_buffer_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1);
    uint32_t pool_guest = 0u, pool_handle = 0u, offset = 0u, size = 0u;
    uint64_t address = 0u, pool_id = 0u;
    NvnBuffer *buf;
    NvnPool *p;
    bool valid = false;
    bool first = NVN_ONCE();

    tally(FAM_BUFFER);
    if (guest == 0u || builder == 0u) {
        if (first) LOG("[nvn] nvnBufferInitialize(%08x, %08x): null object or builder; answering false\n",
                       (unsigned)guest, (unsigned)builder);
        RET(0u);
        return;
    }
    pool_guest = LD32(builder + 8u);
    offset = LD32(builder + 0x10u);
    size = LD32(builder + 0x18u);
    if (!guest_u32(pool_guest, &pool_handle)) {
        if (first)
            LOG("[nvn] nvnBufferInitialize(%08x): builder names memory-pool object %08x whose +0 word is not "
                "a readable guest 4-byte span; answering false\n", (unsigned)guest, (unsigned)pool_guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    buf = buffer_new_locked(guest);
    if (buf == NULL) {
        nvn_table_leave();
        if (first) LOG("[nvn] nvnBufferInitialize(%08x): all %u buffer records are in use; answering false\n",
                       (unsigned)guest, (unsigned)NVN_MAX_BUFFERS);
        RET(0u);
        return;
    }
    p = pool_of(pool_handle);
    if (p != NULL && p->guest == pool_guest && p->storage != 0u && p->size != 0u) {
        uint64_t start = (uint64_t)p->storage + (uint64_t)offset;
        uint64_t end = start + (uint64_t)size;
        if (offset <= p->size && size <= p->size - offset &&
            end <= (uint64_t)p->storage + (uint64_t)p->size && end <= MHGU_AOT_GUEST_LIMIT) {
            address = start;
            pool_id = p->id;
            valid = true;
        }
    }
    if (!valid) {
        buffer_drop_locked(buf);
        nvn_table_leave();
        if (first)
            LOG("[nvn] nvnBufferInitialize(%08x): memory-pool object %08x is not live/matching or the "
                "offset/size is outside its storage; answering false, no buffer published\n", (unsigned)guest,
                (unsigned)pool_guest);
        RET(0u);
        return;
    }
    for (uint16_t n = buffer_links[buf - g_buffers]; n; n = buffer_links[n - 1u]) {
        NvnBuffer *old = &g_buffers[n - 1u];
        if (old->guest == guest) {
            buffer_drop_locked(old);
            break;
        }
    }
    buf->pool = pool_handle;
    buf->pool_guest = pool_guest;
    buf->pool_id = pool_id;
    buf->offset = offset;
    buf->size = size;
    buf->address = address;
    nvn_table_leave();
    publish(guest, buf->handle);
    if (first)
        LOG("[nvn] nvnBufferInitialize(%08x): buffer %u (debug id %llu) address %08x size %u from pool "
            "handle %08x (guest %08x, lifetime id %llu) offset %u\n", (unsigned)guest, (unsigned)buf->handle,
            (unsigned long long)buf->id, (unsigned)address, (unsigned)size, (unsigned)pool_handle,
            (unsigned)pool_guest, (unsigned long long)pool_id, (unsigned)offset);
    RET(1u);  // NVNboolean true
}

// void *nvnBufferMap(const NVNbuffer *): the CPU address of the buffer's storage.  The reference answers the
// buffer object's address word (objects.c:213), and on this port that word is the guest VA recorded at
// Initialize -- not a host pointer and not a SceUID, so the result is a 32-bit R0.  The handle is read through
// guest_u32, then the buffer's guest identity and its parent pool's handle/guest/lifetime id are matched under
// g_lock: a recycled buffer slot, a copied buffer object or a dead/re-initialized parent pool answers NULL
// rather than a storage range this call did not own.  The reference applies no CPU-access flag test to Map
// (nvnMemoryPoolMap and nvnBufferMap only return the storage address) and no NVN CPU-access enum value is
// proven in this tree, so no flag bit is guessed here; the range must merely be a mapped guest RW span.  No
// buffer/pool/cmd state is modified.  The pointer is valid under the original NVN resource lifetime rules: a
// concurrent Finalize after return is the caller's synchronization contract, not retained here.
HLE_FUNC("nvnBufferMap", nvn_buffer_map) {
    uint32_t guest = ARG(0), handle = 0u, size = 0u;
    uint64_t address = 0u, end;
    bool ok = false;

    tally(FAM_BUFFER);
    if (!guest_u32(guest, &handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnBufferMap(%08x): the object's handle word is not a readable guest 4-byte span; "
                "answering NULL\n", (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnBuffer *buf = buf_of(handle);
        NvnPool *p = NULL;
        uint64_t pool_end = 0u;
        if (buf != NULL && buf->used && buf->guest == guest && buf->pool != 0u) p = pool_of(buf->pool);
        if (p != NULL && p->used && p->guest == buf->pool_guest && p->id == buf->pool_id &&
            p->storage != 0u && p->size != 0u && p->storage <= MHGU_AOT_GUEST_LIMIT) {
            pool_end = (uint64_t)p->storage + (uint64_t)p->size;
            if (pool_end <= MHGU_AOT_GUEST_LIMIT && buf->offset <= p->size &&
                buf->size <= p->size - buf->offset) {
                uint64_t start = (uint64_t)p->storage + (uint64_t)buf->offset;
                uint64_t stop = start + (uint64_t)buf->size;
                if (start == buf->address && stop >= start && stop <= pool_end) {
                    address = start;
                    size = buf->size;
                    ok = true;
                }
            }
        }
    }
    nvn_table_leave();
    if (!ok) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnBufferMap(%08x): handle %08x is not a live buffer of this guest object, or its parent "
                "pool lifetime/storage no longer matches; answering NULL\n", (unsigned)guest, (unsigned)handle);
        RET(0u);
        return;
    }
    end = address + (uint64_t)size;
    if (address == 0u || address > (uint64_t)UINT32_MAX || end < address || end > MHGU_AOT_GUEST_LIMIT) {
        if (NVN_ONCE())
            LOG("[nvn] nvnBufferMap(%08x): storage %08llx size %u is not representable as a 32-bit guest span; "
                "answering NULL\n", (unsigned)guest, (unsigned long long)address, (unsigned)size);
        RET(0u);
        return;
    }
    if (size != 0u && !check_span((uint32_t)address, size, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W, true)) {
        if (NVN_ONCE())
            LOG("[nvn] nvnBufferMap(%08x): storage %08x size %u is not a mapped guest RW span; answering NULL\n",
                (unsigned)guest, (unsigned)address, (unsigned)size);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnBufferMap(%08x): buffer handle %08x -> guest address %08x size %u\n", (unsigned)guest,
            (unsigned)handle, (unsigned)address, (unsigned)size);
    RET((uint32_t)address);
}

// NVNbufferAddress nvnBufferGetAddress(const NVNbuffer *): the 64-bit GPU address recorded at Initialize.
HLE_FUNC("nvnBufferGetAddress", nvn_buffer_get_address) {
    uint32_t guest = ARG(0);
    NvnBuffer *buf = guest ? buf_of(LD32(guest)) : NULL;

    tally(FAM_BUFFER);
    if (buf == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnBufferGetAddress(%08x): no live buffer handle there; answering 0\n", (unsigned)guest);
        RET64(0u);
        return;
    }
    RET64(buf->address);
}

HLE_FUNC("nvnBufferGetSize", nvn_buffer_get_size) {
    uint32_t guest = ARG(0);
    NvnBuffer *buf = guest ? buf_of(LD32(guest)) : NULL;

    tally(FAM_BUFFER);
    if (buf == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnBufferGetSize(%08x): no live buffer handle there; answering 0\n", (unsigned)guest);
        RET(0u);
        return;
    }
    RET(buf->size);
}

// The buffer getters the game resolves by name (objects.c:215-220): the pool and offset words the guest
// object itself holds at +8/+0x10 (RET64 as the reference does), the debug id from the record, and the
// flush/invalidate pair -- flush is the null backend's accepted no-op (a CPU write already reached native
// memory through the bridge), invalidate is the reference's own no-op.
HLE_FUNC("nvnBufferGetMemoryPool", nvn_buffer_get_memory_pool) {
    uint32_t guest = ARG(0);
    uint64_t v = 0u;
    tally(FAM_BUFFER);
    if (guest != 0u && guest_span(guest + 8u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(guest + 8u), hi = LD32(guest + 12u);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnBufferGetMemoryOffset", nvn_buffer_get_memory_offset) {
    uint32_t guest = ARG(0);
    uint64_t v = 0u;
    tally(FAM_BUFFER);
    if (guest != 0u && guest_span(guest + 0x10u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(guest + 0x10u), hi = LD32(guest + 0x14u);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnBufferGetDebugID", nvn_buffer_get_debug_id) {
    uint32_t guest = ARG(0);
    NvnBuffer *buf = guest ? buf_of(LD32(guest)) : NULL;
    uint64_t v = 0u;
    tally(FAM_BUFFER);
    nvn_table_enter();
    if (buf != NULL && buf->used && buf->guest == guest) v = buf->id;
    nvn_table_leave();
    RET64(v);
}

HLE_FUNC("nvnBufferFlushMappedRange", nvn_buffer_flush_mapped_range) {
    uint32_t guest = ARG(0), offset = ARG(1), size = ARG(2);
    NvnBuffer *buf = guest ? buf_of(LD32(guest)) : NULL;
    tally(FAM_BUFFER);
    if (buf == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnBufferFlushMappedRange(%08x): no live buffer handle there\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnBufferFlushMappedRange(%08x, %u, %u): a CPU write here already reached native memory "
            "through the bridge; no cache maintenance exists to do\n", (unsigned)guest, (unsigned)offset,
            (unsigned)size);
    RET(0u);
}

HLE_FUNC("nvnBufferInvalidateMappedRange", nvn_buffer_invalidate_mapped_range) {
    tally(FAM_BUFFER);
    RET(0u);
}

HLE_FUNC("nvnBufferSetDebugLabel", nvn_buffer_set_debug_label) {
    tally(FAM_BUFFER);
    if (NVN_ONCE())
        LOG("[nvn] nvnBufferSetDebugLabel(%08x): no-op, as in the reference\n", (unsigned)ARG(0));
    RET(0u);
}

// The buffer-builder getters (objects.c:198-201): the guest builder's own words at +8/+0x10/+0x18.
HLE_FUNC("nvnBufferBuilderGetMemoryPool", nvn_buffer_builder_get_memory_pool) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_BUFFER);
    if (b != 0u && guest_span(b + 8u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 8u), hi = LD32(b + 12u);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnBufferBuilderGetMemoryOffset", nvn_buffer_builder_get_memory_offset) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_BUFFER);
    if (b != 0u && guest_span(b + 0x10u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 0x10u), hi = LD32(b + 0x14u);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnBufferBuilderGetSize", nvn_buffer_builder_get_size) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_BUFFER);
    if (b != 0u && guest_span(b + 0x18u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 0x18u), hi = LD32(b + 0x1Cu);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnBufferFinalize", nvn_buffer_finalize) {
    uint32_t guest = ARG(0);
    uint32_t handle = guest ? LD32(guest) : 0u;
    tally(FAM_BUFFER);
    nvn_table_enter();
    NvnBuffer *buf = buf_of(handle);
    if (!buf || buf->guest != guest) {
        nvn_table_leave();
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnBufferFinalize(%08x): no live buffer handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    uint64_t released_id = buf->id;
    buffer_drop_locked(buf);
    nvn_table_leave();
    ST32(guest, 0u);
    if (NVN_ONCE())
        LOG("[nvn] nvnBufferFinalize(%08x): buffer %u (debug id %llu) released\n", (unsigned)guest,
            (unsigned)handle, (unsigned long long)released_id);
    RET(0u);
}

// ---- textures -------------------------------------------------------------------------------------------
// Texture builder layout, from the reference: device@0 flags@8 target@0xC width@0x10 height@0x14 depth@0x18
// levels@0x1C format@0x20 samples@0x24 swizzle@0x28 depth-stencil mode@0x2C stride@0x30 pool@0x38 offset@0x40
// (0x58 bytes after the device word).
HLE_FUNC("nvnTextureBuilderSetDefaults", nvn_texture_builder_set_defaults) {
    uint32_t b = ARG(0);
    tally(FAM_TEXTURE);
    guest_zero(b + 8u, 0x58u);
    ST32(b + 0x0Cu, 1u);  // 2D
    ST32(b + 0x10u, 1u);
    ST32(b + 0x14u, 1u);
    ST32(b + 0x18u, 1u);
    ST32(b + 0x1Cu, 1u);  // one level
    ST8(b + 0x28u, 2u);   // the reference's default swizzle: R, G, B, A
    ST8(b + 0x29u, 3u);
    ST8(b + 0x2Au, 4u);
    ST8(b + 0x2Bu, 5u);
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureBuilderSetDefaults(%08x): 2D 1x1x1, 1 level, swizzle 2,3,4,5\n", (unsigned)b);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetDevice", nvn_texture_builder_set_device) {
    uint32_t b = ARG(0), device = ARG(1);
    tally(FAM_TEXTURE);
    ST32(b, device);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetDevice(%08x, device %08x)\n", (unsigned)b, (unsigned)device);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetTarget", nvn_texture_builder_set_target) {
    uint32_t b = ARG(0), target = ARG(1);
    tally(FAM_TEXTURE);
    ST32(b + 0x0Cu, target);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetTarget(%08x, %u)\n", (unsigned)b, (unsigned)target);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetSize1D", nvn_texture_builder_set_size1d) {
    uint32_t b = ARG(0), width = ARG(1);
    tally(FAM_TEXTURE);
    ST32(b + 0x10u, width);
    ST32(b + 0x14u, 1u);
    ST32(b + 0x18u, 1u);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetSize1D(%08x, %u)\n", (unsigned)b, (unsigned)width);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetSize2D", nvn_texture_builder_set_size2d) {
    uint32_t b = ARG(0), width = ARG(1), height = ARG(2);
    tally(FAM_TEXTURE);
    ST32(b + 0x10u, width);
    ST32(b + 0x14u, height);
    ST32(b + 0x18u, 1u);
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureBuilderSetSize2D(%08x, %u, %u)\n", (unsigned)b, (unsigned)width, (unsigned)height);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetSize3D", nvn_texture_builder_set_size3d) {
    uint32_t b = ARG(0), width = ARG(1), height = ARG(2), depth = ARG(3);
    tally(FAM_TEXTURE);
    ST32(b + 0x10u, width);
    ST32(b + 0x14u, height);
    ST32(b + 0x18u, depth);
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureBuilderSetSize3D(%08x, %u, %u, %u)\n", (unsigned)b, (unsigned)width, (unsigned)height,
            (unsigned)depth);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetFormat", nvn_texture_builder_set_format) {
    uint32_t b = ARG(0), format = ARG(1);
    tally(FAM_TEXTURE);
    ST32(b + 0x20u, format);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetFormat(%08x, %#x)\n", (unsigned)b, (unsigned)format);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetLevels", nvn_texture_builder_set_levels) {
    uint32_t b = ARG(0), levels = ARG(1);
    tally(FAM_TEXTURE);
    ST32(b + 0x1Cu, levels);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetLevels(%08x, %u)\n", (unsigned)b, (unsigned)levels);
    RET(0u);
}

// The reference's nvnTextureBuilderSetSamples writes the value verbatim at builder+0x24.  Keeping it as a real
// HLE entry (instead of the shared stub) makes a >1 MSAA request visible to WriteTexels, which refuses it.
HLE_FUNC("nvnTextureBuilderSetSamples", nvn_texture_builder_set_samples) {
    uint32_t b = ARG(0), samples = ARG(1);
    tally(FAM_TEXTURE);
    ST32(b + 0x24u, samples);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetSamples(%08x, %u)\n", (unsigned)b, (unsigned)samples);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetSwizzle", nvn_texture_builder_set_swizzle) {
    uint32_t b = ARG(0), r = ARG(1), g = ARG(2), bl = ARG(3), a = STK(0);
    uint64_t swz_end;
    tally(FAM_TEXTURE);
    swz_end = (uint64_t)b + 0x2Cu;
    if (swz_end > MHGU_AOT_GUEST_LIMIT || swz_end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x28u, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST8(b + 0x28u, r);
    ST8(b + 0x29u, g);
    ST8(b + 0x2Au, bl);
    ST8(b + 0x2Bu, a);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetDepthStencilMode", nvn_texture_builder_set_depth_stencil_mode) {
    uint32_t b = ARG(0), mode = ARG(1);
    uint64_t ds_end;
    tally(FAM_TEXTURE);
    ds_end = (uint64_t)b + 0x30u;
    if (ds_end > MHGU_AOT_GUEST_LIMIT || ds_end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x2Cu, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b + 0x2Cu, mode);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderGetSwizzle", nvn_texture_builder_get_swizzle) {
    uint32_t b = ARG(0), o0 = ARG(1), o1 = ARG(2), o2 = ARG(3), o3 = STK(0);
    uint32_t v0, v1, v2, v3;
    uint64_t swz_end;
    tally(FAM_TEXTURE);
    swz_end = (uint64_t)b + 0x2Cu;
    if (swz_end > MHGU_AOT_GUEST_LIMIT || swz_end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x28u, 4u, MHGU_AOT_PERM_R) ||
        !guest_span(o0, 4u, MHGU_AOT_PERM_W) || !guest_span(o1, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(o2, 4u, MHGU_AOT_PERM_W) || !guest_span(o3, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    v0 = LD8(b + 0x28u);
    v1 = LD8(b + 0x29u);
    v2 = LD8(b + 0x2Au);
    v3 = LD8(b + 0x2Bu);
    ST32(o0, v0);
    ST32(o1, v1);
    ST32(o2, v2);
    ST32(o3, v3);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderGetDepthStencilMode", nvn_texture_builder_get_depth_stencil_mode) {
    uint32_t b = ARG(0);
    uint64_t ds_end;
    tally(FAM_TEXTURE);
    ds_end = (uint64_t)b + 0x30u;
    if (ds_end > MHGU_AOT_GUEST_LIMIT || ds_end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x2Cu, 4u, MHGU_AOT_PERM_R)) {
        RET(0u);
        return;
    }
    RET(LD32(b + 0x2Cu));
}

HLE_FUNC("nvnTextureBuilderSetStorage", nvn_texture_builder_set_storage) {
    uint32_t b = ARG(0), pool = ARG(1), offset = ARG(2);
    tally(FAM_TEXTURE);
    ST32(b + 0x38u, pool);
    ST32(b + 0x40u, offset);
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureBuilderSetStorage(%08x, pool %08x, offset %u)\n", (unsigned)b, (unsigned)pool,
            (unsigned)offset);
    RET(0u);
}

// nvnTextureBuilderSetStride: the reference writes the low word of the 64-bit stride field at +0x30
// (TextureBuilderSetStride is a 32-bit-style API in this build; +0x34 keeps the zero the reference's
// TB(uint64_t) store leaves).  Without it, a linear (flags bit 4 / target 10) builder kept stride 0
// and GetStorageSize multiplied by zero, which told the game its texture needed no storage.
HLE_FUNC("nvnTextureBuilderSetStride", nvn_texture_builder_set_stride) {
    uint32_t b = ARG(0), stride = ARG(1);
    uint64_t end = (uint64_t)b + 0x38u;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x30u, 8u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b + 0x30u, stride);
    ST32(b + 0x34u, 0u);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetStride(%08x, %u)\n", (unsigned)b, (unsigned)stride);
    RET(0u);
}

// nvnTextureBuilderSetPackagedTextureData/Layout and SetGLTextureName (objects.c:255-257): the packaged
// data word at +0x48, the packaged layout as a 64-bit guest read when the pointer is non-null (0
// otherwise), and the GL name at +0x58.  This port consumes neither resource path, but the builder's guest
// state is still kept whole, so a later Get* answers exactly what the game stored.
HLE_FUNC("nvnTextureBuilderSetPackagedTextureData", nvn_texture_builder_set_packaged_texture_data) {
    uint32_t b = ARG(0), data = ARG(1);
    uint64_t end = (uint64_t)b + 0x50u;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x48u, 8u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b + 0x48u, data);
    ST32(b + 0x4Cu, 0u);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetPackagedTextureLayout", nvn_texture_builder_set_packaged_texture_layout) {
    uint32_t b = ARG(0), layout = ARG(1);
    uint64_t end = (uint64_t)b + 0x58u;
    uint32_t lo = 0u, hi = 0u;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x50u, 8u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    if (layout != 0u && guest_span(layout, 8u, MHGU_AOT_PERM_R)) {
        lo = LD32(layout);
        hi = LD32(layout + 4u);
    }
    ST32(b + 0x50u, lo);
    ST32(b + 0x54u, hi);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetGLTextureName", nvn_texture_builder_set_gl_texture_name) {
    uint32_t b = ARG(0), name = ARG(1);
    uint64_t end = (uint64_t)b + 0x5Cu;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x58u, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b + 0x58u, name);
    RET(0u);
}

// The texture-builder getters the game resolves by name (objects.c:259-289): each answers the guest
// builder's own word (or the reference's fixed zeros for SparseTileLayout and ZCullStorageSize).  The
// getters whose reference body is a stub answer are already served by the shared stub; these are the
// ones with a real read in the reference.
HLE_FUNC("nvnTextureBuilderGetFlags", nvn_texture_builder_get_flags) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 8u, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 8u);
    RET(v);
}

HLE_FUNC("nvnTextureBuilderGetTarget", nvn_texture_builder_get_target) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0xCu, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 0xCu);
    RET(v);
}

HLE_FUNC("nvnTextureBuilderGetWidth", nvn_texture_builder_get_width) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x10u, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 0x10u);
    RET(v);
}

HLE_FUNC("nvnTextureBuilderGetHeight", nvn_texture_builder_get_height) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x14u, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 0x14u);
    RET(v);
}

HLE_FUNC("nvnTextureBuilderGetDepth", nvn_texture_builder_get_depth) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x18u, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 0x18u);
    RET(v);
}

HLE_FUNC("nvnTextureBuilderGetLevels", nvn_texture_builder_get_levels) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x1Cu, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 0x1Cu);
    RET(v);
}

HLE_FUNC("nvnTextureBuilderGetFormat", nvn_texture_builder_get_format) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x20u, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 0x20u);
    RET(v);
}

HLE_FUNC("nvnTextureBuilderGetSamples", nvn_texture_builder_get_samples) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x24u, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 0x24u);
    RET(v);
}

// uint64_t nvnTextureBuilderGetStride(const NVNtextureBuilder *): the reference RETs the 64-bit word at
// +0x30.
HLE_FUNC("nvnTextureBuilderGetStride", nvn_texture_builder_get_stride) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x30u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 0x30u), hi = LD32(b + 0x34u);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnTextureBuilderGetPackagedTextureData", nvn_texture_builder_get_packaged_texture_data) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x48u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 0x48u), hi = LD32(b + 0x4Cu);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnTextureBuilderGetGLTextureName", nvn_texture_builder_get_gl_texture_name) {
    uint32_t b = ARG(0), v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x58u, 4u, MHGU_AOT_PERM_R)) v = LD32(b + 0x58u);
    RET(v);
}

// The reference's fixed zeros (objects.c:285-286): StorageClass, SparseTileLayout, ZCullStorageSize.
// GetMemoryPool/GetMemoryOffset answer the guest builder's own words at +0x38/+0x40 (objects.c:289-290).
HLE_FUNC("nvnTextureBuilderGetStorageClass", nvn_texture_builder_get_storage_class) {
    tally(FAM_TEXTURE);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderGetSparseTileLayout", nvn_texture_builder_get_sparse_tile_layout) {
    tally(FAM_TEXTURE);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderGetZCullStorageSize", nvn_texture_builder_get_zcull_storage_size) {
    tally(FAM_TEXTURE);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderGetMemoryPool", nvn_texture_builder_get_memory_pool) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x38u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 0x38u), hi = LD32(b + 0x3Cu);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

HLE_FUNC("nvnTextureBuilderGetMemoryOffset", nvn_texture_builder_get_memory_offset) {
    uint32_t b = ARG(0);
    uint64_t v = 0u;
    tally(FAM_TEXTURE);
    if (b != 0u && guest_span(b + 0x40u, 8u, MHGU_AOT_PERM_R)) {
        uint32_t lo = LD32(b + 0x40u), hi = LD32(b + 0x44u);
        v = (uint64_t)hi << 32 | (uint64_t)lo;
    }
    RET64(v);
}

// nvnTextureBuilderSetWidth/SetHeight/SetDepth/SetFlags: the reference writes each value verbatim
// (objects.c TB(uint32_t, off)); Width/Height/Depth additionally need span checks because the log
// needs to be able to state which field was asked for after a bad builder address.  They were the
// shared stub in v207, answering 0: the builder then held width 0 and GetStorageSize multiplied by
// zero.
HLE_FUNC("nvnTextureBuilderSetWidth", nvn_texture_builder_set_width) {
    uint32_t b = ARG(0), width = ARG(1);
    uint64_t end = (uint64_t)b + 0x14u;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x10u, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b + 0x10u, width);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetWidth(%08x, %u)\n", (unsigned)b, (unsigned)width);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetHeight", nvn_texture_builder_set_height) {
    uint32_t b = ARG(0), height = ARG(1);
    uint64_t end = (uint64_t)b + 0x18u;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x14u, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b + 0x14u, height);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetHeight(%08x, %u)\n", (unsigned)b, (unsigned)height);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetDepth", nvn_texture_builder_set_depth) {
    uint32_t b = ARG(0), depth = ARG(1);
    uint64_t end = (uint64_t)b + 0x1Cu;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 0x18u, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b + 0x18u, depth);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetDepth(%08x, %u)\n", (unsigned)b, (unsigned)depth);
    RET(0u);
}

HLE_FUNC("nvnTextureBuilderSetFlags", nvn_texture_builder_set_flags) {
    uint32_t b = ARG(0), flags = ARG(1);
    uint64_t end = (uint64_t)b + 0xCu;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 8u, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(b + 8u, flags);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderSetFlags(%08x, %#x)\n", (unsigned)b, (unsigned)flags);
    RET(0u);
}

// nvnTextureBuilderGetStorageSize: the reference's formula for the linear case is stride * height
// (builder_storage_size: is_linear -> G(+0x30) * G(+0x14)); a buffer texture (target 10) is
// width * the format's bytes-per-block.  The block-linear case (a Tegra GOB layout) is NOT computed
// here: this port's textures are the kinds whose storage the game itself computes the same way, and
// inventing a block-linear total the port never lays out would be a made-up number.  A block-linear
// request is refused with 0 and a log line, so it is visible rather than silently plausible.
HLE_FUNC("nvnTextureBuilderGetStorageSize", nvn_texture_builder_get_storage_size) {
    uint32_t b = ARG(0);
    uint32_t flags, target, width, height, format, stride;
    uint64_t end = (uint64_t)b + 0x44u;
    const NvnFmt *f;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b, 0x44u, MHGU_AOT_PERM_R)) {
        RET(0u);
        return;
    }
    flags = LD32(b + 8u);
    target = LD32(b + 0xCu);
    width = LD32(b + 0x10u);
    height = LD32(b + 0x14u);
    format = LD32(b + 0x20u);
    stride = LD32(b + 0x30u);
    if (target == 10u) {
        f = fmt_of(format);
        if (f != NULL && width != 0u) {
            RET((uint64_t)width * (uint64_t)f->bytes);
        } else {
            if (NVN_ONCE())
                LOG("[nvn] nvnTextureBuilderGetStorageSize(%08x): buffer texture fmt %#x is unknown; 0\n",
                    (unsigned)b, (unsigned)format);
            RET(0u);
        }
        return;
    }
    if ((flags & 0x10u) != 0u) {
        RET((uint64_t)stride * (uint64_t)height);
        return;
    }
    {
        NvnTexGeom g;
        if (nvn_builder_geom(b, &g)) {
            uint64_t v = nvn_block_linear_bytes(&g);
            if (NVN_ONCE())
                LOG("[nvn] nvnTextureBuilderGetStorageSize(%08x): target %u flags %#x block-linear, "
                    "%ux%ux%u layers %u levels %u block-height log2 %u -> %llu bytes (the reference's "
                    "Tegra arithmetic)\n", (unsigned)b, (unsigned)target, (unsigned)flags,
                    (unsigned)g.width, (unsigned)g.height, (unsigned)g.depth, (unsigned)g.layers,
                    (unsigned)g.levels, (unsigned)g.bh_log2, (unsigned long long)v);
            RET(v);
            return;
        }
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureBuilderGetStorageSize(%08x): target %u flags %#x has an unknown format or a "
            "zero extent; 0\n", (unsigned)b, (unsigned)target, (unsigned)flags);
    RET(0u);
}

// nvnTextureBuilderGetStorageAlignment: the reference answers 32 for linear storage and 512 for the
// block-linear kind (objects.c is_linear).  The same boundary as GetStorageSize: linear answers the
// real value; block-linear is stated in the log and answers 0.
HLE_FUNC("nvnTextureBuilderGetStorageAlignment", nvn_texture_builder_get_storage_alignment) {
    uint32_t b = ARG(0);
    uint32_t flags, target;
    uint64_t end = (uint64_t)b + 0x10u;
    tally(FAM_TEXTURE);
    if (end > MHGU_AOT_GUEST_LIMIT || end > (uint64_t)UINT32_MAX + 1u ||
        b == 0u || !guest_span(b + 8u, 8u, MHGU_AOT_PERM_R)) {
        RET(0u);
        return;
    }
    flags = LD32(b + 8u);
    target = LD32(b + 0xCu);
    if ((flags & 0x10u) != 0u || target == 10u) {
        RET(32u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureBuilderGetStorageAlignment(%08x): block-linear storage -> 512, as the "
            "reference answers\n", (unsigned)b);
    RET(512u);
}

// void nvnTextureBuilderCreate(NVNtextureBuilder *): not in the reference (kept for the proc-address path).
HLE_FUNC("nvnTextureBuilderCreate", nvn_texture_builder_create) {
    tally(FAM_TEXTURE);
    if (NVN_ONCE()) LOG("[nvn] nvnTextureBuilderCreate(%08x): the builder's fields are already in guest memory\n",
                        (unsigned)ARG(0));
    RET(0u);
}

// NVNboolean nvnTextureInitialize(NVNtexture *, const NVNtextureBuilder *): records target, size, levels and
// format, then reports the format against the NVNformat table's block shape and the level-0 byte count it
// implies.  That is the line that makes a wrong format visible: a format the table does not know, or one whose
// block shape cannot produce the storage the game allocated, is stated instead of being papered over.
HLE_FUNC("nvnTextureInitialize", nvn_texture_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1);
    uint32_t flags, target, width, height, depth, levels, format, samples;
    uint32_t pool_guest = 0u, pool_handle = 0u, offset = 0u;
    uint32_t stride = 0u;
    uint64_t address = 0u, pool_id = 0u;
    uint8_t swizzle[4];
    uint32_t depth_stencil_mode;
    NvnTexture *t;
    NvnPool *p;
    bool valid = false;
    bool first = NVN_ONCE();

    tally(FAM_TEXTURE);
    if (guest == 0u || builder == 0u) {
        if (first) LOG("[nvn] nvnTextureInitialize(%08x, %08x): null object or builder; answering false\n",
                       (unsigned)guest, (unsigned)builder);
        RET(0u);
        return;
    }
    if (!guest_span(builder, 0x44u, MHGU_AOT_PERM_R)) {
        if (first)
            LOG("[nvn] nvnTextureInitialize(%08x): builder is not a readable 0x44-byte span; answering false\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    flags = LD32(builder + 8u);
    target = LD32(builder + 0x0Cu);
    width = LD32(builder + 0x10u);
    height = LD32(builder + 0x14u);
    depth = LD32(builder + 0x18u);
    levels = LD32(builder + 0x1Cu) ? LD32(builder + 0x1Cu) : 1u;
    format = LD32(builder + 0x20u);
    samples = LD32(builder + 0x24u);
    pool_guest = LD32(builder + 0x38u);
    offset = LD32(builder + 0x40u);
    if (!guest_span(builder + 0x28u, 8u, MHGU_AOT_PERM_R)) {
        if (first)
            LOG("[nvn] nvnTextureInitialize(%08x): builder swizzle/depth-stencil bytes are not a readable "
                "8-byte span; answering false\n", (unsigned)guest);
        RET(0u);
        return;
    }
    swizzle[0] = (uint8_t)LD8(builder + 0x28u);
    swizzle[1] = (uint8_t)LD8(builder + 0x29u);
    swizzle[2] = (uint8_t)LD8(builder + 0x2Au);
    swizzle[3] = (uint8_t)LD8(builder + 0x2Bu);
    depth_stencil_mode = LD32(builder + 0x2Cu);
    if (guest_span(builder + 0x30u, 8u, MHGU_AOT_PERM_R)) stride = LD32(builder + 0x30u);
    if (!guest_u32(pool_guest, &pool_handle)) {
        if (first)
            LOG("[nvn] nvnTextureInitialize(%08x): builder names memory-pool object %08x whose +0 word is "
                "not a readable guest 4-byte span; answering false\n", (unsigned)guest, (unsigned)pool_guest);
        RET(0u);
        return;
    }
    t = tex_new(guest);
    if (t == NULL) {
        if (first) LOG("[nvn] nvnTextureInitialize(%08x): all %u texture records are in use; answering false\n",
                       (unsigned)guest, (unsigned)NVN_MAX_TEXTURES);
        RET(0u);
        return;
    }
    nvn_table_enter();
    p = pool_of(pool_handle);
    if (p != NULL && p->guest == pool_guest && p->storage != 0u && p->size != 0u) {
        uint64_t start = (uint64_t)p->storage + (uint64_t)offset;
        uint64_t end = (uint64_t)p->storage + (uint64_t)p->size;
        if (offset < p->size && start < end && end <= MHGU_AOT_GUEST_LIMIT) {
            address = start;
            pool_id = p->id;
            valid = true;
        }
    }
    if (!valid) {
        t->used = false;
        nvn_table_leave();
        if (first)
            LOG("[nvn] nvnTextureInitialize(%08x): memory-pool object %08x is not live/matching or the "
                "texture offset is outside its storage; answering false, no texture published\n", (unsigned)guest,
                (unsigned)pool_guest);
        RET(0u);
        return;
    }
    for (uint32_t i = 0; i < NVN_MAX_TEXTURES; i++) {
        NvnTexture *old = &g_textures[i];
        if (!old->used || old->guest != guest || old == t) continue;
        memset(old, 0, sizeof *old);
    }
    t->flags = flags;
    t->target = target;
    t->width = width;
    t->height = height;
    t->depth = depth;
    t->levels = levels;
    t->format = format;
    t->samples = samples;
    t->pool = pool_handle;
    t->pool_guest = pool_guest;
    t->pool_id = pool_id;
    t->offset = offset;
    t->address = address;
    t->stride = stride;
    memcpy(t->swizzle, swizzle, sizeof t->swizzle);
    t->depth_stencil_mode = depth_stencil_mode;
    nvn_table_leave();
    publish(guest, t->handle);
    if (first) {
        const NvnFmt *f = fmt_of(format);
        uint32_t d = depth ? depth : 1u;
        if (f != NULL) {
            uint64_t bx = (width + f->bw - 1u) / f->bw, by = (height + f->bh - 1u) / f->bh;
            LOG("[nvn] nvnTextureInitialize(%08x): texture %u (debug id %llu) fmt %#x = %ux%u block of %u bytes, "
                "%ux%ux%u target %u levels %u flags %#x samples %u -> level 0 %llu bytes for %llu levels; address "
                "%08x from pool handle %08x (guest %08x, lifetime id %llu) offset %u\n", (unsigned)guest,
                (unsigned)t->handle, (unsigned long long)t->id, (unsigned)format, (unsigned)f->bw,
                (unsigned)f->bh, (unsigned)f->bytes, (unsigned)width, (unsigned)height, (unsigned)d,
                (unsigned)target, (unsigned)levels, (unsigned)flags, (unsigned)samples,
                (unsigned long long)(bx * by * f->bytes * d),
                (unsigned long long)(bx * by * f->bytes * d * (levels ? levels : 1u)), (unsigned)address,
                (unsigned)pool_handle, (unsigned)pool_guest, (unsigned long long)pool_id, (unsigned)offset);
        } else {
            LOG("[nvn] nvnTextureInitialize(%08x): texture %u (debug id %llu) fmt %#x is NOT in the NVN format "
                "table, so its block size is unknown and no storage size is computed; %ux%ux%u target %u levels %u "
                "address %08x from pool handle %08x (guest %08x, lifetime id %llu) offset %u\n", (unsigned)guest,
                (unsigned)t->handle, (unsigned long long)t->id, (unsigned)format, (unsigned)width,
                (unsigned)height, (unsigned)d, (unsigned)target, (unsigned)levels, (unsigned)address,
                (unsigned)pool_handle, (unsigned)pool_guest, (unsigned long long)pool_id, (unsigned)offset);
        }
    }
    RET(1u);  // NVNboolean true
}

// uint32_t nvnTextureGetTextureID(const NVNtexture *): not in the reference, which returns the same counter
// through nvnTextureGetDebugID as a 64-bit value; the 32-bit texture id here is the low word of that one
// monotonically increasing debug id, so the two never disagree about which texture they name.
HLE_FUNC("nvnTextureGetTextureID", nvn_texture_get_texture_id) {
    uint32_t guest = ARG(0);
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;

    tally(FAM_TEXTURE);
    if (t == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureGetTextureID(%08x): no live texture handle there; answering 0\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    RET((uint32_t)t->id);
}

HLE_FUNC("nvnTextureGetSwizzle", nvn_texture_get_swizzle) {
    uint32_t guest = ARG(0), o0 = ARG(1), o1 = ARG(2), o2 = ARG(3), o3 = STK(0);
    uint32_t handle = 0u, sw[4] = {0u, 0u, 0u, 0u};
    NvnTexture *t;
    bool found = false;

    tally(FAM_TEXTURE);
    if (!guest_u32(guest, &handle) ||
        !guest_span(o0, 4u, MHGU_AOT_PERM_W) || !guest_span(o1, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(o2, 4u, MHGU_AOT_PERM_W) || !guest_span(o3, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    nvn_table_enter();
    t = tex_of(handle);
    if (t != NULL && t->used && t->guest == guest) {
        sw[0] = t->swizzle[0];
        sw[1] = t->swizzle[1];
        sw[2] = t->swizzle[2];
        sw[3] = t->swizzle[3];
        found = true;
    }
    nvn_table_leave();
    if (!found) {
        RET(0u);
        return;
    }
    ST32(o0, sw[0]);
    ST32(o1, sw[1]);
    ST32(o2, sw[2]);
    ST32(o3, sw[3]);
    RET(0u);
}

HLE_FUNC("nvnTextureGetDepthStencilMode", nvn_texture_get_depth_stencil_mode) {
    uint32_t guest = ARG(0), handle = 0u, mode = 0u;
    NvnTexture *t;
    bool found = false;

    tally(FAM_TEXTURE);
    if (!guest_u32(guest, &handle)) {
        RET(0u);
        return;
    }
    nvn_table_enter();
    t = tex_of(handle);
    if (t != NULL && t->used && t->guest == guest) {
        mode = t->depth_stencil_mode;
        found = true;
    }
    nvn_table_leave();
    RET(found ? mode : 0u);
}

HLE_FUNC("nvnTextureFinalize", nvn_texture_finalize) {
    uint32_t guest = ARG(0), handle = 0u, texture_handle = 0u;
    uint64_t texture_id = 0u;
    NvnTexture *t;
    bool first = NVN_ONCE();

    tally(FAM_TEXTURE);
    if (!guest_u32(guest, &handle) || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureFinalize(%08x): the object's handle word is not a readable/writable guest "
                "4-byte span; nothing released\n", (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    t = tex_of(handle);
    if (t == NULL) {
        nvn_table_leave();
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureFinalize(%08x): no live texture handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    texture_handle = t->handle;
    texture_id = t->id;
    t->used = false;
    nvn_table_leave();
    ST32(guest, 0u);
    if (first)
        LOG("[nvn] nvnTextureFinalize(%08x): texture %u (debug id %llu) released; no GPU resource exists to "
            "destroy\n", (unsigned)guest, (unsigned)texture_handle,
            (unsigned long long)texture_id);
    RET(0u);
}

// ---- the original font-page blit: real texel transfer in the reviewed shape -----------------------------
// The paging state machine 0xd82704 (caller LR 0xda1e14) copies one resident font_festa page into the
// dynamic atlas rGUIFont builds for itself ([font+0x78][slot], built by 0xd0804c(0x210,0x10) plus 0xd09098
// with count = 1 / src = 0 -- the same pixel-less single-level low ABI this project's TTX seam uses).  The
// two NVN edges of that blit are the map helper 0xd0a87c (level = idx % mips, layer = idx / mips, and both
// call sites here use idx = 0, so level 0 / layer 0; it returns {ptr, pitch, bytes} with ptr = [low+0x1c4]
// + ip for a linear map at 0xd0ab24 and [low+0x18] otherwise at 0xd0acd8, and a per-texel pitch at
// 0xd0ab54):
//   * page side, map flags = 0: nvnTextureInvalidateTexels then nvnTextureReadTexelsStrided -- a GPU -> CPU
//     download OUT of the page's storage, which is the original Tegra block-linear span the ARC payload
//     carried (the multi-level fall-through kept it verbatim, 68a4756).  The ten resident pages themselves
//     get no run-time write at all: the atlas is the only destination.
//   * atlas side, map flags = 1: commit (0xd82974 / 0xd82be8) -> 0xd0ad48 nvnTextureWriteTexels(low+0x3c,
//     low+0x1f8, low+0x1fc {0,0,0,W,H,1}) and 0xd0ad68 nvnTextureFlushTexels.  0xd82bd4 by contrast reaches
//     only nvnMemoryPoolFlushMappedRange(low+0x1c0, [low+0x14]): cache maintenance, not an upload.
//   * identity: 0xd08b74 / 0xd08bb0 / 0xd08bb4 write low+0x3c = low+0x40 (the NVNtexture the game passes)
//     and low+0x34 = that same address, and the consumer 0xdc21bc reads low+0x34 -- so the surface uploaded
//     here is the surface sampled, and both words are checked below.
// Everything outside that shape stays the protocol no-op it was, with its own counter and its own reason.
#define NVN_FONT_LOW_VPTR 0x19914A8u  // the original low record's vptr (the same value title_gui_capture.c
                                      // TGC_LOW_VPTR and native_resources.c NR_LOW_VPTR prove live)
#define NVN_LOW_TEX_OFFSET 0x40u      // the NVNtexture the game passes is low + 0x40
#define NVN_LOW_V_SIZE 0x14u          // bytes of the CPU copy the original factory filled
#define NVN_LOW_V_STORE 0x18u         // storage base (block-linear for a page; 0 when unused)
#define NVN_LOW_V_WIDTH 0x1Eu         // u16
#define NVN_LOW_V_HEIGHT 0x20u        // bits 0..13
#define NVN_LOW_V_MIPS 0x22u          // bits 8..15, packed by 0xd0811c from the ctor's count
#define NVN_LOW_V_OWNER 0x34u         // sampled surface id (0xd08bb0 / 0xd08bb4)
#define NVN_LOW_V_TEX 0x3Cu           // NVNtexture id word, == low + 0x40 (0xd08b74)
#define NVN_LOW_V_FORMAT 0x28u        // the low/TEX format code, not the NVNformat enum
#define NVN_LOW_V_CPU 0x1C4u          // CPU-side span base (0xd0ab24's linear case)
#define NVN_LOW_FIELDS 0x1C8u         // one past NVN_LOW_V_CPU: the whole range read here
#define NVN_LOW_FORMAT_RGBA8 0x7u     // native_resources.c NR_TEX_LOW_FORMAT_RGBA8 (BC1 0x13, BC3 0x17)

// The resident pages are 1024x1024 RGBA8 (docs/formats/title-font-resident.md).  A larger or raggeder shape
// is refused instead of guessed, because the download below walks whole GOB rows of 64 bytes.
#define NVN_TEXEL_MAX_DIM 1024u
#define NVN_TEXEL_ROW_BYTES (NVN_TEXEL_MAX_DIM * 4u)
#define NVN_TEXEL_BAND_ROWS 8u  // one GOB is 64 bytes by 8 rows
#define NVN_GOB_BYTES 512u
#define NVN_GOB_ROW_BYTES 64u
#define NVN_GOB_SECTORS 4u
#define NVN_GOB_SECTOR_BYTES 16u

// The 32-entry 16-byte sector order inside a GOB row: tools/mhxx/tex_blocklinear.py SWIZZLE_TABLE (the
// NVIDIA table yuzu/suyu use in block_linear_unswizzle_2d.comp), the table that module's block_offset()
// indexes the same way -- row inside the GOB times 4 plus the 16-byte column inside the 64-byte GOB row,
// giving which sector of the GOB holds that piece.
static const uint8_t g_gob_sector[32] = {
    0,  2,  16, 18, 1,  3,  17, 19, 4,  6,  20, 22, 5,  7,  21, 23,
    8,  10, 24, 26, 9,  11, 25, 27, 12, 14, 28, 30, 13, 15, 29, 31,
};

typedef enum {
    TEXEL_OK = 0,
    TEXEL_REF_IDENTITY,  // not a low at texture - 0x40, wrong vptr, or +0x34 / +0x3c disagree
    TEXEL_REF_FORMAT,    // the low's format code is not RGBA8
    TEXEL_REF_REGION,    // the region is not level 0 of this texture's own full extent
    TEXEL_REF_LAYOUT,    // dimensions, mip count or span outside the layout this decodes
    TEXEL_REF_DST,       // destination span or row stride unusable
    TEXEL_REF_IO,        // a bridge copy failed partway (bytes already copied stay copied)
    TEXEL_REF_COUNT
} TexelRefusal;

static const char *const g_texel_refusal[TEXEL_REF_COUNT] = {
    "ok",
    "not the reviewed low identity",
    "the low's format is not RGBA8",
    "the region is not level 0 of the full extent",
    "dimensions / mip count / span outside the proved layout",
    "destination span or row stride unusable",
    "a bridge copy failed partway",
};

// One counter per reason, exact; only the first eight lines per reason are written.  The once-per-name
// argument line of each entry point is kept, so the file's logging policy is unchanged and a real transfer
// adds its own capped line rather than replacing anything.
static uint32_t g_texel_refused[TEXEL_REF_COUNT];
static uint32_t g_texel_downloads;      // pages really decoded into the caller's staging
static uint32_t g_texel_uploads;        // atlases really published to GXM
static uint32_t g_texel_upload_refused; // reviewed atlases the GXM side refused
static uint8_t g_texel_band[NVN_TEXEL_BAND_ROWS * NVN_TEXEL_ROW_BYTES];
static uint8_t g_texel_gob[NVN_GOB_BYTES];
/* Only the palette and page reader write the band, under g_texel_mutex. */
static bool g_band_is_palette;
// The band and the GOB scratch are one static each.  The guest renderer thread is the only caller, but the
// lock says so instead of assuming it (the style of the queue submit lock above).
static pthread_mutex_t g_texel_mutex = PTHREAD_MUTEX_INITIALIZER;

static void texel_lock(void) {
    int rc = pthread_mutex_lock(&g_texel_mutex);
    if (rc != 0) FATAL("nvn texel mutex lock failed (%d)\n", rc);
}

static void texel_unlock(void) {
    int rc = pthread_mutex_unlock(&g_texel_mutex);
    if (rc != 0) FATAL("nvn texel mutex unlock failed (%d)\n", rc);
}

// The reason a texture stayed a protocol no-op: an exact counter per reason, the first eight lines per
// reason written.  The once-per-name argument line the entry point keeps is separate, so nothing that was
// logged before is lost.
static void texel_note(const char *name, uint32_t texture_guest, TexelRefusal why) {
    if (why == TEXEL_OK || why >= TEXEL_REF_COUNT) return;
    if (spend(&g_texel_refused[why], 8u))
        LOG("[nvn] %s(%08x): no texel transfer, %s\n", name, (unsigned)texture_guest,
            g_texel_refusal[why]);
}

// The storage rule of the reviewed shape: the map helper's own choice -- [low+0x18] when it is set and
// [low+0x1c4] otherwise (0xd0acd8 / 0xd0ab24) -- plus the byte count this build may read from it.
typedef enum {
    TEXEL_STORE_PAGE = 0,  // the resident page: the span must BE the whole block-linear chain
    TEXEL_STORE_ATLAS = 1  // the dynamic atlas: a linear span at least one tight level 0 long
} TexelStorageKind;

typedef struct {
    uint32_t low;
    uint32_t storage;
    uint32_t size;
    uint32_t width, height, mips;
    uint64_t level0;  // block-linear level-0 bytes, from the geom below
    NvnTexGeom geom;
} TexelSource;

// Prove the reviewed shape from the low's own fields.  Every byte is span-checked before it is read and
// nothing is invented: a refusal names its reason and the caller keeps the counted protocol no-op.
static TexelRefusal texel_reviewed_source(uint32_t texture_guest, const int32_t *region,
                                          bool region_ok, TexelStorageKind kind, TexelSource *s) {
    uint64_t tight;

    memset(s, 0, sizeof *s);
    if (texture_guest < NVN_LOW_TEX_OFFSET) return TEXEL_REF_IDENTITY;
    s->low = texture_guest - NVN_LOW_TEX_OFFSET;
    if (!guest_span(s->low, NVN_LOW_FIELDS, MHGU_AOT_PERM_R)) return TEXEL_REF_IDENTITY;
    if (LD32(s->low) != NVN_FONT_LOW_VPTR) return TEXEL_REF_IDENTITY;
    if (LD32(s->low + NVN_LOW_V_TEX) != texture_guest) return TEXEL_REF_IDENTITY;
    if (LD32(s->low + NVN_LOW_V_OWNER) != texture_guest) return TEXEL_REF_IDENTITY;
    if (LD32(s->low + NVN_LOW_V_FORMAT) != NVN_LOW_FORMAT_RGBA8) return TEXEL_REF_FORMAT;
    s->width = LD16(s->low + NVN_LOW_V_WIDTH);
    s->height = LD32(s->low + NVN_LOW_V_HEIGHT) & 0x3FFFu;
    s->mips = (LD32(s->low + NVN_LOW_V_MIPS) >> 8) & 0xFFu;
    if (s->width == 0u || s->height == 0u || s->mips < 1u) return TEXEL_REF_LAYOUT;
    if (s->width > NVN_TEXEL_MAX_DIM || s->height > NVN_TEXEL_MAX_DIM) return TEXEL_REF_LAYOUT;
    // 64 divides the row: the GOB walk below tiles a row with whole 64-byte chunks.
    if ((s->width % (NVN_GOB_SECTORS * NVN_GOB_SECTOR_BYTES)) != 0u) return TEXEL_REF_LAYOUT;
    // The atlas low is a single-level object (0xd09098 received count = 1); a page carries its chain.
    if (kind == TEXEL_STORE_ATLAS && s->mips != 1u) return TEXEL_REF_LAYOUT;
    if (!region_ok || region == NULL) return TEXEL_REF_REGION;
    if (region[0] != 0 || region[1] != 0 || region[2] != 0 || region[5] != 1 ||
        region[3] != (int32_t)s->width || region[4] != (int32_t)s->height)
        return TEXEL_REF_REGION;
    // RGBA8 in the low's code space is a 1x1-texel block of 4 bytes -- the g_formats RGBA8 shape above
    // ([0x25]..[0x28]), NOT format id 0x7, which in the NVNenum is R16.  The geometry is therefore built by
    // hand and then run through the Tegra arithmetic this file already had, unchanged.
    s->geom.width = s->width;
    s->geom.height = s->height;
    s->geom.depth = 1u;
    s->geom.layers = 1u;
    s->geom.levels = s->mips;
    s->geom.bpb = 4u;
    s->geom.bw = 1u;
    s->geom.bh = 1u;
    s->geom.bh_log2 = nvn_gob_height_log2(nvn_div_up(s->height, s->geom.bh));
    s->geom.bd_log2 = 0u;
    s->level0 = nvn_level_bytes(&s->geom, 0u);
    tight = (uint64_t)s->width * (uint64_t)s->height * 4u;
    s->size = LD32(s->low + NVN_LOW_V_SIZE);
    if (kind == TEXEL_STORE_PAGE) {
        // The span the original factory filled must be EXACTLY the block-linear total of this
        // (width, height, mips) chain, with mips read from this same low -- the count 0xd0811c packed and
        // the count 0xd08a5c sized, so they agree by construction and this equality cross-checks the
        // LAYOUT rather than the game's bookkeeping: a linear span would hold the tight sum instead.  For
        // a 1024x1024 RGBA8 page the total is 5,593,600 at 10 levels and 5,594,112 at 11, the two figures
        // docs/formats/title-texture-store.md measured as the original span and as the ARC payload (the
        // static-NULL quality slot makes the constructed count mips - 1).
        if ((uint64_t)s->size != nvn_block_linear_bytes(&s->geom)) return TEXEL_REF_LAYOUT;
        if (s->level0 > (uint64_t)s->size) return TEXEL_REF_LAYOUT;
    } else if ((uint64_t)s->size < tight) {
        return TEXEL_REF_LAYOUT;
    }
    s->storage = LD32(s->low + NVN_LOW_V_STORE);
    if (s->storage == 0u) s->storage = LD32(s->low + NVN_LOW_V_CPU);
    if (s->storage == 0u) return TEXEL_REF_LAYOUT;
    if (s->level0 > (uint64_t)UINT32_MAX || tight > (uint64_t)UINT32_MAX) return TEXEL_REF_LAYOUT;
    if (!guest_span(s->storage, kind == TEXEL_STORE_PAGE ? (uint32_t)s->level0 : (uint32_t)tight,
                    MHGU_AOT_PERM_R))
        return TEXEL_REF_LAYOUT;
    return TEXEL_OK;
}

// The destination rule: the caller's own staging, `stride` bytes per row (ARG(4) of the Strided form, or
// the tight width * 4 the plain form implies, which is the pitch 0xd0ab54 computes for an uncompressed
// format), must be writable as far as the last row it will receive.
static bool texel_destination_ok(uint32_t data_guest, uint32_t stride, uint32_t width,
                                 uint32_t height) {
    uint64_t need;

    if (data_guest == 0u || (uint64_t)stride < (uint64_t)width * 4u) return false;
    need = (uint64_t)stride * (uint64_t)(height - 1u) + (uint64_t)width * 4u;
    if (need > (uint64_t)UINT32_MAX) return false;
    return guest_span(data_guest, (uint32_t)need, MHGU_AOT_PERM_W);
}

// Decode one level-0 Tegra block-linear image into the caller's linear staging.  Each GOB (64 bytes by 8
// rows) is read once, and its four 16-byte sectors per row are placed into a band of up to 8 destination
// rows that is then written with one checked copy per row.  The rank/sector arithmetic is
// tools/mhxx/tex_blocklinear.py block_offset() (lines 103..121) at 16-byte granularity with the RGBA8
// 1x1-texel block -- gx = byte column / 64, gy = row / 8, ly = row % 8,
//   rank = ((gy >> bh) * gob_cols + gx) * (1 << bh) + (gy & ((1 << bh) - 1)),
//   byte = rank * 512 + sector[ly * 4 + (byte column % 64) / 16] * 16 + (byte column & 15) --
// and `bh` is the SAME level-0 block height nvn_level_bytes() uses for this level (its shrink loop at the
// top of that function, copied below), so the bytes this walks are exactly the bytes whose total the guard
// above compared with [low+0x14].  For a power-of-two block count that is also tex_blocklinear.py
// _gob_height(); the two differ only when the block count is not a power of two, and the 64-byte row rule
// above already refuses the widths where that could matter.
static TexelRefusal texel_page_download(const TexelSource *s, uint32_t data_guest, uint32_t stride) {
    uint32_t gob_rows = nvn_div_up(s->height, NVN_TEXEL_BAND_ROWS);
    uint32_t gob_cols = (s->width * 4u) / NVN_GOB_ROW_BYTES;  // exact: width % 64 == 0 was required
    uint32_t bh = s->geom.bh_log2;
    uint32_t gy, gx, ly, sc;

    while (bh > 0u && (8u << (bh - 1u)) >= s->height) bh--;  // nvn_level_bytes()'s level-0 shrink
    for (gy = 0u; gy < gob_rows; gy++) {
        memset(g_texel_band, 0, sizeof g_texel_band);
        for (gx = 0u; gx < gob_cols; gx++) {
            uint64_t rank = ((((uint64_t)gy >> bh) * (uint64_t)gob_cols) + (uint64_t)gx) *
                                (1ull << bh) +
                            ((uint64_t)gy & ((1ull << bh) - 1ull));
            uint64_t goff = rank * (uint64_t)NVN_GOB_BYTES;

            if (goff + (uint64_t)NVN_GOB_BYTES > (uint64_t)s->size) return TEXEL_REF_LAYOUT;
            if (mhgu_aot_read(s->storage + (uint32_t)goff, NVN_GOB_BYTES, g_texel_gob).status !=
                MHGU_AOT_OK)
                return TEXEL_REF_IO;
            for (ly = 0u; ly < NVN_TEXEL_BAND_ROWS; ly++) {
                if ((uint64_t)gy * NVN_TEXEL_BAND_ROWS + (uint64_t)ly >= (uint64_t)s->height) break;
                for (sc = 0u; sc < NVN_GOB_SECTORS; sc++)
                    memcpy(&g_texel_band[(uint32_t)ly * NVN_TEXEL_ROW_BYTES +
                                         gx * NVN_GOB_ROW_BYTES + sc * NVN_GOB_SECTOR_BYTES],
                           &g_texel_gob[(uint32_t)g_gob_sector[ly * NVN_GOB_SECTORS + sc] *
                                        NVN_GOB_SECTOR_BYTES],
                           NVN_GOB_SECTOR_BYTES);
            }
        }
        for (ly = 0u; ly < NVN_TEXEL_BAND_ROWS; ly++) {
            uint64_t y = (uint64_t)gy * NVN_TEXEL_BAND_ROWS + (uint64_t)ly;

            if (y >= (uint64_t)s->height) break;
            if (mhgu_aot_write(data_guest + (uint32_t)(y * (uint64_t)stride), s->width * 4u,
                               &g_texel_band[(uint32_t)ly * NVN_TEXEL_ROW_BYTES]).status != MHGU_AOT_OK)
                return TEXEL_REF_IO;
        }
    }
    return TEXEL_OK;
}

// The atlas module's guest window: one row at a time, one checked copy each.  That module never touches
// guest memory itself, so the bridge stays this file's business.
static bool texel_atlas_row(uint32_t guest, void *dst, uint32_t bytes) {
    return mhgu_aot_read(guest, bytes, dst).status == MHGU_AOT_OK;
}

static const TitleFontAtlasIo g_texel_io = { texel_atlas_row };

/* The character creator samples its RGBA palette on the CPU. Its GXM
 * binding has no guest Tegra backing. Accept only the exact live member
 * and copy its offline linear representation, reusing the band scratch. */
static TexelRefusal texel_palette(uint32_t low, const int32_t region[6],
                                   uint32_t dst, uint32_t stride) {
    static const uint8_t swizzled[32] = {
        0x68,0x25,0xb8,0x31,0x0c,0xa8,0x53,0x7c,
        0x0f,0x9f,0x95,0x05,0x41,0x95,0x11,0xe7,
        0xa8,0xcb,0x9f,0xd6,0xde,0xa1,0x16,0xae,
        0x44,0x9a,0xc0,0x4c,0x17,0x39,0xb6,0x7e
    };
    enum { ROW=512*4, ROWS=16, SIZE=ROW*ROWS };
    _Static_assert(sizeof g_texel_band >= SIZE, "palette scratch");
    TitleTextureInfo info;
    uint32_t owner=0;
    bool found=false;
    if (title_texture_binding_resolve_low(low,&found,&owner,&info).status!=TITLE_TEXTURE_BINDING_OK ||
        !found || info.width!=512 || info.height!=ROWS || info.format!=TITLE_TEXTURE_FORMAT_RGBA8 ||
        info.source_mips!=1 || info.payload_bytes!=SIZE || memcmp(info.sha256,swizzled,32) ||
        !owner || !guest_span(owner,0xd4u,MHGU_AOT_PERM_R) ||
        LD32(owner)!=0x019936dcu || LD32(owner+0xd0u)!=low)
        return TEXEL_REF_IDENTITY;
    if (region[0] || region[1] || region[2] || region[3]!=512 || region[4]!=ROWS || region[5]!=1) {
        LOG("[nvn] palette read region %d %d %d %d %d %d refused\n",
            region[0],region[1],region[2],region[3],region[4],region[5]);
        return TEXEL_REF_REGION;
    }
    if (!texel_destination_ok(dst,stride,512,ROWS)) return TEXEL_REF_DST;
    texel_lock();
    TexelRefusal rc=TEXEL_REF_IO;
    if (!g_band_is_palette) {
        SceUID fd=sceIoOpen("ux0:/data/mhxx/data/native/player/skin.rgba",SCE_O_RDONLY,0);
        if (fd>=0) {
            unsigned done=0;
            if (sceIoLseek(fd,0,SCE_SEEK_END)==SIZE) {
                while (done<SIZE) {
                    int n=sceIoPread(fd,g_texel_band+done,SIZE-done,done);
                    if (n<=0 || (unsigned)n>SIZE-done) break;
                    done+=(unsigned)n;
                }
            }
            if (!sceIoClose(fd) && done==SIZE) {
                char digest[GR_SHA256_HEX];
                gr_sha256_hex_of(g_texel_band,SIZE,digest);
                g_band_is_palette=gr_sha256_hex_equals(digest,"9543fd22c481c9d0fe1b7b71e0db86cfc1582861d0f0d70aadb007a169226257");
            }
        }
    }
    if (g_band_is_palette) {
        /* The original picker scans the palette repeatedly. Tight rows
         * fit two checked 16 KiB writes without extending a short pin. */
        unsigned batch=stride==ROW ? ROWS/2 : 1;
        unsigned y=0;
        while (y<ROWS && mhgu_aot_write(dst+y*stride,ROW*batch,g_texel_band+y*ROW).status==MHGU_AOT_OK)
            y+=batch;
        if (y==ROWS) { rc=TEXEL_OK; ++g_texel_downloads; }
    }
    texel_unlock();
    return rc;
}

// The shared body of the two read entry points.  TEXEL_OK means every destination row was written; any
// TEXEL_REF_* means this build claimed nothing -- except TEXEL_REF_IO, whose honest meaning is the bridge's
// own bytes_completed rule: rows already copied stay copied and no transfer is reported.
static TexelRefusal texel_read_texels(const int32_t *region, bool region_ok, uint32_t texture_guest,
                                      uint32_t data_guest, uint32_t stride, bool tight_stride,
                                      TexelSource *s) {
    TexelRefusal why = texel_reviewed_source(texture_guest, region, region_ok, TEXEL_STORE_PAGE, s);
    if (why==TEXEL_REF_IDENTITY && region_ok && s->low &&
        guest_span(s->low,NVN_LOW_FIELDS,MHGU_AOT_PERM_R) && LD32(s->low)==NVN_FONT_LOW_VPTR &&
        LD32(s->low+NVN_LOW_V_TEX)==texture_guest && LD32(s->low+NVN_LOW_V_FORMAT)==NVN_LOW_FORMAT_RGBA8 &&
        LD16(s->low+NVN_LOW_V_WIDTH)==512 && (LD32(s->low+NVN_LOW_V_HEIGHT)&0x3fffu)==16) {
        s->width=512;
        s->height=16;
        return texel_palette(s->low,region,data_guest,tight_stride ? 2048u : stride);
    }

    if (why != TEXEL_OK) return why;
    if (tight_stride) stride = s->width * 4u;
    if (!texel_destination_ok(data_guest, stride, s->width, s->height)) return TEXEL_REF_DST;
    texel_lock();
    g_band_is_palette=false;
    why = texel_page_download(s, data_guest, stride);
    if (why == TEXEL_OK) g_texel_downloads++;
    texel_unlock();
    return why;
}

// The transfer line for both read entry points: the geometry that moved, capped the same way the anomaly
// lines are (the first four, then every 64th).
static void texel_report_download(const char *name, uint32_t texture_guest, const TexelSource *s,
                                  uint32_t stride) {
    if (g_texel_downloads <= 4u || (g_texel_downloads & 63u) == 0u)
        LOG("[nvn] %s(%08x): texture low %08x read %ux%u RGBA8 linear, "
            "stride %u (%u download(s))\n", name, (unsigned)texture_guest, (unsigned)s->low,
            (unsigned)s->width, (unsigned)s->height, (unsigned)stride, (unsigned)g_texel_downloads);
}

// The upload edge.  The atlas bytes, the GXM descriptor and the guest_low -> binding record live in
// src/platform/vita/title_font_atlas.h; the binding is registered before this returns, which is what the
// original order needs (the font update pass runs before the glyph draws that read low+0x34).
static TexelRefusal texel_write_texels(const int32_t *region, bool region_ok, uint32_t texture_guest,
                                       TexelSource *s, TitleFontAtlasResult *out) {
    TexelRefusal why = texel_reviewed_source(texture_guest, region, region_ok, TEXEL_STORE_ATLAS, s);

    out->status = TITLE_FONT_ATLAS_OK;
    out->native_error = 0;
    if (why != TEXEL_OK) return why;
    texel_lock();
    *out = title_font_atlas_publish(s->low, s->width, s->height, s->storage,
                                    (uint32_t)((uint64_t)s->width * 4u * (uint64_t)s->height),
                                    &g_texel_io, NULL);
    if (out->status == TITLE_FONT_ATLAS_OK) g_texel_uploads++;
    else g_texel_upload_refused++;
    texel_unlock();
    return TEXEL_OK;
}

// void nvnTextureWriteTexels(NVNtexture *, const NVNtextureView *, const NVNtextureRegion *, const void *):
// the reference's entry point is (texture, view, region, data), region an int32[6] {x,y,z,w,h,d} and data a
// linear source (objects.c:414).  The original caller here is the commit helper 0xd0ad48, which passes only
// THREE registers -- (low+0x3c, low+0x1f8, low+0x1fc) -- because its source is the texture's own CPU span,
// so the fourth word this build logs is whatever the caller's r3 happened to hold and carries no meaning:
// it is logged for the record and never dereferenced.  For the reviewed atlas shape this call is a real
// upload (texel_write_texels); every other texture keeps the protocol no-op below.
HLE_FUNC("nvnTextureWriteTexels", nvn_texture_write_texels) {
    uint32_t texture_guest = ARG(0), view_guest = ARG(1), region_guest = ARG(2), data_guest = ARG(3);
    uint32_t texture_handle = 0u;
    int32_t region[6];
    bool region_ok = false;
    bool first = NVN_ONCE();
    TexelSource s;
    TitleFontAtlasResult upload;
    TexelRefusal why;

    tally(FAM_TEXTURE);
    (void)guest_u32(texture_guest, &texture_handle);
    if (region_guest != 0u && guest_span(region_guest, 24u, MHGU_AOT_PERM_R))
        region_ok = mhgu_aot_read(region_guest, 24u, region).status == MHGU_AOT_OK;
    why = texel_write_texels(region, region_ok, texture_guest, &s, &upload);
    if (why == TEXEL_OK) {
        if (upload.status == TITLE_FONT_ATLAS_OK) {
            if (g_texel_uploads <= 4u || (g_texel_uploads & 63u) == 0u)
                LOG("[nvn] nvnTextureWriteTexels(%08x, region %08x [%s]): font atlas low %08x %ux%u RGBA8 "
                    "-> GXM swizzled CDRAM, binding registered (%u upload(s))\n",
                    (unsigned)texture_guest, (unsigned)region_guest, region_ok ? "readable" : "not read",
                    (unsigned)s.low, (unsigned)s.width, (unsigned)s.height, (unsigned)g_texel_uploads);
        } else if (spend(&g_texel_upload_refused, 8u)) {
            LOG("[nvn] nvnTextureWriteTexels(%08x): atlas refused, status %d native %08x: %s\n",
                (unsigned)texture_guest, (int)upload.status, (unsigned)upload.native_error,
                title_font_atlas_last_error());
        }
        RET(0u);
        return;
    }
    texel_note("nvnTextureWriteTexels", texture_guest, why);
    if (first)
        LOG("[nvn] nvnTextureWriteTexels(%08x, view %08x, region %08x [%s], data %08x): this build performs "
            "no texel transfer for a texture that is not the reviewed font atlas; protocol no-op "
            "(texture %08x)\n", (unsigned)texture_guest, (unsigned)view_guest, (unsigned)region_guest,
            region_ok ? "readable" : "not read", (unsigned)data_guest, (unsigned)texture_handle);
    RET(0u);
}


// void nvnTextureWriteTexelsStrided(NVNtexture *, const NVNtextureView *, const NVNtextureRegion *,
// const void *, ptrdiff_t rowStride): the reference logs 'not implemented' and returns (objects.c:419).  This
// build reads the arguments and returns: no texel transfer, no staging copy and no partial publish.  The
// original blit never calls it -- the atlas commit reaches 0xd0ad48, the plain form above.
HLE_FUNC("nvnTextureWriteTexelsStrided", nvn_texture_write_texels_strided) {
    uint32_t texture_guest = ARG(0), view_guest = ARG(1), region_guest = ARG(2), data_guest = ARG(3);
    uint32_t row_stride = ARG(4), texture_handle = 0u;
    int32_t region[6];
    bool region_ok = false;
    bool first = NVN_ONCE();

    tally(FAM_TEXTURE);
    (void)guest_u32(texture_guest, &texture_handle);
    if (region_guest != 0u && guest_span(region_guest, 24u, MHGU_AOT_PERM_R))
        region_ok = mhgu_aot_read(region_guest, 24u, region).status == MHGU_AOT_OK;
    if (first)
        LOG("[nvn] nvnTextureWriteTexelsStrided(%08x, view %08x, region %08x [%s], data %08x, stride %u): this "
            "build performs no texel transfer; protocol no-op (texture %08x)\n", (unsigned)texture_guest,
            (unsigned)view_guest, (unsigned)region_guest, region_ok ? "readable" : "not read",
            (unsigned)data_guest, (unsigned)row_stride, (unsigned)texture_handle);
    RET(0u);
}


// void nvnTextureReadTexels / nvnTextureReadTexelsStrided(const NVNtexture *, const NVNtextureView *,
// const NVNtextureRegion *, void *[, ptrdiff_t]): the reference copies out of the guest storage it swizzled
// into (objects.c:426 read_texels).  This build never swizzled anything, but the original font blit asks
// for exactly this download: the resident page's own storage is the original Tegra block-linear span and
// the flags-0 side of the map hands back a linear destination, so for the reviewed shape the entry point
// decodes that layout into the caller's staging row by row (texel_page_download).  The plain form implies
// the tight stride width * 4, the pitch 0xd0ab54 computes for an uncompressed format.  Every other texture
// keeps the protocol no-op, with a counted reason of its own.
HLE_FUNC("nvnTextureReadTexels", nvn_texture_read_texels) {
    uint32_t texture_guest = ARG(0), view_guest = ARG(1), region_guest = ARG(2), data_guest = ARG(3);
    uint32_t texture_handle = 0u, stride;
    int32_t region[6];
    bool region_ok = false;
    bool first = NVN_ONCE();
    TexelSource s;
    TexelRefusal why;

    tally(FAM_TEXTURE);
    (void)guest_u32(texture_guest, &texture_handle);
    if (region_guest != 0u && guest_span(region_guest, 24u, MHGU_AOT_PERM_R))
        region_ok = mhgu_aot_read(region_guest, 24u, region).status == MHGU_AOT_OK;
    why = texel_read_texels(region, region_ok, texture_guest, data_guest, 0u, true, &s);
    if (why == TEXEL_OK) {
        stride = s.width * 4u;  // the plain form's own tight pitch, as the guard required
        texel_report_download("nvnTextureReadTexels", texture_guest, &s, stride);
        RET(0u);
        return;
    }
    texel_note("nvnTextureReadTexels", texture_guest, why);
    if (first)
        LOG("[nvn] nvnTextureReadTexels(%08x, view %08x, region %08x [%s], data %08x): this build performs no "
            "texel transfer for a texture that is not the reviewed font page and leaves the destination "
            "unchanged; protocol no-op (texture %08x)\n", (unsigned)texture_guest, (unsigned)view_guest,
            (unsigned)region_guest, region_ok ? "readable" : "not read", (unsigned)data_guest,
            (unsigned)texture_handle);
    RET(0u);
}


HLE_FUNC("nvnTextureReadTexelsStrided", nvn_texture_read_texels_strided) {
    uint32_t texture_guest = ARG(0), view_guest = ARG(1), region_guest = ARG(2), data_guest = ARG(3);
    uint32_t out_stride = ARG(4), texture_handle = 0u;
    int32_t region[6];
    bool region_ok = false;
    bool first = NVN_ONCE();
    TexelSource s;
    TexelRefusal why;

    tally(FAM_TEXTURE);
    (void)guest_u32(texture_guest, &texture_handle);
    if (region_guest != 0u && guest_span(region_guest, 24u, MHGU_AOT_PERM_R))
        region_ok = mhgu_aot_read(region_guest, 24u, region).status == MHGU_AOT_OK;
    why = texel_read_texels(region, region_ok, texture_guest, data_guest, out_stride, false, &s);
    if (why == TEXEL_OK) {
        texel_report_download("nvnTextureReadTexelsStrided", texture_guest, &s, out_stride);
        RET(0u);
        return;
    }
    texel_note("nvnTextureReadTexelsStrided", texture_guest, why);
    if (first)
        LOG("[nvn] nvnTextureReadTexelsStrided(%08x, view %08x, region %08x [%s], data %08x, stride %u): this "
            "build performs no texel transfer for a texture that is not the reviewed font page and leaves "
            "the destination unchanged; protocol no-op (texture %08x)\n", (unsigned)texture_guest,
            (unsigned)view_guest, (unsigned)region_guest, region_ok ? "readable" : "not read",
            (unsigned)data_guest, (unsigned)out_stride, (unsigned)texture_handle);
    RET(0u);
}


// size_t nvnTextureGetStorageSize(const NVNtexture *): the reference computes the Tegra layout's total
// (objects.c:373).  This port lays out no Tegra layout; the provable equivalents are the record's own
// linear arithmetic -- stride * height when the texture is linear (flags bit 4), exactly the builder
// formula -- and a refusal (0, logged) for block-linear storage, whose byte total this port cannot
// state without inventing a GOB layout.
HLE_FUNC("nvnTextureGetStorageSize", nvn_texture_get_storage_size) {
    uint32_t guest = ARG(0);
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    uint32_t flags = 0u, stride = 0u;
    NvnTexGeom g;
    bool have = false;
    uint64_t v = 0u;
    bool first = NVN_ONCE();

    tally(FAM_TEXTURE);
    memset(&g, 0, sizeof g);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) {
        const NvnFmt *f = fmt_of(t->format);
        flags = t->flags;
        stride = t->stride;
        if (f != NULL) {
            g.width = t->width;
            g.height = t->target == 0u || t->target == 3u ? 1u : t->height;
            g.depth = t->target == 2u ? t->depth : 1u;
            g.layers = 1u;
            if (t->target == 3u) g.layers = t->height;
            else if (t->target == 4u || t->target == 6u || t->target == 9u) g.layers = t->depth;
            else if (t->target == 8u) g.layers = 6u;
            if (g.layers == 0u) g.layers = 1u;
            g.levels = t->levels != 0u ? t->levels : 1u;
            g.bpb = f->bytes;
            g.bw = f->bw;
            g.bh = f->bh;
            g.bh_log2 = nvn_gob_height_log2(nvn_div_up(g.height, f->bh));
            g.bd_log2 = g.depth > 1u ? nvn_gob_depth_log2(g.depth) : 0u;
            have = g.width != 0u && g.height != 0u;
        }
    }
    nvn_table_leave();
    if ((flags & 0x10u) != 0u && stride != 0u) {
        v = (uint64_t)stride * (uint64_t)g.height;
    } else if (have) {
        v = nvn_block_linear_bytes(&g);
    } else if (first) {
        LOG("[nvn] nvnTextureGetStorageSize(%08x): no live texture with a known format there; 0\n",
            (unsigned)guest);
    }
    if (first)
        LOG("[nvn] nvnTextureGetStorageSize(%08x) -> %llu bytes (flags %#x stride %u)\n", (unsigned)guest,
            (unsigned long long)v, (unsigned)flags, (unsigned)stride);
    RET(v);
}

HLE_FUNC("nvnTextureSetDebugLabel", nvn_texture_set_debug_label) {
    tally(FAM_TEXTURE);
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureSetDebugLabel(%08x): no-op (no debug walk reads it back)\n", (unsigned)ARG(0));
    RET(0u);
}

// ---- texture getters (the record is the authority; every value below is one this file stored at
// Initialize) and texture views (the reference's 0x1C-byte guest struct: setmask@0, min/num levels at
// +0x4/+0x6, min/num layers at +0x8/+0xa, format@+0xC, swizzle@+0x10..+0x13, depth-stencil mode@+0x14,
// target@+0x18; the reference getters name the second u16 numLevels/numLayers, not an inclusive max).
// The reference's own answers are followed verbatim, including its zeros: nvnTextureGetMemoryPool
// answers 0 (objects.c:371) and GetViewOffset/GetStorageClass/GetRawStorageClass/GetSparseTileLayout/
// GetZCullStorageSize answer 0 (objects.c:372-379), so those zeros are the reference's behaviour, not
// a stub's.
HLE_FUNC("nvnTextureGetFlags", nvn_texture_get_flags) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->flags;
    nvn_table_leave();
    RET(v);
}

HLE_FUNC("nvnTextureGetTarget", nvn_texture_get_target) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->target;
    nvn_table_leave();
    RET(v);
}

HLE_FUNC("nvnTextureGetWidth", nvn_texture_get_width) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->width;
    nvn_table_leave();
    RET(v);
}

HLE_FUNC("nvnTextureGetHeight", nvn_texture_get_height) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->height;
    nvn_table_leave();
    RET(v);
}

HLE_FUNC("nvnTextureGetDepth", nvn_texture_get_depth) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->depth;
    nvn_table_leave();
    RET(v);
}

HLE_FUNC("nvnTextureGetLevels", nvn_texture_get_levels) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->levels;
    nvn_table_leave();
    RET(v);
}

HLE_FUNC("nvnTextureGetFormat", nvn_texture_get_format) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->format;
    nvn_table_leave();
    RET(v);
}

HLE_FUNC("nvnTextureGetSamples", nvn_texture_get_samples) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->samples;
    nvn_table_leave();
    RET(v);
}

HLE_FUNC("nvnTextureGetStride", nvn_texture_get_stride) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->stride;
    nvn_table_leave();
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureGetStride(%08x) -> %u\n", (unsigned)guest, (unsigned)v);
    RET(v);
}

// NVNtextureAddress nvnTextureGetTextureAddress(const NVNtexture *): 64-bit, so RET64 of the record's address.
HLE_FUNC("nvnTextureGetTextureAddress", nvn_texture_get_texture_address) {
    uint32_t guest = ARG(0);
    uint64_t v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->address;
    nvn_table_leave();
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureGetTextureAddress(%08x) -> %08llx\n", (unsigned)guest,
            (unsigned long long)v);
    RET64(v);
}

HLE_FUNC("nvnTextureGetMemoryPool", nvn_texture_get_memory_pool) {
    // The reference answers 0 here (objects.c:371): it does not hand the pool back either.
    tally(FAM_TEXTURE);
    RET(0u);
}

HLE_FUNC("nvnTextureGetMemoryOffset", nvn_texture_get_memory_offset) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->offset;
    nvn_table_leave();
    RET(v);
}

// uint64_t nvnTextureGetDebugID(const NVNtexture *): the record's lifetime id, as the reference answers its
// debug_id (objects.c:374).
HLE_FUNC("nvnTextureGetDebugID", nvn_texture_get_debug_id) {
    uint32_t guest = ARG(0);
    uint64_t v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    nvn_table_enter();
    if (t != NULL && t->used && t->guest == guest) v = t->id;
    nvn_table_leave();
    RET64(v);
}

// void nvnTextureGetSwizzle(const NVNtexture *, NVNswizzle[4]): four guest out-words.
// The reference's fixed zeros (objects.c:372-379): ViewOffset, StorageClass, RawStorageClass,
// SparseTileLayout, ZCullStorageSize.  Each is a real answer the reference gives every caller.
HLE_FUNC("nvnTextureGetViewOffset", nvn_texture_get_view_offset) { tally(FAM_TEXTURE); RET(0u); }
HLE_FUNC("nvnTextureGetStorageClass", nvn_texture_get_storage_class) { tally(FAM_TEXTURE); RET(0u); }
HLE_FUNC("nvnTextureGetRawStorageClass", nvn_texture_get_raw_storage_class) { tally(FAM_TEXTURE); RET(0u); }
HLE_FUNC("nvnTextureGetSparseTileLayout", nvn_texture_get_sparse_tile_layout) { tally(FAM_TEXTURE); RET(0u); }
HLE_FUNC("nvnTextureGetZCullStorageSize", nvn_texture_get_zcull_storage_size) { tally(FAM_TEXTURE); RET(0u); }

// NVNboolean nvnTextureCompare(const NVNtexture *, const NVNtexture *): the reference compares the two
// guest pointers (objects.c:380).
HLE_FUNC("nvnTextureCompare", nvn_texture_compare) {
    tally(FAM_TEXTURE);
    RET(ARG(0) == ARG(1) ? 1u : 0u);
}

// void nvnTextureFlushTexels / nvnTextureInvalidateTexels: the reference's own bodies are plain no-ops
// (objects.c:385-386).
HLE_FUNC("nvnTextureFlushTexels", nvn_texture_flush_texels) {
    tally(FAM_TEXTURE);
    if (NVN_ONCE())
        LOG("[nvn] nvnTextureFlushTexels(%08x, ...): no-op, as in the reference\n", (unsigned)ARG(0));
    RET(0u);
}

HLE_FUNC("nvnTextureInvalidateTexels", nvn_texture_invalidate_texels) {
    tally(FAM_TEXTURE);
    (void)c;
    RET(0u);
}

// ---- texture views: the reference's 0x1C-byte guest struct --------------------------------------------
HLE_FUNC("nvnTextureViewSetDefaults", nvn_texture_view_set_defaults) {
    uint32_t v = ARG(0);
    tally(FAM_TEXTURE);
    if (v != 0u && guest_span(v, 0x28u, MHGU_AOT_PERM_W)) guest_zero(v, 0x28u);
    RET(0u);
}

// SetLevels/SetLayers each OR a bit into setmask@0 and write the min/num u16 pair (objects.c:388-389;
// the getters call the second value numLevels/numLayers, not an inclusive maximum).
HLE_FUNC("nvnTextureViewSetLevels", nvn_texture_view_set_levels) {
    uint32_t v = ARG(0), min = ARG(1), max = ARG(2);
    tally(FAM_TEXTURE);
    if (v == 0u || !guest_span(v, 0xCu, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(v, LD32(v) | 1u);
    ST16(v + 4u, (uint16_t)min);
    ST16(v + 6u, (uint16_t)max);
    RET(0u);
}

HLE_FUNC("nvnTextureViewSetLayers", nvn_texture_view_set_layers) {
    uint32_t v = ARG(0), min = ARG(1), max = ARG(2);
    tally(FAM_TEXTURE);
    if (v == 0u || !guest_span(v, 0xCu, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(v, LD32(v) | 2u);
    ST16(v + 8u, (uint16_t)min);
    ST16(v + 10u, (uint16_t)max);
    RET(0u);
}

HLE_FUNC("nvnTextureViewSetFormat", nvn_texture_view_set_format) {
    uint32_t v = ARG(0), format = ARG(1);
    tally(FAM_TEXTURE);
    if (v == 0u || !guest_span(v, 0x10u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(v, LD32(v) | 4u);
    ST32(v + 0xCu, format);
    RET(0u);
}

HLE_FUNC("nvnTextureViewSetSwizzle", nvn_texture_view_set_swizzle) {
    uint32_t v = ARG(0), r = ARG(1), g = ARG(2), bl = ARG(3), a = STK(0);
    tally(FAM_TEXTURE);
    if (v == 0u || !guest_span(v, 0x14u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(v, LD32(v) | 8u);
    ST8(v + 0x10u, (uint8_t)r);
    ST8(v + 0x11u, (uint8_t)g);
    ST8(v + 0x12u, (uint8_t)bl);
    ST8(v + 0x13u, (uint8_t)a);
    RET(0u);
}

HLE_FUNC("nvnTextureViewSetDepthStencilMode", nvn_texture_view_set_depth_stencil_mode) {
    uint32_t v = ARG(0), mode = ARG(1);
    tally(FAM_TEXTURE);
    if (v == 0u || !guest_span(v, 0x18u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(v, LD32(v) | 16u);
    ST32(v + 0x14u, mode);
    RET(0u);
}

HLE_FUNC("nvnTextureViewSetTarget", nvn_texture_view_set_target) {
    uint32_t v = ARG(0), target = ARG(1);
    tally(FAM_TEXTURE);
    if (v == 0u || !guest_span(v, 0x1Cu, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(v, LD32(v) | 32u);
    ST32(v + 0x18u, target);
    RET(0u);
}

// The getters mirror the setters: they write the out-words and answer whether the bit is set
// (objects.c:393-401).
HLE_FUNC("nvnTextureViewGetLevels", nvn_texture_view_get_levels) {
    uint32_t v = ARG(0), o0 = ARG(1), o1 = ARG(2);
    uint32_t mask = 0u, l0 = 0u, l1 = 0u;
    tally(FAM_TEXTURE);
    if (v != 0u && guest_span(v, 0x8u, MHGU_AOT_PERM_R)) {
        mask = LD32(v);
        l0 = LD16(v + 4u);
        l1 = LD16(v + 6u);
    }
    if (guest_span(o0, 4u, MHGU_AOT_PERM_W) && guest_span(o1, 4u, MHGU_AOT_PERM_W)) {
        ST32(o0, l0);
        ST32(o1, l1);
    }
    RET(mask & 1u);
}

HLE_FUNC("nvnTextureViewGetLayers", nvn_texture_view_get_layers) {
    uint32_t v = ARG(0), o0 = ARG(1), o1 = ARG(2);
    uint32_t mask = 0u, l0 = 0u, l1 = 0u;
    tally(FAM_TEXTURE);
    if (v != 0u && guest_span(v, 0xCu, MHGU_AOT_PERM_R)) {
        mask = LD32(v);
        l0 = LD16(v + 8u);
        l1 = LD16(v + 10u);
    }
    if (guest_span(o0, 4u, MHGU_AOT_PERM_W) && guest_span(o1, 4u, MHGU_AOT_PERM_W)) {
        ST32(o0, l0);
        ST32(o1, l1);
    }
    RET(mask & 2u);
}

HLE_FUNC("nvnTextureViewGetFormat", nvn_texture_view_get_format) {
    uint32_t v = ARG(0), o0 = ARG(1);
    uint32_t mask = 0u, fmt = 0u;
    tally(FAM_TEXTURE);
    if (v != 0u && guest_span(v, 0x10u, MHGU_AOT_PERM_R)) {
        mask = LD32(v);
        fmt = LD32(v + 0xCu);
    }
    if (guest_span(o0, 4u, MHGU_AOT_PERM_W)) ST32(o0, fmt);
    RET(mask & 4u);
}

HLE_FUNC("nvnTextureViewGetSwizzle", nvn_texture_view_get_swizzle) {
    uint32_t v = ARG(0), o0 = ARG(1), o1 = ARG(2), o2 = ARG(3), o3 = STK(0);
    uint32_t mask = 0u, s[4] = {0u, 0u, 0u, 0u};
    tally(FAM_TEXTURE);
    if (v != 0u && guest_span(v, 0x14u, MHGU_AOT_PERM_R)) {
        mask = LD32(v);
        s[0] = LD8(v + 0x10u);
        s[1] = LD8(v + 0x11u);
        s[2] = LD8(v + 0x12u);
        s[3] = LD8(v + 0x13u);
    }
    if (guest_span(o0, 4u, MHGU_AOT_PERM_W) && guest_span(o1, 4u, MHGU_AOT_PERM_W) &&
        guest_span(o2, 4u, MHGU_AOT_PERM_W) && guest_span(o3, 4u, MHGU_AOT_PERM_W)) {
        ST32(o0, s[0]);
        ST32(o1, s[1]);
        ST32(o2, s[2]);
        ST32(o3, s[3]);
    }
    RET(mask & 8u);
}

HLE_FUNC("nvnTextureViewGetDepthStencilMode", nvn_texture_view_get_depth_stencil_mode) {
    uint32_t v = ARG(0), o0 = ARG(1);
    uint32_t mask = 0u, mode = 0u;
    tally(FAM_TEXTURE);
    if (v != 0u && guest_span(v, 0x18u, MHGU_AOT_PERM_R)) {
        mask = LD32(v);
        mode = LD32(v + 0x14u);
    }
    if (guest_span(o0, 4u, MHGU_AOT_PERM_W)) ST32(o0, mode);
    RET(mask & 16u);
}

HLE_FUNC("nvnTextureViewGetTarget", nvn_texture_view_get_target) {
    uint32_t v = ARG(0), o0 = ARG(1);
    uint32_t mask = 0u, target = 0u;
    tally(FAM_TEXTURE);
    if (v != 0u && guest_span(v, 0x1Cu, MHGU_AOT_PERM_R)) {
        mask = LD32(v);
        target = LD32(v + 0x18u);
    }
    if (guest_span(o0, 4u, MHGU_AOT_PERM_W)) ST32(o0, target);
    RET(mask & 32u);
}

// NVNboolean nvnTextureViewCompare: the reference compares the 0x1C-byte prefixes (objects.c:402).
HLE_FUNC("nvnTextureViewCompare", nvn_texture_view_compare) {
    uint32_t a = ARG(0), b = ARG(1);
    uint8_t wa[0x1C], wb[0x1C];
    tally(FAM_TEXTURE);
    if (!guest_span(a, 0x1Cu, MHGU_AOT_PERM_R) || !guest_span(b, 0x1Cu, MHGU_AOT_PERM_R) ||
        mhgu_aot_read(a, 0x1Cu, wa).status != MHGU_AOT_OK ||
        mhgu_aot_read(b, 0x1Cu, wb).status != MHGU_AOT_OK) {
        RET(0u);
        return;
    }
    RET(memcmp(wa, wb, 0x1C) == 0 ? 1u : 0u);
}

// ---- window ----------------------------------------------------------------------------------------------
// Window builder layout, from the reference: device@0 native@8 num@0x10 textures@0x18 interval@0x20 active@0x24.
HLE_FUNC("nvnWindowBuilderSetDefaults", nvn_window_builder_set_defaults) {
    uint32_t b = ARG(0);
    tally(FAM_WINDOW);
    guest_zero(b + 8u, 0x20u);
    ST32(b + 0x20u, 1u);  // present interval 1, the reference's default
    if (NVN_ONCE()) LOG("[nvn] nvnWindowBuilderSetDefaults(%08x): zeroed, present interval 1\n", (unsigned)b);
    RET(0u);
}

HLE_FUNC("nvnWindowBuilderSetDevice", nvn_window_builder_set_device) {
    uint32_t b = ARG(0), device = ARG(1);
    tally(FAM_WINDOW);
    if (!guest_span(b, 0x28u, MHGU_AOT_PERM_W)) { LOG("[nvn] nvnWindowBuilderSetDevice: invalid builder\n"); FATAL("nvnWindowBuilderSetDevice: invalid builder"); }
    ST32(b, device);
    ST32(b + 4u, 0u);  // builder device field is u64; low word is the 32-bit guest pointer
    if (NVN_ONCE()) LOG("[nvn] nvnWindowBuilderSetDevice(%08x, device %08x)\n", (unsigned)b, (unsigned)device);
    RET(0u);
}

HLE_FUNC("nvnWindowBuilderSetNativeWindow", nvn_window_builder_set_native_window) {
    uint32_t b = ARG(0), native = ARG(1);
    tally(FAM_WINDOW);
    if (!guest_span(b, 0x10u, MHGU_AOT_PERM_W)) { LOG("[nvn] nvnWindowBuilderSetNativeWindow: invalid builder\n"); FATAL("nvnWindowBuilderSetNativeWindow: invalid builder"); }
    ST32(b + 8u, native);
    ST32(b + 0x0Cu, 0u);  // the builder field is u64; its high word is a real zero, not a SceUID/pointer
    if (NVN_ONCE()) LOG("[nvn] nvnWindowBuilderSetNativeWindow(%08x, native %08x)\n", (unsigned)b, (unsigned)native);
    RET(0u);
}

HLE_FUNC("nvnWindowBuilderSetPresentInterval", nvn_window_builder_set_present_interval) {
    uint32_t b = ARG(0), interval = ARG(1);
    tally(FAM_WINDOW);
    if (!guest_span(b, 0x24u, MHGU_AOT_PERM_W)) { LOG("[nvn] nvnWindowBuilderSetPresentInterval: invalid builder\n"); FATAL("nvnWindowBuilderSetPresentInterval: invalid builder"); }
    ST32(b + 0x20u, interval);
    RET(0u);
}

HLE_FUNC("nvnWindowBuilderSetNumActiveTextures", nvn_window_builder_set_num_active_textures) {
    uint32_t b = ARG(0), active = ARG(1);
    tally(FAM_WINDOW);
    if (!guest_span(b, 0x28u, MHGU_AOT_PERM_W)) { LOG("[nvn] nvnWindowBuilderSetNumActiveTextures: invalid builder\n"); FATAL("nvnWindowBuilderSetNumActiveTextures: invalid builder"); }
    ST32(b + 0x24u, active);
    RET(0u);
}

HLE_FUNC("nvnWindowBuilderGetDevice", nvn_window_builder_get_device) {
    uint32_t b = ARG(0);
    if (!guest_span(b, 0x28u, MHGU_AOT_PERM_R)) { LOG("[nvn] nvnWindowBuilderGetDevice: invalid builder\n"); FATAL("nvnWindowBuilderGetDevice: invalid builder"); }
    RET(LD32(b));
}

HLE_FUNC("nvnWindowBuilderGetNativeWindow", nvn_window_builder_get_native_window) {
    uint32_t b = ARG(0);
    if (!guest_span(b, 0x28u, MHGU_AOT_PERM_R)) { LOG("[nvn] nvnWindowBuilderGetNativeWindow: invalid builder\n"); FATAL("nvnWindowBuilderGetNativeWindow: invalid builder"); }
    RET(LD32(b + 8u));
}

HLE_FUNC("nvnWindowBuilderGetNumTextures", nvn_window_builder_get_num_textures) {
    uint32_t b = ARG(0);
    if (!guest_span(b, 0x28u, MHGU_AOT_PERM_R)) { LOG("[nvn] nvnWindowBuilderGetNumTextures: invalid builder\n"); FATAL("nvnWindowBuilderGetNumTextures: invalid builder"); }
    RET(LD32(b + 0x10u));
}

HLE_FUNC("nvnWindowBuilderGetTexture", nvn_window_builder_get_texture) {
    uint32_t b = ARG(0), index = ARG(1), num, arr;
    if (!guest_span(b, 0x28u, MHGU_AOT_PERM_R)) { LOG("[nvn] nvnWindowBuilderGetTexture: invalid builder\n"); FATAL("nvnWindowBuilderGetTexture: invalid builder"); }
    num = LD32(b + 0x10u);
    arr = LD32(b + 0x18u);
    if (num > NVN_MAX_WINDOW_TEX || index >= num || arr == 0u ||
        !guest_span(arr, 4u * num, MHGU_AOT_PERM_R)) { RET(0u); return; }
    RET(LD32(arr + 4u * index));
}

HLE_FUNC("nvnWindowBuilderGetPresentInterval", nvn_window_builder_get_present_interval) {
    uint32_t b = ARG(0);
    if (!guest_span(b, 0x24u, MHGU_AOT_PERM_R)) { LOG("[nvn] nvnWindowBuilderGetPresentInterval: invalid builder\n"); FATAL("nvnWindowBuilderGetPresentInterval: invalid builder"); }
    RET(LD32(b + 0x20u));
}

HLE_FUNC("nvnWindowBuilderGetNumActiveTextures", nvn_window_builder_get_num_active_textures) {
    uint32_t b = ARG(0);
    if (!guest_span(b, 0x28u, MHGU_AOT_PERM_R)) { LOG("[nvn] nvnWindowBuilderGetNumActiveTextures: invalid builder\n"); FATAL("nvnWindowBuilderGetNumActiveTextures: invalid builder"); }
    RET(LD32(b + 0x24u));
}

// void nvnWindowBuilderSetNumBuffers(NVNwindowBuilder *, int): not in the reference; it writes the count field the
// reference keeps at num@0x10 (the same word nvnWindowBuilderSetTextures writes), so a builder that sets only the
// count still reports that count at Initialize.
HLE_FUNC("nvnWindowBuilderSetNumBuffers", nvn_window_builder_set_num_buffers) {
    uint32_t b = ARG(0), num = ARG(1);
    tally(FAM_WINDOW);
    ST32(b + 0x10u, num);
    if (NVN_ONCE()) LOG("[nvn] nvnWindowBuilderSetNumBuffers(%08x, %u)\n", (unsigned)b, (unsigned)num);
    RET(0u);
}

HLE_FUNC("nvnWindowBuilderSetTextures", nvn_window_builder_set_textures) {
    uint32_t b = ARG(0), num = ARG(1), textures = ARG(2);
    tally(FAM_WINDOW);
    if (!guest_span(b, 0x20u, MHGU_AOT_PERM_W)) { LOG("[nvn] nvnWindowBuilderSetTextures: invalid builder\n"); FATAL("nvnWindowBuilderSetTextures: invalid builder"); }
    ST32(b + 0x10u, num);
    ST32(b + 0x18u, textures);
    ST32(b + 0x1Cu, 0u);  // u64 field high word: a 32-bit guest pointer never extends upward
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowBuilderSetTextures(%08x, %u, %08x): the array holds 32-bit guest texture pointers\n",
            (unsigned)b, (unsigned)num, (unsigned)textures);
    RET(0u);
}

// void nvnWindowBuilderCreate(NVNwindowBuilder *): not in the reference (kept for the proc-address path).
HLE_FUNC("nvnWindowBuilderCreate", nvn_window_builder_create) {
    tally(FAM_WINDOW);
    if (NVN_ONCE()) LOG("[nvn] nvnWindowBuilderCreate(%08x): the builder's fields are already in guest memory\n",
                        (unsigned)ARG(0));
    RET(0u);
}

// Caller holds g_lock.  A window texture slot is an exact lifetime identity, not just a guest address: a
// finalized texture that reused the address must never become the original backbuffer.
static bool nvn_window_texture_locked(uint32_t guest_ptr, uint32_t *handle, uint64_t *id,
                                      uint32_t *format, uint32_t *width, uint32_t *height,
                                      uint32_t *depth, uint32_t *levels, uint32_t *samples) {
    NvnTexture *t;
    uint32_t h;

    if (guest_ptr == 0u || !guest_u32(guest_ptr, &h)) return false;
    t = tex_of(h);
    if (t == NULL || !t->used || t->guest != guest_ptr || !texture_parent_live_locked(t, NULL)) return false;
    if (t->format != 0x25u && t->format != 0x99u) return false;
    if (t->width == 0u || t->height == 0u || t->width > 4096u || t->height > 4096u) return false;
    if (t->depth != 1u || t->levels != 1u || t->samples > 1u) return false;
    *handle = t->handle;
    *id = t->id;
    *format = t->format;
    *width = t->width;
    *height = t->height;
    *depth = t->depth;
    *levels = t->levels;
    *samples = t->samples;
    return true;
}

// The one guest word a window publishes.  Handle publication and the zero clear are checked writes; a partial
// failure keeps the record and its identity instead of discarding a possibly published owner.
static mhgu_aot_result nvn_window_guest_word(uint32_t guest, uint32_t value) {
    mhgu_aot_result r;

    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        r.status = MHGU_AOT_ERR_PRECONDITION;
        r.platform_error = 0;
        r.bytes_completed = 0u;
        r.detail = 0u;
        return r;
    }
    return mhgu_aot_write(guest, 4u, &value);
}

// Caller holds g_lock and the submit mutex.  Only a record the Finalizer already marked pending_clear may be
// found by guest identity after a partial guest clear made the published handle unreadable; LIVE records are
// never resolved this way, so a newly published window cannot be deleted by a stale guest fallback.
static NvnWindow *nvn_window_pending_clear_locked(uint32_t guest) {
    for (uint32_t i = 0u; i < NVN_MAX_WINDOWS; i++)
        if (g_windows[i].used && g_windows[i].pending_clear && g_windows[i].guest == guest)
            return &g_windows[i];
    return NULL;
}

// NVNboolean nvnWindowInitialize(NVNwindow *, const NVNwindowBuilder *): the builder and its 32-bit guest
// texture-pointer array are fully validated before a record is claimed; nothing is published on failure.
HLE_FUNC("nvnWindowInitialize", nvn_window_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1);
    uint32_t num = 0u, active = 0u, arr = 0u, native = 0u, interval = 0u;
    uint32_t tg[NVN_MAX_WINDOW_TEX], th[NVN_MAX_WINDOW_TEX], tf[NVN_MAX_WINDOW_TEX];
    uint32_t tw[NVN_MAX_WINDOW_TEX], thh[NVN_MAX_WINDOW_TEX], td[NVN_MAX_WINDOW_TEX];
    uint32_t tl[NVN_MAX_WINDOW_TEX], ts[NVN_MAX_WINDOW_TEX];
    uint64_t ti[NVN_MAX_WINDOW_TEX];
    NvnWindow *w;
    uint32_t i, handle = 0u;
    uint64_t id = 0u;
    bool ok = true;
    mhgu_aot_result pub;

    tally(FAM_WINDOW);
    if (guest == 0u || builder == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(builder, 0x28u, MHGU_AOT_PERM_R)) {
        RET(0u); return;
    }
    num = LD32(builder + 0x10u);
    active = LD32(builder + 0x24u);
    arr = LD32(builder + 0x18u);
    native = LD32(builder + 8u);
    interval = LD32(builder + 0x20u);
    if (active == 0u) active = num;
    if (num == 0u || num > NVN_MAX_WINDOW_TEX || active == 0u || active > num ||
        arr == 0u || LD32(builder + 0x1Cu) != 0u || !guest_span(arr, 4u * num, MHGU_AOT_PERM_R)) {
        RET(0u); return;
    }

    nvn_queue_lock_submit();  // allocate -> fill -> publish -> guest clear is one serialized window lifetime
    nvn_table_enter();
    if (g_next_id == UINT64_MAX) ok = false;
    for (i = 0u; ok && i < num; i++) {
        if (!guest_u32(arr + 4u * i, &tg[i]) ||
            !nvn_window_texture_locked(tg[i], &th[i], &ti[i], &tf[i], &tw[i], &thh[i], &td[i], &tl[i], &ts[i]))
            ok = false;
    }
    for (i = 0u; ok && i < NVN_MAX_WINDOWS; i++)
        if (g_windows[i].used && g_windows[i].guest == guest) ok = false;
    nvn_table_leave();
    if (!ok) { nvn_queue_unlock_submit(); RET(0u); return; }

    w = win_new(guest);
    if (w == NULL) { nvn_queue_unlock_submit(); RET(0u); return; }

    nvn_table_enter();
    for (i = 0u; ok && i < num; i++) {
        NvnTexture *t = tex_of(th[i]);
        if (t == NULL || !t->used || t->guest != tg[i] || t->handle != th[i] || t->id != ti[i] ||
            !texture_parent_live_locked(t, NULL)) ok = false;
    }
    for (i = 0u; ok && i < NVN_MAX_WINDOWS; i++)
        if (&g_windows[i] != w && g_windows[i].used && g_windows[i].guest == guest) ok = false;
    if (!ok) {
        memset(w, 0, sizeof *w);
        nvn_table_leave();
        nvn_queue_unlock_submit();
        RET(0u); return;
    }
    w->num = num;
    w->active = active;
    w->interval = interval;
    w->native_window = native;
    for (i = 0u; i < num; i++) {
        w->textures[i] = tg[i];
        w->tex_handle[i] = th[i];
        w->tex_id[i] = ti[i];
        w->tex_format[i] = tf[i];
        w->tex_width[i] = tw[i];
        w->tex_height[i] = thh[i];
        w->tex_depth[i] = td[i];
        w->tex_levels[i] = tl[i];
        w->tex_samples[i] = ts[i];
        w->slot_state[i] = NVN_WINDOW_SLOT_FREE;
    }
    handle = w->handle;
    id = w->id;
    nvn_table_leave();

    pub = nvn_window_guest_word(guest, handle);
    if (pub.status != MHGU_AOT_OK || pub.bytes_completed != 4u) {
        mhgu_aot_result clear = nvn_window_guest_word(guest, 0u);
        bool cleared = clear.status == MHGU_AOT_OK && clear.bytes_completed == 4u;

        nvn_table_enter();
        if (!w->used || w->handle != handle || w->guest != guest) {
            nvn_table_leave();
            nvn_queue_unlock_submit();
            FATAL("nvnWindowInitialize: window record changed during publish");
            RET(0u); return;
        }
        if (cleared)
            memset(w, 0, sizeof *w);
        else
            w->pending_clear = true;
        nvn_table_leave();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnWindowInitialize(%08x): checked guest +0 publish failed status=%d platform=%d "
            "copied=%u; window %u id %llu %s\n", (unsigned)guest, (int)pub.status, pub.platform_error,
            (unsigned)pub.bytes_completed, (unsigned)handle, (unsigned long long)id,
            cleared ? "freed" : "retained pending_clear");
        FATAL("nvnWindowInitialize: checked guest +0 publish failed");
        RET(0u); return;
    }
    nvn_queue_unlock_submit();
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowInitialize(%08x): window %u (debug id %llu) %u texture(s), %u active, interval %u\n",
            (unsigned)guest, (unsigned)handle, (unsigned long long)id, (unsigned)num, (unsigned)active,
            (unsigned)interval);
    RET(1u);  // NVNboolean true
}

HLE_FUNC("nvnWindowSetNumActiveTextures", nvn_window_set_num_active_textures) {
    uint32_t guest = ARG(0), n = ARG(1), wh = 0u;
    NvnWindow *w;

    tally(FAM_WINDOW);
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = (guest != 0u && guest_u32(guest, &wh)) ? win_of(wh) : NULL;
    if (w == NULL || !w->used || w->guest != guest || w->pending_clear || n == 0u || n > w->num) {
        nvn_queue_unlock_table(); nvn_queue_unlock_submit();
        LOG("[nvn] nvnWindowSetNumActiveTextures(%08x, %u): invalid window/count; unsupported FATAL\n",
            (unsigned)guest, (unsigned)n);
        FATAL("nvnWindowSetNumActiveTextures: invalid count");
    }
    for (uint32_t i = 0u; i < w->num; i++)
        if (w->slot_state[i] != NVN_WINDOW_SLOT_FREE) {
            nvn_queue_unlock_table(); nvn_queue_unlock_submit();
            FATAL("nvnWindowSetNumActiveTextures: slot still owned");
        }
    w->active = n;
    nvn_queue_unlock_table(); nvn_queue_unlock_submit();
    RET(0u);
}

// NVNwindowAcquireTextureResult nvnWindowAcquireTexture(window, sync, int *out): only source result 0=SUCCESS.
// The real native event flag is set under the v179 event rules before the slot is committed ACQUIRED.
HLE_FUNC("nvnWindowAcquireTexture", nvn_window_acquire_texture) {
    uint32_t guest = ARG(0), sync = ARG(1), out = ARG(2);
    NvnWindow *w;
    NvnSync *s = NULL;
    SceUID uid = 0;
    uint32_t slot = 0u, i, shandle = 0u, revision = 0u, active;
    uint32_t owner = 0u;
    bool signal = false, exact = false;
    int rc = 0;

    tally(FAM_WINDOW);
    // The exact original call site is 0xa6a2c8 add r1,r4,#0x4700, 0xa6a2c0/0xa6a2cc
    // window=owner+0x4740, 0xa6a2c4/0xa6a2d4 out=owner+0x46fc and 0xa6a2e4 blx r3
    // (LR 0xa6a2e8).  Values are checked as complete u64 sums: the sync argument is the
    // nonzero owner+0x4700, not zero.  Only a checked derivation of the full tuple enables
    // the observation token; any other successful acquire below clears it instead.
    if (c->r[14] == NVN_TITLE_GUI_ACQUIRE_LR && guest > NVN_TITLE_GUI_WINDOW_OFF) {
        uint32_t candidate = guest - NVN_TITLE_GUI_WINDOW_OFF;
        if (candidate != 0u &&
            (uint64_t)candidate + (uint64_t)NVN_TITLE_GUI_WINDOW_OFF == (uint64_t)guest &&
            (uint64_t)candidate + (uint64_t)NVN_TITLE_GUI_SYNC_OFF == (uint64_t)sync &&
            (uint64_t)candidate + (uint64_t)NVN_TITLE_GUI_SLOT_OFF == (uint64_t)out) {
            owner = candidate;
            exact = true;
        }
    }
    if (guest == 0u || out == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R) ||
        !guest_span(out, 4u, MHGU_AOT_PERM_W) || (sync != 0u && !guest_span(sync, 4u, MHGU_AOT_PERM_R))) {
        LOG("[nvn] nvnWindowAcquireTexture(%08x,%08x,%08x): invalid guest span; unsupported FATAL\n",
            (unsigned)guest, (unsigned)sync, (unsigned)out);
        FATAL("nvnWindowAcquireTexture: invalid guest span");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = win_of(LD32(guest));
    if (w == NULL || !w->used || w->guest != guest || w->pending_clear || w->active == 0u ||
        w->active > w->num) goto fail;
    active = w->active;
    for (i = 0u; i < active; i++) {
        uint32_t candidate = (w->next + i) % active;
        if (candidate < w->num && w->slot_state[candidate] == NVN_WINDOW_SLOT_FREE) { slot = candidate; break; }
    }
    if (i == active) goto fail;
    if (sync != 0u) {
        s = sync_of(LD32(sync));
        if (s == NULL || !s->used || s->guest != sync || s->phase != NVN_SYNC_PHASE_LIVE || !s->published ||
            !s->event_owned || s->event_busy || s->pins == UINT32_MAX || s->signal_revision == UINT32_MAX)
            goto fail;
        shandle = s->handle;
        revision = s->signal_revision + 1u;
        if (revision == 0u) revision = 1u;
        s->pins++;
        s->event_busy = true;
        uid = s->event_uid;
        signal = true;
    }
    nvn_queue_unlock_table();
    if (signal) {
        rc = sceKernelClearEventFlag(uid, 0u);
        if (rc == 0) rc = sceKernelSetEventFlag(uid, 1u);
        nvn_queue_lock_table();
        if (!s->used || s->handle != shandle || s->guest != sync || s->phase != NVN_SYNC_PHASE_LIVE ||
            !s->event_owned || s->event_uid != uid || s->pins == 0u || rc != 0) {
            if (s->used && s->pins > 0u) { s->pins--; s->event_busy = false; }
            nvn_queue_unlock_table(); nvn_queue_unlock_submit();
            LOG("[nvn] nvnWindowAcquireTexture(%08x): native event set failed/changed rc=%d; no slot handed\n",
                (unsigned)guest, rc);
            FATAL("nvnWindowAcquireTexture: no real window availability event");
        }
    } else {
        nvn_queue_lock_table();
    }
    if (!w->used || w->handle == 0u || w->guest != guest || w->pending_clear ||
        w->slot_state[slot] != NVN_WINDOW_SLOT_FREE) {
        if (signal) { s->pins--; s->event_busy = false; }
        nvn_queue_unlock_table(); nvn_queue_unlock_submit();
        FATAL("nvnWindowAcquireTexture: window changed during event");
    }
    if (signal) {
        s->source_kind = w->ever_copy[slot] ? NVN_SYNC_SRC_WINDOW_COPY_FINISHED : NVN_SYNC_SRC_WINDOW_COPY_IDLE;
        s->proof_window_handle = w->handle;
        s->proof_window_guest = guest;
        s->proof_window_id = w->id;
        s->proof_texture_handle = w->tex_handle[slot];
        s->proof_texture_guest = w->textures[slot];
        s->proof_texture_id = w->tex_id[slot];
        s->proof_copy_seq = w->ever_copy[slot] ? w->last_copy_seq[slot] : 0u;
        s->proof_source_write_queue = w->last_source_write_queue[slot];
        s->proof_source_write_seq = w->last_source_write_seq[slot];
        s->proof_queue_handle = 0u;
        s->proof_queue_guest = 0u;
        s->proof_queue_id = 0u;
        s->proof_seq = 0u;
        s->signal_revision = revision;
        s->event_busy = false;
        s->pins--;
    }
    w->slot_state[slot] = NVN_WINDOW_SLOT_ACQUIRED;
    w->next = (slot + 1u) % active;
    ST32(out, slot);
    // Record the observation only while the capture observer is installed; an exact acquire
    // without it must not leave a token for a later installed draw to consume.
    if (exact && title_gui_capture_installed()) {
        if (g_window_acquire_seq == UINT64_MAX) {
            memset(&g_window_acquire, 0, sizeof g_window_acquire);
        } else {
            g_wa_token_set++;
            if (MHGU_VERBOSE_PROBES && (g_wa_token_set <= 8u || (g_wa_token_set & 63u) == 0u))
                LOG("[nvn-diag] window acquire exact-token #%u window %08x slot %u owner %08x "
                    "tex %08x thandle %08x tid %llu fmt %u %ux%u\n",
                    (unsigned)g_wa_token_set, (unsigned)guest, (unsigned)slot, (unsigned)owner,
                    (unsigned)w->textures[slot], (unsigned)w->tex_handle[slot],
                    (unsigned long long)w->tex_id[slot], (unsigned)w->tex_format[slot],
                    (unsigned)w->tex_width[slot], (unsigned)w->tex_height[slot]);
            g_window_acquire.token = ++g_window_acquire_seq;
            g_window_acquire.owner = owner;
            g_window_acquire.window_guest = guest;
            g_window_acquire.out_guest = out;
            g_window_acquire.window_handle = w->handle;
            g_window_acquire.window_id = w->id;
            g_window_acquire.slot = slot;
            g_window_acquire.texture_guest = w->textures[slot];
            g_window_acquire.texture_handle = w->tex_handle[slot];
            g_window_acquire.texture_id = w->tex_id[slot];
        }
    } else {
        g_wa_token_cleared++;
        if (MHGU_VERBOSE_PROBES && (g_wa_token_cleared <= 8u || (g_wa_token_cleared & 63u) == 0u))
            LOG("[nvn-diag] window acquire token cleared #%u exact %u installed %u window %08x "
                "slot %u tex %08x thandle %08x tid %llu fmt %u %ux%u\n",
                (unsigned)g_wa_token_cleared, (unsigned)exact,
                (unsigned)title_gui_capture_installed(), (unsigned)guest, (unsigned)slot,
                (unsigned)w->textures[slot], (unsigned)w->tex_handle[slot],
                (unsigned long long)w->tex_id[slot], (unsigned)w->tex_format[slot],
                (unsigned)w->tex_width[slot], (unsigned)w->tex_height[slot]);
        memset(&g_window_acquire, 0, sizeof g_window_acquire);
    }
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    RET(0u);  // NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS, the only source-backed result
    return;

fail:
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnWindowAcquireTexture(%08x,%08x,%08x): no free/valid slot; unsupported FATAL\n",
        (unsigned)guest, (unsigned)sync, (unsigned)out);
    FATAL("nvnWindowAcquireTexture: no source-backed free slot");
}

// nvnQueueAcquireTexture is void in the reference (no RET).  It hands the same free source slot but has no sync
// argument; r0 is left untouched, exactly as the source body leaves it.
HLE_FUNC("nvnQueueAcquireTexture", nvn_queue_acquire_texture) {
    uint32_t queue = ARG(0), window = ARG(1), out = ARG(2);
    NvnQueue *q;
    NvnWindow *w;
    uint32_t slot = 0u, i, active;

    tally(FAM_WINDOW);
    if (queue == 0u || window == 0u || out == 0u || !guest_span(queue, 4u, MHGU_AOT_PERM_R) ||
        !guest_span(window, 4u, MHGU_AOT_PERM_R) || !guest_span(out, 4u, MHGU_AOT_PERM_W)) {
        LOG("[nvn] nvnQueueAcquireTexture(%08x,%08x,%08x): invalid guest span; unsupported FATAL\n",
            (unsigned)queue, (unsigned)window, (unsigned)out);
        FATAL("nvnQueueAcquireTexture: invalid guest span");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(queue));
    w = win_of(LD32(window));
    if (q == NULL || q->guest != queue || q->phase != NVN_QUEUE_PHASE_LIVE ||
        w == NULL || !w->used || w->guest != window || w->pending_clear || w->active == 0u ||
        w->active > w->num) goto fail;
    active = w->active;
    for (i = 0u; i < active; i++) {
        uint32_t candidate = (w->next + i) % active;
        if (candidate < w->num && w->slot_state[candidate] == NVN_WINDOW_SLOT_FREE) { slot = candidate; break; }
    }
    if (i == active) goto fail;
    w->slot_state[slot] = NVN_WINDOW_SLOT_ACQUIRED;
    w->next = (slot + 1u) % active;
    ST32(out, slot);
    // nvnQueueAcquireTexture is not the exact original 0xa6a2e4 path; its successful handoff
    // invalidates any prior exact observation instead of leaving it stale.
    memset(&g_window_acquire, 0, sizeof g_window_acquire);
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    return;

fail:
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueueAcquireTexture(%08x,%08x,%08x): no free/valid slot; unsupported FATAL\n",
        (unsigned)queue, (unsigned)window, (unsigned)out);
    FATAL("nvnQueueAcquireTexture: no source-backed free slot");
}

// Reference nvnQueuePresentTexture is void.  This build has a null display backend: the acquired window slot is
// returned to FREE so the next Acquire succeeds, and the frame is counted.  Nothing is copied, latched or shown.
HLE_FUNC("nvnQueuePresentTexture", nvn_queue_present_texture) {
    uint32_t queue = ARG(0), window = ARG(1), index = ARG(2);
    NvnQueue *q;
    NvnWindow *w;
    uint32_t presented;
    // Round-5: the presented slot's texture identity, read inside the same lock section that
    // already validates it.  Observation only; nothing here changes the present decision.
    uint32_t tex_g = 0u, tex_h = 0u, tex_f = 0u, tex_w = 0u, tex_ht = 0u;
    uint64_t tex_i = 0u;

    tally(FAM_WINDOW);
    if (queue == 0u || window == 0u || !guest_span(queue, 4u, MHGU_AOT_PERM_R) ||
        !guest_span(window, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueuePresentTexture(%08x,%08x,%u): invalid guest span; unsupported FATAL\n",
            (unsigned)queue, (unsigned)window, (unsigned)index);
        FATAL("nvnQueuePresentTexture: invalid guest span");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(queue));
    w = win_of(LD32(window));
    if (q == NULL || q->guest != queue || q->phase != NVN_QUEUE_PHASE_LIVE ||
        w == NULL || !w->used || w->guest != window || w->pending_clear || index >= w->active ||
        index >= w->num || w->slot_state[index] != NVN_WINDOW_SLOT_ACQUIRED) goto fail;
    w->slot_state[index] = NVN_WINDOW_SLOT_FREE;
    if (g_window_acquire.token != 0u && g_window_acquire.window_guest == window &&
        g_window_acquire.slot == index)
        memset(&g_window_acquire, 0, sizeof g_window_acquire);
    // index < w->num and slot_state[index]==ACQUIRED were both checked above, so this read is in
    // bounds and the lock is still held; the fields are not modified by the slot_state write above.
    tex_g = w->textures[index];
    tex_h = w->tex_handle[index];
    tex_i = w->tex_id[index];
    tex_f = w->tex_format[index];
    tex_w = w->tex_width[index];
    tex_ht = w->tex_height[index];
    g_present_count++;
    presented = g_present_count;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    if (MHGU_VERBOSE_PROBES && (presented & 63u) == 0u)
        LOG("[nvn] nvnQueuePresentTexture: %u frame(s) presented (null backend: counted, not displayed)\n",
            (unsigned)presented);
    if (MHGU_VERBOSE_PROBES && nvn_diag_hit(&g_present_diag))
        LOG("[nvn-diag] present #%u queue %08x window %08x index %u tex %08x thandle %08x "
            "tid %llu fmt %u %ux%u\n",
            (unsigned)g_present_diag, (unsigned)queue, (unsigned)window, (unsigned)index,
            (unsigned)tex_g, (unsigned)tex_h, (unsigned long long)tex_i, (unsigned)tex_f,
            (unsigned)tex_w, (unsigned)tex_ht);
    return;

fail:
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueuePresentTexture(%08x,%08x,%u): invalid queue/window/slot; unsupported FATAL\n",
        (unsigned)queue, (unsigned)window, (unsigned)index);
    FATAL("nvnQueuePresentTexture: invalid present");
}

HLE_FUNC("nvnWindowPresentTexture", nvn_window_present_texture) {
    uint32_t guest = ARG(0), index = ARG(1);
    tally(FAM_WINDOW);
    LOG("[nvn] nvnWindowPresentTexture(%08x, slot %u): non-reference alias; unsupported FATAL\n",
        (unsigned)guest, (unsigned)index);
    FATAL("nvnWindowPresentTexture: non-reference alias");
}

// void nvnWindowSetCrop(window, int, int, int, int): the 5th integer is stack word 0.  The display policy
// accepts zero (full/no crop, port policy) or an exact full-source rect only; SetCrop itself only records.
HLE_FUNC("nvnWindowSetCrop", nvn_window_set_crop) {
    uint32_t guest = ARG(0), wh = 0u;
    int32_t crop[4];
    NvnWindow *w;

    tally(FAM_WINDOW);
    crop[0] = (int32_t)ARG(1);
    crop[1] = (int32_t)ARG(2);
    crop[2] = (int32_t)ARG(3);
    crop[3] = (int32_t)STK(0);
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = (guest != 0u && guest_u32(guest, &wh)) ? win_of(wh) : NULL;
    if (w == NULL || !w->used || w->guest != guest || w->pending_clear) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnWindowSetCrop(%08x): no live window; unsupported FATAL\n", (unsigned)guest);
        FATAL("nvnWindowSetCrop: invalid window");
        RET(0u); return;
    }
    w->crop[0] = crop[0];
    w->crop[1] = crop[1];
    w->crop[2] = crop[2];
    w->crop[3] = crop[3];
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowSetCrop(%08x, %d, %d, %d, %d): only zero/full-source crop is display-supported\n",
            (unsigned)guest, crop[0], crop[1], crop[2], crop[3]);
    RET(0u);
}

HLE_FUNC("nvnWindowGetCrop", nvn_window_get_crop) {
    uint32_t guest = ARG(0), out = ARG(1), wh = 0u;
    int32_t crop[4];
    NvnWindow *w;
    mhgu_aot_result wr;

    if (out == 0u || !guest_span(out, 16u, MHGU_AOT_PERM_W)) {
        LOG("[nvn] nvnWindowGetCrop: invalid output; unsupported FATAL\n");
        FATAL("nvnWindowGetCrop: invalid output");
        RET(0u); return;
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = (guest != 0u && guest_u32(guest, &wh)) ? win_of(wh) : NULL;
    if (w == NULL || !w->used || w->guest != guest || w->pending_clear) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnWindowGetCrop: invalid window; unsupported FATAL\n");
        FATAL("nvnWindowGetCrop: invalid window");
        RET(0u); return;
    }
    memcpy(crop, w->crop, sizeof crop);
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    wr = mhgu_aot_write(out, 16u, crop);
    if (wr.status != MHGU_AOT_OK || wr.bytes_completed != 16u) {
        LOG("[nvn] nvnWindowGetCrop: output write failed status=%d copied=%u; unsupported FATAL\n",
            (int)wr.status, (unsigned)wr.bytes_completed);
        FATAL("nvnWindowGetCrop: output write failed");
    }
    RET(0u);
}

HLE_FUNC("nvnWindowGetNativeWindow", nvn_window_get_native_window) {
    uint32_t guest = ARG(0), wh = 0u, value = 0u;
    NvnWindow *w;

    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = (guest != 0u && guest_u32(guest, &wh)) ? win_of(wh) : NULL;
    if (w != NULL && w->used && w->guest == guest && !w->pending_clear) value = w->native_window;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    RET(value);
}

HLE_FUNC("nvnWindowGetNumTextures", nvn_window_get_num_textures) {
    uint32_t guest = ARG(0), wh = 0u, value = 0u;
    NvnWindow *w;

    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = (guest != 0u && guest_u32(guest, &wh)) ? win_of(wh) : NULL;
    if (w != NULL && w->used && w->guest == guest && !w->pending_clear) value = w->num;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    RET(value);
}

HLE_FUNC("nvnWindowGetNumActiveTextures", nvn_window_get_num_active_textures) {
    uint32_t guest = ARG(0), wh = 0u, value = 0u;
    NvnWindow *w;

    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = (guest != 0u && guest_u32(guest, &wh)) ? win_of(wh) : NULL;
    if (w != NULL && w->used && w->guest == guest && !w->pending_clear) value = w->active;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    RET(value);
}

HLE_FUNC("nvnWindowGetPresentInterval", nvn_window_get_present_interval) {
    uint32_t guest = ARG(0), wh = 0u, value = 0u;
    NvnWindow *w;

    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = (guest != 0u && guest_u32(guest, &wh)) ? win_of(wh) : NULL;
    if (w != NULL && w->used && w->guest == guest && !w->pending_clear) value = (uint32_t)w->interval;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    RET(value);
}

HLE_FUNC("nvnWindowSetPresentInterval", nvn_window_set_present_interval) {
    uint32_t guest = ARG(0), interval = ARG(1), wh = 0u;
    NvnWindow *w;

    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    w = (guest != 0u && guest_u32(guest, &wh)) ? win_of(wh) : NULL;
    if (w == NULL || !w->used || w->guest != guest || w->pending_clear) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        RET(0u); return;
    }
    w->interval = (int32_t)interval;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    if (interval != 1u)
        LOG("[nvn] nvnWindowSetPresentInterval(%08x, %u): display supports interval 1 only\n",
            (unsigned)guest, (unsigned)interval);
    RET(0u);
}

HLE_FUNC("nvnWindowSetDebugLabel", nvn_window_set_debug_label) {
    tally(FAM_WINDOW);
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowSetDebugLabel(%08x): no-op, as in the reference\n", (unsigned)ARG(0));
    RET(0u);
}

HLE_FUNC("nvnWindowFinalize", nvn_window_finalize) {
    uint32_t guest = ARG(0), wh = 0u, handle = 0u;
    NvnWindow *w = NULL;
    uint32_t i;
    uint64_t id = 0u;
    mhgu_aot_result clear;

    tally(FAM_WINDOW);
    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    if (guest_u32(guest, &wh)) w = win_of(wh);
    if (w != NULL && (!w->used || w->guest != guest)) w = NULL;
    if (w == NULL) w = nvn_window_pending_clear_locked(guest);
    if (w == NULL) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        RET(0u); return;
    }
    for (i = 0u; i < w->num; i++)
        if (w->slot_state[i] != NVN_WINDOW_SLOT_FREE) {
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnWindowFinalize(%08x): slot %u still owned/pending; refusing to discard\n",
                (unsigned)guest, (unsigned)i);
            FATAL("nvnWindowFinalize: pending source slot");
            RET(0u); return;
        }
    w->pending_clear = true;  // private deletion intent; guest fallback may only find this state
    handle = w->handle;
    id = w->id;
    nvn_queue_unlock_table();
    clear = nvn_window_guest_word(guest, 0u);
    if (clear.status != MHGU_AOT_OK || clear.bytes_completed != 4u) {
        nvn_queue_lock_table();
        if (!w->used || w->handle != handle || w->guest != guest || !w->pending_clear) {
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            FATAL("nvnWindowFinalize: window record changed during guest clear");
            RET(0u); return;
        }
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnWindowFinalize(%08x): guest +0 clear failed status=%d platform=%d copied=%u; "
            "window %u (id %llu) retained pending_clear, guest object/root not reused\n", (unsigned)guest,
            (int)clear.status, clear.platform_error, (unsigned)clear.bytes_completed, (unsigned)handle,
            (unsigned long long)id);
        FATAL("nvnWindowFinalize: checked guest +0 clear failed");
        RET(0u); return;
    }
    nvn_queue_lock_table();
    if (!w->used || w->handle != handle || w->guest != guest || !w->pending_clear) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        FATAL("nvnWindowFinalize: window record changed before free");
        RET(0u); return;
    }
    memset(w, 0, sizeof *w);
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowFinalize(%08x): window %u (id %llu) released\n", (unsigned)guest,
            (unsigned)handle, (unsigned long long)id);
    RET(0u);
}

// ---- queue builder and lifecycle -------------------------------------------------------------------------
// The reference (objects.c:74-101) uses NVN(NULL sig) for every queue entry point, so every argument is a 32-bit
// guest value.  The 0x30-byte builder holds device@0, flags@8, cmd@0xC, compute@0x10, control@0x14, mem@0x18,
// memsize@0x20, flush@0x28 and priority@0x2C.  mem/device are guest VAs with a real zero high word; no host
// pointer is ever written to the guest.  flags is metadata only and is never interpreted as a hardware feature.
HLE_FUNC("nvnQueueBuilderSetDefaults", nvn_queue_builder_set_defaults) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0u, 0x30u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    guest_zero(b, 0x30u);
    ST32(b + 0x0Cu, 0x10000u);
    ST32(b + 0x10u, 0x40000u);
    ST32(b + 0x14u, 0x4000u);
    ST32(b + 0x28u, 0x8000u);
    ST32(b + 0x2Cu, 1u);
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderSetDevice", nvn_queue_builder_set_device) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0u, 8u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(b, ARG(1));
    ST32(b + 4u, 0u);
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderSetFlags", nvn_queue_builder_set_flags) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 8u, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(b + 8u, ARG(1));  // metadata only; no NVIDIA flag semantics are invented here
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderSetCommandMemorySize", nvn_queue_builder_set_command_memory_size) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x0Cu, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(b + 0x0Cu, ARG(1));
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderSetComputeMemorySize", nvn_queue_builder_set_compute_memory_size) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x10u, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(b + 0x10u, ARG(1));
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderSetControlMemorySize", nvn_queue_builder_set_control_memory_size) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x14u, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(b + 0x14u, ARG(1));
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderSetQueueMemory", nvn_queue_builder_set_queue_memory) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x18u, 16u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(b + 0x18u, ARG(1));
    ST32(b + 0x1Cu, 0u);
    ST32(b + 0x20u, ARG(2));
    ST32(b + 0x24u, 0u);
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderSetCommandFlushThreshold", nvn_queue_builder_set_command_flush_threshold) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x28u, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(b + 0x28u, ARG(1));
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderSetQueuePriority", nvn_queue_builder_set_queue_priority) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x2Cu, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(b + 0x2Cu, ARG(1));
    RET(0u);
}

HLE_FUNC("nvnQueueBuilderGetDevice", nvn_queue_builder_get_device) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0u, 8u, MHGU_AOT_PERM_R)) { RET(0u); return; }
    RET(LD32(b));  // the reference's 64-bit read is truncated by its RET; the high word is zero here
}

HLE_FUNC("nvnQueueBuilderGetFlags", nvn_queue_builder_get_flags) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 8u, 4u, MHGU_AOT_PERM_R)) { RET(0u); return; }
    RET(LD32(b + 8u));
}

HLE_FUNC("nvnQueueBuilderGetCommandMemorySize", nvn_queue_builder_get_command_memory_size) {
    uint32_t b = ARG(0), out = ARG(1);

    if (!nvn_queue_builder_span(b, 0x0Cu, 4u, MHGU_AOT_PERM_R) || out == 0u ||
        !guest_span(out, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(out, LD32(b + 0x0Cu));
    RET(1u);
}

HLE_FUNC("nvnQueueBuilderGetComputeMemorySize", nvn_queue_builder_get_compute_memory_size) {
    uint32_t b = ARG(0), out = ARG(1);

    if (!nvn_queue_builder_span(b, 0x10u, 4u, MHGU_AOT_PERM_R) || out == 0u ||
        !guest_span(out, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(out, LD32(b + 0x10u));
    RET(1u);
}

HLE_FUNC("nvnQueueBuilderGetControlMemorySize", nvn_queue_builder_get_control_memory_size) {
    uint32_t b = ARG(0), out = ARG(1);

    if (!nvn_queue_builder_span(b, 0x14u, 4u, MHGU_AOT_PERM_R) || out == 0u ||
        !guest_span(out, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(out, LD32(b + 0x14u));
    RET(1u);
}

HLE_FUNC("nvnQueueBuilderGetCommandFlushThreshold", nvn_queue_builder_get_command_flush_threshold) {
    uint32_t b = ARG(0), out = ARG(1);

    if (!nvn_queue_builder_span(b, 0x28u, 4u, MHGU_AOT_PERM_R) || out == 0u ||
        !guest_span(out, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(out, LD32(b + 0x28u));
    RET(1u);
}

HLE_FUNC("nvnQueueBuilderGetQueuePriority", nvn_queue_builder_get_queue_priority) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x2Cu, 4u, MHGU_AOT_PERM_R)) { RET(0u); return; }
    RET(LD32(b + 0x2Cu));
}

HLE_FUNC("nvnQueueBuilderGetMemorySize", nvn_queue_builder_get_memory_size) {
    RET(0x10000u);  // the reference's required-queue-memory constant; not a host budget or a guest allocation
}

HLE_FUNC("nvnQueueBuilderGetQueueMemorySize", nvn_queue_builder_get_queue_memory_size) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x20u, 8u, MHGU_AOT_PERM_R)) { RET(0u); return; }
    RET(LD32(b + 0x20u));  // reference RET truncates the 64-bit field; high word is always zero here
}

HLE_FUNC("nvnQueueBuilderGetMemory", nvn_queue_builder_get_memory) {
    uint32_t b = ARG(0);

    if (!nvn_queue_builder_span(b, 0x18u, 8u, MHGU_AOT_PERM_R)) { RET(0u); return; }
    RET(LD32(b + 0x18u));
}

// NVNboolean nvnQueueInitialize(NVNqueue *, const NVNqueueBuilder *).  A successful Initialize means the queue
// record exists and its opaque handle was written; there is no native GPU context to start in this build.  If the
// guest word cannot be written, the host record is retained in PUBLISH_PENDING for explicit retry/Finalize.
HLE_FUNC("nvnQueueInitialize", nvn_queue_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1);
    uint32_t device_guest, flags, cmd_size, compute_size, control_size;
    uint64_t queue_mem, queue_mem_size;
    uint32_t flush_threshold, priority;
    NvnQueue *q;
    uint64_t device_id = 0u;
    bool builder_matches;

    if (guest == 0u || builder == 0u) {
        LOG("[nvn] nvnQueueInitialize(%08x, %08x): null object or builder; answering false\n", (unsigned)guest,
            (unsigned)builder);
        RET(0u);
        return;
    }
    if (!guest_span(guest, 4u, MHGU_AOT_PERM_W) || !guest_span(builder, 0x30u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueInitialize(%08x, %08x): queue word or whole builder is not accessible; answering false\n",
            (unsigned)guest, (unsigned)builder);
        RET(0u);
        return;
    }
    if (LD32(builder + 4u) != 0u || LD32(builder + 0x1Cu) != 0u || LD32(builder + 0x24u) != 0u) {
        LOG("[nvn] nvnQueueInitialize(%08x): builder has a nonzero high word in device/memory; this port cannot "
            "represent a 64-bit guest address, answering false\n", (unsigned)guest);
        RET(0u);
        return;
    }
    device_guest = LD32(builder);
    flags = LD32(builder + 8u);
    cmd_size = LD32(builder + 0x0Cu);
    compute_size = LD32(builder + 0x10u);
    control_size = LD32(builder + 0x14u);
    queue_mem = LD32(builder + 0x18u);
    queue_mem_size = LD32(builder + 0x20u);
    flush_threshold = LD32(builder + 0x28u);
    priority = LD32(builder + 0x2Cu);

    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    if (device_guest != 0u) {
        NvnDevice *d;

        if (!guest_span(device_guest, 4u, MHGU_AOT_PERM_R)) {
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueInitialize(%08x): builder device %08x is not readable; answering false\n",
                (unsigned)guest, (unsigned)device_guest);
            RET(0u);
            return;
        }
        d = dev_of(LD32(device_guest));
        if (d == NULL || d->guest != device_guest) {
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueInitialize(%08x): builder device %08x is not a live device owner; answering false\n",
                (unsigned)guest, (unsigned)device_guest);
            RET(0u);
            return;
        }
        device_id = d->id;
    }
    q = queue_by_guest_locked(guest);
    if (q != NULL) {
        if (q->phase == NVN_QUEUE_PHASE_PUBLISH_PENDING) {
            uint32_t handle = q->handle;

            builder_matches = q->device_guest == device_guest && q->device_id == device_id &&
                              q->flags == flags && q->cmd_size == cmd_size &&
                              q->compute_size == compute_size && q->control_size == control_size &&
                              q->queue_mem == queue_mem && q->queue_mem_size == queue_mem_size &&
                              q->flush_threshold == flush_threshold && q->priority == priority;
            if (!builder_matches) {
                nvn_queue_unlock_table();
                nvn_queue_unlock_submit();
                LOG("[nvn] nvnQueueInitialize(%08x): retained PUBLISH_PENDING builder/device differs from the "
                    "reserved record; refusing reconfiguration, Finalize is required\n", (unsigned)guest);
                RET(0u);
                return;
            }
            nvn_queue_unlock_table();
            if (queue_publish(guest, handle)) {
                nvn_queue_lock_table();
                q->phase = NVN_QUEUE_PHASE_LIVE;
                q->published = true;
                nvn_queue_unlock_table();
                nvn_queue_unlock_submit();
                LOG("[nvn] nvnQueueInitialize(%08x): retained unpublished queue handle %u was published\n",
                    (unsigned)guest, (unsigned)handle);
                RET(1u);
                return;
            }
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueInitialize(%08x): retained queue handle still cannot be written to guest word; "
                "answering false\n", (unsigned)guest);
            RET(0u);
            return;
        }
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueInitialize(%08x): this guest already owns queue phase %u; Finalize it before a new "
            "Initialize; answering false\n", (unsigned)guest, (unsigned)q->phase);
        RET(0u);
        return;
    }
    q = queue_claim_locked(guest);
    if (q == NULL) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueInitialize(%08x): no free queue record or handle generation exhausted; answering false\n",
            (unsigned)guest);
        RET(0u);
        return;
    }
    q->device_guest = device_guest;
    q->device_id = device_id;
    q->flags = flags;
    q->cmd_size = cmd_size;
    q->compute_size = compute_size;
    q->control_size = control_size;
    q->queue_mem = queue_mem;
    q->queue_mem_size = queue_mem_size;
    q->flush_threshold = flush_threshold;
    q->priority = priority;
    q->phase = NVN_QUEUE_PHASE_PUBLISH_PENDING;
    nvn_queue_unlock_table();

    if (!queue_publish(guest, q->handle)) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueInitialize(%08x): guest handle write failed; retained host record phase=%u handle=%u "
            "for explicit Finalize retry\n", (unsigned)guest, (unsigned)NVN_QUEUE_PHASE_PUBLISH_PENDING,
            (unsigned)q->handle);
        RET(0u);
        return;
    }
    nvn_queue_lock_table();
    q->phase = NVN_QUEUE_PHASE_LIVE;
    q->published = true;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueueInitialize(%08x): queue %u (debug id %llu) live; device=%08x flags=%#x cmd=%u "
        "compute=%u control=%u mem=%08x size=%u flush=%u priority=%u; null submission backend, no Draw/Present "
        "work\n", (unsigned)guest, (unsigned)q->handle, (unsigned long long)q->id, (unsigned)device_guest,
        (unsigned)flags, (unsigned)cmd_size, (unsigned)compute_size, (unsigned)control_size, (unsigned)queue_mem,
        (unsigned)queue_mem_size, (unsigned)flush_threshold, (unsigned)priority);
    RET(1u);
}

// void nvnQueueSubmitCommands(NVNqueue *, int, const NVNcommandHandle *): the count and the whole 8-byte handle
// array are validated, then the submission is accepted.  This build has a null GPU backend: no command list is
// decoded, no GPU work is produced, and the submission is treated as an immediately completed empty one so the
// fence protocol can never wait on work that will not happen.
HLE_FUNC("nvnQueueSubmitCommands", nvn_queue_submit_commands) {
    uint32_t guest = ARG(0), handles_guest = ARG(2);
    int32_t count = (int32_t)ARG(1);
    NvnQueue *q;
    uint64_t bytes;

    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueSubmitCommands(%08x): no readable queue object; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueSubmitCommands: invalid queue object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(guest));
    if (q == NULL || q->guest != guest || q->phase != NVN_QUEUE_PHASE_LIVE) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): no live queue; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueSubmitCommands: queue is not live\n");
    }
    q->submit_count++;
    nvn_queue_unlock_table();

    if (count < 0) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): negative count %d; FATAL\n", (unsigned)guest, (int)count);
        FATAL("nvnQueueSubmitCommands: negative command count\n");
    }
    if (count == 0) {
        nvn_queue_unlock_submit();
        if (NVN_ONCE())
            LOG("[nvn] nvnQueueSubmitCommands(%08x): zero commands, nothing to accept\n", (unsigned)guest);
        RET(0u);
        return;
    }
    bytes = (uint64_t)(uint32_t)count * 8u;
    if (handles_guest == 0u || !guest_span(handles_guest, (uint32_t)bytes, MHGU_AOT_PERM_R)) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): count %d and handle array %08x/%llu are not a readable full "
            "submission; FATAL\n", (unsigned)guest, (int)count, (unsigned)handles_guest,
            (unsigned long long)bytes);
        FATAL("nvnQueueSubmitCommands: malformed handle array\n");
    }
    nvn_queue_lock_table();
    q->have_submission = true;
    q->last_submit_empty = true;  // null backend: accepted, but no GPU work was produced
    q->last_submit_ok = true;
    q->completed_valid = true;
    q->completed_seq = 0u;
    q->completed_count++;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    if (NVN_ONCE())
        LOG("[nvn] nvnQueueSubmitCommands(%08x): accepted %d command handle(s); null backend: no GPU work, "
            "fences are satisfied immediately\n", (unsigned)guest, (int)count);
    RET(0u);
}

// void nvnQueueFinalize(NVNqueue *): submitMutex pins the record against Submit; g_lock is only held for table
// lookups/updates.  Finalize clears the guest handle and frees the host record; a guest +0 clear failure keeps
// RELEASED_PENDING_CLEAR so a later Finalize can retry without consuming anything twice.
HLE_FUNC("nvnQueueFinalize", nvn_queue_finalize) {
    uint32_t guest = ARG(0), handle = 0u, qhandle;
    uint64_t qid;
    NvnQueue *q;

    if (guest == 0u) {
        LOG("[nvn] nvnQueueFinalize(NULL): no queue object; nothing to release\n");
        RET(0u);
        return;
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    if (guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        handle = LD32(guest);
        q = queue_of(handle);
        if (q != NULL && q->guest != guest) q = NULL;  // never finalize another guest's queue by a stale word
    } else {
        q = NULL;
    }
    if (q == NULL) {
        NvnQueue *candidate = queue_by_guest_locked(guest);

        // A guest association is only a cleanup path for an unpublished record or a released record
        // awaiting guest+0 clear.  A LIVE/published record must be named by its current handle.
        if (candidate != NULL && (!candidate->published ||
                                  candidate->phase == NVN_QUEUE_PHASE_RELEASED_PENDING_CLEAR))
            q = candidate;
    }
    if (q == NULL) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinalize(%08x): no queue record for this guest; nothing to release\n",
            (unsigned)guest);
        RET(0u);
        return;
    }
    qhandle = q->handle;
    qid = q->id;
    if (q->phase == NVN_QUEUE_PHASE_RELEASED_PENDING_CLEAR) {
        nvn_queue_unlock_table();
        if (queue_publish(guest, 0u)) {
            nvn_queue_lock_table();
            memset(q, 0, sizeof *q);
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueFinalize(%08x): retained released queue %u (id %llu) guest word cleared\n",
                (unsigned)guest, (unsigned)qhandle, (unsigned long long)qid);
        } else {
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueFinalize(%08x): released queue %u (id %llu) still cannot clear guest word; "
                "record retained\n", (unsigned)guest, (unsigned)qhandle, (unsigned long long)qid);
        }
        RET(0u);
        return;
    }
    if (q->phase == NVN_QUEUE_PHASE_RESERVED) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinalize(%08x): queue %u is still RESERVED; no handle to release\n",
            (unsigned)guest, (unsigned)qhandle);
        RET(0u);
        return;
    }
    if (!guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinalize(%08x): guest +0 is not writable; retaining queue %u\n", (unsigned)guest,
            (unsigned)qhandle);
        RET(0u);
        return;
    }
    q->phase = NVN_QUEUE_PHASE_RELEASED_PENDING_CLEAR;
    nvn_queue_unlock_table();
    if (!queue_publish(guest, 0u)) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinalize(%08x): queue %u guest +0 clear failed; record retained in "
            "RELEASED_PENDING_CLEAR\n", (unsigned)guest, (unsigned)qhandle);
        RET(0u);
        return;
    }
    nvn_queue_lock_table();
    memset(q, 0, sizeof *q);
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueueFinalize(%08x): queue %u (id %llu) finalized; guest +0 cleared\n", (unsigned)guest,
        (unsigned)qhandle, (unsigned long long)qid);
    RET(0u);
}

// void nvnQueueFlush(NVNqueue *): Submit accepts work synchronously under g_queue_submit_mutex and the null
// backend has nothing in flight, so Flush creates no fence, event or completion of its own.
HLE_FUNC("nvnQueueFlush", nvn_queue_flush) {
    uint32_t guest = ARG(0);
    NvnQueue *q;

    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueFlush(%08x): no readable queue object; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueFlush: invalid queue object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(guest));
    if (q == NULL || q->guest != guest || q->phase != NVN_QUEUE_PHASE_LIVE) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFlush(%08x): no live queue; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueFlush: queue is not live\n");
    }
    bool first = NVN_ONCE();  // serialize the flag under the existing lock, log outside it
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    if (first)
        LOG("[nvn] nvnQueueFlush(%08x): all submissions are accepted synchronously; no pending work\n",
            (unsigned)guest);
    RET(0u);
}

// void nvnQueueFinish(NVNqueue *): the null backend has no asynchronous work, so Finish has nothing to wait for
// and never fabricates a new fence or event.
HLE_FUNC("nvnQueueFinish", nvn_queue_finish) {
    uint32_t guest = ARG(0);
    NvnQueue *q;
    bool have;

    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueFinish(%08x): no readable queue object; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueFinish: invalid queue object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(guest));
    if (q == NULL || q->guest != guest || q->phase != NVN_QUEUE_PHASE_LIVE) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinish(%08x): no live queue; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueFinish: queue is not live\n");
    }
    have = q->have_submission;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    if (have)
        LOG("[nvn] nvnQueueFinish(%08x): accepted submissions are immediately complete in the null backend\n",
            (unsigned)guest);
    else
        LOG("[nvn] nvnQueueFinish(%08x): no GPU work to finish; no fence/event fabricated\n", (unsigned)guest);
    RET(0u);
}

// NVNerror nvnQueueGetError(NVNqueue *): a live queue in this null-backend build always answers the baseline 0
// (NONE): accepted submissions complete immediately and there is no pending GPU work to report.
// The queue counters and label the game resolves by name (objects.c:105-110): the three memory-usage
// counters answer 0 (the reference's own value; this port records no usage split), ResetMemoryUsageCounts
// and SetDebugLabel are the reference's no-ops.
HLE_FUNC("nvnQueueSetDebugLabel", nvn_queue_set_debug_label) {
    tally(FAM_CMDBUF);
    if (NVN_ONCE())
        LOG("[nvn] nvnQueueSetDebugLabel(%08x): no-op, as in the reference\n", (unsigned)ARG(0));
    RET(0u);
}

HLE_FUNC("nvnQueueGetTotalCommandMemoryUsed", nvn_queue_get_total_command_memory_used) {
    tally(FAM_CMDBUF);
    RET(0u);
}

HLE_FUNC("nvnQueueGetTotalControlMemoryUsed", nvn_queue_get_total_control_memory_used) {
    tally(FAM_CMDBUF);
    RET(0u);
}

HLE_FUNC("nvnQueueGetTotalComputeMemoryUsed", nvn_queue_get_total_compute_memory_used) {
    tally(FAM_CMDBUF);
    RET(0u);
}

HLE_FUNC("nvnQueueResetMemoryUsageCounts", nvn_queue_reset_memory_usage_counts) {
    tally(FAM_CMDBUF);
    RET(0u);
}

HLE_FUNC("nvnQueueGetError", nvn_queue_get_error) {
    uint32_t guest = ARG(0);
    NvnQueue *q;

    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueGetError(%08x): no readable queue object; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueGetError: invalid queue object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(guest));
    if (q == NULL || q->guest != guest || q->phase != NVN_QUEUE_PHASE_LIVE) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueGetError(%08x): no live queue; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueGetError: queue is not live\n");
    }
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    RET(0u);
}

// nvnQueueFenceSync(queue, sync, condition, flags): four 32-bit arguments. The original renderer at
// LR 0xdc05c4 uses ALL_GPU_COMMANDS_COMPLETE=0 / FLUSH_FOR_CPU=1; flags 0 is also supported. This NVN
// protocol queue has no GPU writer: its accepted CPU work is published before the real SceEventFlag is set.
// This QUEUE_IDLE proof is NOT completion of native GXM work; GUI/movie leases still require real Finish.
// See docs/formats/nvn-sync.md for the first-frame wait and the separate native-renderer lifetime.
HLE_FUNC("nvnQueueFenceSync", nvn_queue_fence_sync) {
    uint32_t qguest = ARG(0), sguest = ARG(1), condition = ARG(2), flags = ARG(3);
    uint32_t revision, shandle;
    uint32_t proof_qhandle = 0u, proof_qguest = 0u;
    uint64_t proof_qid = 0u;
    NvnQueue *q;
    NvnSync *s;
    SceUID uid = 0;
    int rc;

    tally(FAM_SYNC);
    if (condition != 0u || (flags & ~NVN_SYNC_FLAGS_FLUSH_FOR_CPU_BIT) != 0u) {
        LOG("[nvn] nvnQueueFenceSync(queue=%08x, sync=%08x, condition=%u, flags=%u): only condition 0/flags 0 "
            "or FLUSH_FOR_CPU=1 is supported; unsupported FATAL\n", (unsigned)qguest, (unsigned)sguest,
            (unsigned)condition, (unsigned)flags);
        FATAL("nvnQueueFenceSync: unsupported condition/flags\n");
    }
    if (qguest == 0u || sguest == 0u || !guest_span(qguest, 4u, MHGU_AOT_PERM_R) ||
        !guest_span(sguest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueFenceSync(%08x, %08x): queue/sync word is not readable; unsupported FATAL\n",
            (unsigned)qguest, (unsigned)sguest);
        FATAL("nvnQueueFenceSync: invalid queue/sync object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(qguest));
    s = sync_of(LD32(sguest));
    if (q == NULL || q->guest != qguest || q->phase != NVN_QUEUE_PHASE_LIVE ||
        s == NULL || s->guest != sguest || s->phase != NVN_SYNC_PHASE_LIVE || !s->published ||
        !s->event_owned || s->event_busy || s->pins == UINT32_MAX) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFenceSync(%08x, %08x): queue/sync is not live, owned or free of a native event "
            "operation; unsupported FATAL\n", (unsigned)qguest, (unsigned)sguest);
        FATAL("nvnQueueFenceSync: queue/sync not signalable\n");
    }
    proof_qhandle = q->handle;
    proof_qguest = q->guest;
    proof_qid = q->id;
    shandle = s->handle;
    revision = s->signal_revision;
    if (revision == UINT32_MAX) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFenceSync(%08x): sync %u revision exhaustion; refusing wrap\n", (unsigned)qguest,
            (unsigned)shandle);
        FATAL("nvnQueueFenceSync: sync signal revision exhausted\n");
    }
    revision++;
    if (revision == 0u) revision = 1u;
    s->pins++;
    s->event_busy = true;
    uid = s->event_uid;
    nvn_queue_unlock_table();
    // No NVN GPU writes exist to invalidate. Order the CPU-visible protocol state before publishing
    // a CPU-flush fence; this barrier neither submits GXM work nor claims a native GPU Finish.
    if ((flags & NVN_SYNC_FLAGS_FLUSH_FOR_CPU_BIT) != 0u) atomic_thread_fence(memory_order_seq_cst);
    // This event is private and only bit 1 is used; preserve-mask clear 0 is clear-all here.
    rc = sceKernelClearEventFlag(uid, 0u);
    if (rc == 0) rc = sceKernelSetEventFlag(uid, 1u);
    nvn_queue_lock_table();
    if (!s->used || s->handle != shandle || s->guest != sguest || s->phase != NVN_SYNC_PHASE_LIVE ||
        !s->event_owned || s->event_uid != uid || s->pins == 0u) {
        if (s->used && s->pins > 0u) {
            s->pins--;
            s->event_busy = false;
        }
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFenceSync(%08x): sync identity/lifetime changed during native set rc=%d; no proof "
            "committed\n", (unsigned)qguest, rc);
        FATAL("nvnQueueFenceSync: sync lifetime changed\n");
    }
    if (rc != 0) {
        s->pins--;
        s->event_busy = false;
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFenceSync(%08x): native event clear/set failed rc=%d; no proof committed\n",
            (unsigned)qguest, rc);
        FATAL("nvnQueueFenceSync: native event flag set failed\n");
    }
    s->source_kind = NVN_SYNC_SRC_QUEUE_IDLE;  // null backend: no GPU work, the queue is idle at once
    s->proof_queue_handle = proof_qhandle;
    s->proof_queue_guest = proof_qguest;
    s->proof_queue_id = proof_qid;
    s->proof_seq = 0u;
    s->signal_revision = revision;
    s->event_busy = false;
    s->pins--;
    bool first = NVN_ONCE();
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    if (first)
        LOG("[nvn] nvnQueueFenceSync(%08x, %08x): queue=%u/%08x id=%llu idle; revision=%u real event flag set "
            "(null backend satisfies the fence immediately)\n", (unsigned)qguest, (unsigned)sguest,
            (unsigned)proof_qhandle, (unsigned)proof_qguest, (unsigned long long)proof_qid, (unsigned)revision);
}

HLE_FUNC("nvnQueueWaitSync", nvn_queue_wait_sync) {
    uint32_t qguest = ARG(0), sguest = ARG(1), shandle, revision, source;
    NvnQueue *q;
    NvnSync *s;
    SceUID uid = 0;
    unsigned int bits = 0u;
    bool qsrc, wsrc;
    int rc;

    tally(FAM_SYNC);
    if (qguest == 0u || sguest == 0u || !guest_span(qguest, 4u, MHGU_AOT_PERM_R) ||
        !guest_span(sguest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueWaitSync(%08x, %08x): queue/sync word is not readable; unsupported FATAL\n",
            (unsigned)qguest, (unsigned)sguest);
        FATAL("nvnQueueWaitSync: invalid queue/sync object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(qguest));
    s = sync_of(LD32(sguest));
    qsrc = (s != NULL && (s->source_kind == NVN_SYNC_SRC_QUEUE_GPU || s->source_kind == NVN_SYNC_SRC_QUEUE_IDLE));
    wsrc = (s != NULL && (s->source_kind == NVN_SYNC_SRC_WINDOW_COPY_IDLE || s->source_kind == NVN_SYNC_SRC_WINDOW_COPY_FINISHED));
    if (q == NULL || q->guest != qguest || q->phase != NVN_QUEUE_PHASE_LIVE ||
        s == NULL || s->guest != sguest || s->phase != NVN_SYNC_PHASE_LIVE || !s->published ||
        !s->event_owned || s->event_busy || s->pins == UINT32_MAX || s->signal_revision == 0u ||
        (!qsrc && !wsrc) ||
        (qsrc && (s->proof_queue_handle == 0u || s->proof_queue_guest == 0u || s->proof_queue_id == 0u ||
                  (s->source_kind == NVN_SYNC_SRC_QUEUE_GPU && s->proof_seq == 0u))) ||
        (wsrc && (s->proof_window_handle == 0u || s->proof_window_guest == 0u || s->proof_window_id == 0u ||
                  s->proof_texture_handle == 0u || s->proof_texture_guest == 0u || s->proof_texture_id == 0u ||
                  (s->source_kind == NVN_SYNC_SRC_WINDOW_COPY_FINISHED && s->proof_copy_seq == 0u)))) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueWaitSync(%08x, %08x): no live signalled proof or native event is busy; unsupported "
            "FATAL (never a CPU wait under submit mutex)\n", (unsigned)qguest, (unsigned)sguest);
        FATAL("nvnQueueWaitSync: no real event proof\n");
    }
    shandle = s->handle;
    revision = s->signal_revision;
    source = s->source_kind;
    uid = s->event_uid;
    s->pins++;
    s->waits++;
    s->event_busy = true;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    rc = sceKernelPollEventFlag(uid, 1u, SCE_EVENT_WAITOR, &bits);
    nvn_queue_lock_table();
    if (!s->used || s->handle != shandle || s->guest != sguest || s->phase != NVN_SYNC_PHASE_LIVE ||
        !s->event_owned || s->event_uid != uid || s->signal_revision != revision ||
        s->source_kind != source || s->pins == 0u) {
        if (s->used && s->pins > 0u) {
            s->pins--;
            s->event_busy = false;
        }
        nvn_queue_unlock_table();
        LOG("[nvn] nvnQueueWaitSync(%08x): sync identity/lifetime changed during native poll rc=%d\n",
            (unsigned)qguest, rc);
        FATAL("nvnQueueWaitSync: sync lifetime changed\n");
    }
    s->pins--;
    s->event_busy = false;
    nvn_queue_unlock_table();
    if (rc != 0 || (bits & 1u) == 0u) {
        LOG("[nvn] nvnQueueWaitSync(%08x): native poll rc=%d bits=%#x; refusing a fake true\n",
            (unsigned)qguest, rc, bits);
        FATAL("nvnQueueWaitSync: real event flag bit not set\n");
    }
    RET(1u);  // reference QueueWaitSync true, now backed by the real event bit
}

// ---- sync -----------------------------------------------------------------------------------------------
static NvnSync *sync_new(uint32_t guest) {
    NvnSync *r = NULL;
    uint32_t gen;

    nvn_table_enter();
    for (uint32_t i = 0; i < NVN_MAX_SYNCS; i++)
        if (g_syncs[i].used && g_syncs[i].guest == guest) {
            nvn_table_leave();
            return NULL;
        }
    for (uint32_t i = 0; i < NVN_MAX_SYNCS; i++)
        if (!g_syncs[i].used) { r = &g_syncs[i]; break; }
    if (r == NULL) {
        nvn_table_leave();
        return NULL;
    }
    if (g_sync_generation == 0u || g_sync_generation > NVN_SYNC_GENERATION_MASK) {
        nvn_table_leave();
        FATAL("nvnSyncInitialize: sync handle generation exhausted; refusing to wrap or recycle\n");
    }
    gen = g_sync_generation++;
    memset(r, 0, sizeof *r);
    r->used = true;
    r->guest = guest;
    r->id = g_next_id++;
    r->generation = gen;
    r->handle = NVN_SYNC_HANDLE((uint32_t)(r - g_syncs), gen);
    r->phase = NVN_SYNC_PHASE_LIVE;
    r->pins = 1u;  // the initializer's pin: Finalize cannot free this unpublished record
    nvn_table_leave();
    return r;
}

static bool sync_publish(uint32_t guest, uint32_t handle) {
    return queue_publish(guest, handle);
}

HLE_FUNC("nvnSyncInitialize", nvn_sync_initialize) {
    uint32_t guest = ARG(0), handle;
    uint64_t id;
    NvnSync *s;
    SceUID uid;
    int rc;

    tally(FAM_SYNC);
    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        if (NVN_ONCE()) LOG("[nvn] nvnSyncInitialize(%08x): null or non-writable sync word; answering false\n",
                            (unsigned)guest);
        RET(0u);
        return;
    }
    s = sync_new(guest);
    if (s == NULL) {
        if (NVN_ONCE()) LOG("[nvn] nvnSyncInitialize(%08x): already live/pending or no free slot; answering "
                            "false\n", (unsigned)guest);
        RET(0u);
        return;
    }
    uid = sceKernelCreateEventFlag("nvn_sync", (int)SCE_EVENT_WAITMULTIPLE, 0, NULL);
    if (uid < 0) {
        LOG("[nvn] nvnSyncInitialize(%08x): SceEventFlag create failed rc=%d; answering false\n",
            (unsigned)guest, uid);
        nvn_queue_lock_table();
        memset(s, 0, sizeof *s);
        nvn_queue_unlock_table();
        RET(0u);
        return;
    }
    nvn_queue_lock_table();
    s->event_uid = uid;
    s->event_owned = true;
    s->published = true;
    handle = s->handle;
    id = s->id;
    nvn_queue_unlock_table();
    if (!sync_publish(guest, handle)) {
        bool cleared;

        rc = sceKernelDeleteEventFlag(uid);
        if (rc == 0) {
            cleared = sync_publish(guest, 0u);
            nvn_queue_lock_table();
            s->event_owned = false;
            s->published = false;
            s->phase = NVN_SYNC_PHASE_RELEASED_PENDING_GUEST_CLEAR;
            s->pins--;
            if (s->pins == 0u && cleared) memset(s, 0, sizeof *s);
            nvn_queue_unlock_table();
            LOG("[nvn] nvnSyncInitialize(%08x): handle write failed, event deleted, guest clear=%s; %s\n",
                (unsigned)guest, cleared ? "ok" : "failed", cleared ? "released" :
                "pending-clear record retained");
            RET(0u);
            return;
        }
        nvn_queue_lock_table();
        s->published = false;
        s->phase = NVN_SYNC_PHASE_DELETE_PENDING;
        s->pins--;
        nvn_queue_unlock_table();
        LOG("[nvn] nvnSyncInitialize(%08x): handle write failed and event delete failed rc=%d; record/UID "
            "retained DELETE_PENDING\n", (unsigned)guest, rc);
        RET(0u);
        return;
    }
    nvn_queue_lock_table();
    s->pins--;
    nvn_queue_unlock_table();
    if (NVN_ONCE())
        LOG("[nvn] nvnSyncInitialize(%08x): sync %u (debug id %llu), event flag %d owned, unsignalled\n",
            (unsigned)guest, (unsigned)handle, (unsigned long long)id, (int)uid);
    RET(1u);  // NVNboolean true
}

HLE_FUNC("nvnSyncFinalize", nvn_sync_finalize) {
    uint32_t guest = ARG(0), handle = 0u;
    uint64_t id = 0u;
    NvnSync *s = NULL;
    SceUID uid = 0;
    bool published = false, event_owned = false;
    int rc;

    tally(FAM_SYNC);
    if (guest == 0u) {
        LOG("[nvn] nvnSyncFinalize(NULL): no object to release; nothing to do\n");
        RET(0u);
        return;
    }
    nvn_queue_lock_table();
    if (guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        handle = LD32(guest);
        s = sync_of(handle);
        if (s != NULL && s->guest != guest) s = NULL;
    }
    if (s == NULL) {
        NvnSync *candidate = sync_by_guest_locked(guest);
        if (candidate != NULL && (!candidate->published ||
                                  candidate->phase == NVN_SYNC_PHASE_DELETE_PENDING ||
                                  candidate->phase == NVN_SYNC_PHASE_RELEASED_PENDING_GUEST_CLEAR))
            s = candidate;
    }
    if (s == NULL) {
        nvn_queue_unlock_table();
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnSyncFinalize(%08x): no live/pending sync record; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    handle = s->handle;
    id = s->id;
    if (s->pins > 0u) {
        uint32_t pins = s->pins;
        nvn_queue_unlock_table();
        LOG("[nvn] nvnSyncFinalize(%08x): sync %u has %u pinned native operation(s); refusing to delete or "
            "clear its guest handle\n", (unsigned)guest, (unsigned)handle, (unsigned)pins);
        RET(0u);
        return;
    }
    if (s->phase == NVN_SYNC_PHASE_DELETE_PENDING && !s->event_owned)
        s->phase = NVN_SYNC_PHASE_RELEASED_PENDING_GUEST_CLEAR;
    if (s->phase == NVN_SYNC_PHASE_RELEASED_PENDING_GUEST_CLEAR) {
        s->pins = 1u;
        nvn_queue_unlock_table();
        if (!sync_publish(guest, 0u)) {
            nvn_queue_lock_table();
            s->pins = 0u;
            nvn_queue_unlock_table();
            LOG("[nvn] nvnSyncFinalize(%08x): sync %u guest +0 clear still fails; pending-clear record retained "
                "and event flag is already gone\n", (unsigned)guest, (unsigned)handle);
            RET(0u);
            return;
        }
        nvn_queue_lock_table();
        memset(s, 0, sizeof *s);
        nvn_queue_unlock_table();
        LOG("[nvn] nvnSyncFinalize(%08x): sync %u (id %llu) released after pending guest clear\n",
            (unsigned)guest, (unsigned)handle, (unsigned long long)id);
        RET(0u);
        return;
    }
    if (s->phase != NVN_SYNC_PHASE_LIVE && s->phase != NVN_SYNC_PHASE_FINALIZING &&
        s->phase != NVN_SYNC_PHASE_DELETE_PENDING) {
        uint32_t phase = s->phase;
        nvn_queue_unlock_table();
        LOG("[nvn] nvnSyncFinalize(%08x): sync %u has unrecognized phase %u; refusing to consume a native "
            "root\n", (unsigned)guest, (unsigned)handle, (unsigned)phase);
        RET(0u);
        return;
    }
    s->phase = NVN_SYNC_PHASE_FINALIZING;
    s->pins = 1u;
    uid = s->event_uid;
    event_owned = s->event_owned;
    published = s->published;
    nvn_queue_unlock_table();
    if (event_owned) {
        rc = sceKernelDeleteEventFlag(uid);
        if (rc < 0) {
            nvn_queue_lock_table();
            s->phase = NVN_SYNC_PHASE_DELETE_PENDING;
            s->pins = 0u;
            nvn_queue_unlock_table();
            LOG("[nvn] nvnSyncFinalize(%08x): sync %u event delete failed rc=%d; SceUID and record retained "
                "for one explicit retry\n", (unsigned)guest, (unsigned)handle, rc);
            RET(0u);
            return;
        }
    }
    nvn_queue_lock_table();
    s->event_owned = false;
    if (!published) {
        memset(s, 0, sizeof *s);
        nvn_queue_unlock_table();
        LOG("[nvn] nvnSyncFinalize(%08x): unpublished sync %u (id %llu) released after event delete\n",
            (unsigned)guest, (unsigned)handle, (unsigned long long)id);
        RET(0u);
        return;
    }
    s->phase = NVN_SYNC_PHASE_RELEASED_PENDING_GUEST_CLEAR;
    nvn_queue_unlock_table();
    if (!sync_publish(guest, 0u)) {
        nvn_queue_lock_table();
        s->pins = 0u;
        nvn_queue_unlock_table();
        LOG("[nvn] nvnSyncFinalize(%08x): sync %u event deleted but guest +0 clear failed; pending-clear "
            "record retained, no second delete\n", (unsigned)guest, (unsigned)handle);
        RET(0u);
        return;
    }
    nvn_queue_lock_table();
    memset(s, 0, sizeof *s);
    nvn_queue_unlock_table();
    LOG("[nvn] nvnSyncFinalize(%08x): sync %u (id %llu) finalized; guest +0 cleared\n",
        (unsigned)guest, (unsigned)handle, (unsigned long long)id);
    RET(0u);
}

// void nvnSyncSetDebugLabel(NVNsync *): the reference is `(void)c` (objects.c:130).  The label pointer is not
// read and no name is stored, because this build keeps no debug name for any object.
HLE_FUNC("nvnSyncSetDebugLabel", nvn_sync_set_debug_label) {
    tally(FAM_SYNC);
    if (NVN_ONCE())
        LOG("[nvn] nvnSyncSetDebugLabel(%08x): reference no-op\n", (unsigned)ARG(0));
    RET(0u);
}

// NVNsyncWaitResult nvnSyncWait(NVNsync *, uint64_t): timeout is the AAPCS even/odd r2:r3 pair.
// A live initialized sync with no fence/acquire producer returns FAILED=3 immediately for every timeout,
// not success, a timeout, an infinite wait or FATAL. Original main 0xdc056c ignores this first-frame result.
// ALREADY_SIGNALED=0 still requires the existing live proof AND a successful native event-bit poll.
// Other unknown, busy or inconsistent states remain fail-closed; no completion is fabricated here.
HLE_FUNC("nvnSyncWait", nvn_sync_wait) {
    uint32_t guest = ARG(0), handle, revision, source;
    uint64_t timeout = ((uint64_t)ARG(3) << 32) | ARG(2);
    NvnSync *s;
    SceUID uid = 0;
    unsigned int bits = 0u;
    bool qsrc, wsrc;
    int rc;

    tally(FAM_SYNC);
    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnSyncWait(%08x, timeout %llu): sync word is not readable; unsupported FATAL\n",
            (unsigned)guest, (unsigned long long)timeout);
        FATAL("nvnSyncWait: invalid sync object\n");
    }
    nvn_queue_lock_table();
    handle = LD32(guest);
    s = sync_of(handle);
    if (s != NULL && s->guest == guest && s->phase == NVN_SYNC_PHASE_LIVE && s->published &&
        s->event_owned && !s->event_busy && s->pins != UINT32_MAX &&
        s->source_kind == NVN_SYNC_SRC_NONE && s->signal_revision == 0u) {
        bool note = s->waits < 8u;
        if (note) s->waits++;
        nvn_queue_unlock_table();
        if (note)
            LOG("[nvn] nvnSyncWait(%08x, timeout %llu): live sync %u never fenced; FAILED=3, "
                "no event signalled; caller=%08x\n", (unsigned)guest, (unsigned long long)timeout,
                (unsigned)handle, (unsigned)c->r[14]);
        RET(NVN_SYNC_WAIT_RESULT_FAILED);
        return;
    }
    qsrc = (s != NULL && (s->source_kind == NVN_SYNC_SRC_QUEUE_GPU || s->source_kind == NVN_SYNC_SRC_QUEUE_IDLE));
    wsrc = (s != NULL && (s->source_kind == NVN_SYNC_SRC_WINDOW_COPY_IDLE || s->source_kind == NVN_SYNC_SRC_WINDOW_COPY_FINISHED));
    if (s == NULL || s->guest != guest || s->phase != NVN_SYNC_PHASE_LIVE || !s->published ||
        !s->event_owned || s->event_busy || s->pins == UINT32_MAX || s->signal_revision == 0u ||
        (!qsrc && !wsrc) ||
        (qsrc && (s->proof_queue_handle == 0u || s->proof_queue_guest == 0u || s->proof_queue_id == 0u ||
                  (s->source_kind == NVN_SYNC_SRC_QUEUE_GPU && s->proof_seq == 0u))) ||
        (wsrc && (s->proof_window_handle == 0u || s->proof_window_guest == 0u || s->proof_window_id == 0u ||
                  s->proof_texture_handle == 0u || s->proof_texture_guest == 0u || s->proof_texture_id == 0u ||
                  (s->source_kind == NVN_SYNC_SRC_WINDOW_COPY_FINISHED && s->proof_copy_seq == 0u)))) {
        nvn_queue_unlock_table();
        LOG("[nvn] nvnSyncWait(%08x, timeout %llu): unsignalled/unknown source or native event busy; "
            "unsupported FATAL\n", (unsigned)guest, (unsigned long long)timeout);
        FATAL("nvnSyncWait: no real event proof\n");
    }
    revision = s->signal_revision;
    source = s->source_kind;
    uid = s->event_uid;
    s->pins++;
    s->waits++;
    s->event_busy = true;
    nvn_queue_unlock_table();
    rc = sceKernelPollEventFlag(uid, 1u, SCE_EVENT_WAITOR, &bits);
    nvn_queue_lock_table();
    if (!s->used || s->handle != handle || s->guest != guest || s->phase != NVN_SYNC_PHASE_LIVE ||
        !s->event_owned || s->event_uid != uid || s->signal_revision != revision ||
        s->source_kind != source || s->pins == 0u) {
        if (s->used && s->pins > 0u) {
            s->pins--;
            s->event_busy = false;
        }
        nvn_queue_unlock_table();
        LOG("[nvn] nvnSyncWait(%08x): sync identity/lifetime changed during native poll rc=%d\n",
            (unsigned)guest, rc);
        FATAL("nvnSyncWait: sync lifetime changed\n");
    }
    s->pins--;
    s->event_busy = false;
    nvn_queue_unlock_table();
    if (rc != 0 || (bits & 1u) == 0u) {
        LOG("[nvn] nvnSyncWait(%08x, timeout %llu): native poll rc=%d bits=%#x; refusing a fake "
            "ALREADY_SIGNALED\n", (unsigned)guest, (unsigned long long)timeout, rc, bits);
        FATAL("nvnSyncWait: real event flag bit not set\n");
    }
    RET(0u);  // NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED, the only source-backed result
}

// void nvnSyncIncrement(NVNsync *): not in the reference and no GPU/display proof exists.  It must not mark a
// sync signalled or count as completion; keep the symbol fail-closed so the shared RET0 stub cannot imply success.
HLE_FUNC("nvnSyncIncrement", nvn_sync_increment) {
    uint32_t guest = ARG(0);

    tally(FAM_SYNC);
    LOG("[nvn] nvnSyncIncrement(%08x): no source-backed GPU/display proof; unsupported FATAL\n",
        (unsigned)guest);
    FATAL("nvnSyncIncrement: refusing to fake completion\n");
}

// ---- events ---------------------------------------------------------------------------------------------
// These are the reference's "sync / event" family (objects.c:128-156), so they tally under FAM_SYNC: an event is
// a memory-resident signal, not a command-buffer object, and it takes part in no command recording.
//
// EventBuilder layout, from the reference: pool-object-pointer@0, memory offset@8, both u64.  Event layout:
// storage address@0, pool-object-pointer@8, memory offset@0x10, all three u64.  Every field here is written as two
// 32-bit stores -- the value in the low word and a real 0 in the high word -- because every address and size on
// this guest is 32 bits (the same reasoning nvnMemoryPoolBuilderSetStorage records); a u64 field whose high word
// was left at the guest's stale bytes would make the reference's u64 reads answer garbage.
//
// THE REFERENCE HAS NO EVENT RECORD TABLE, AND NEITHER DOES THIS PORT.  The signal value lives in the guest's own
// memory, at storage+offset, so nvnEventGetValue/nvnEventSignal are one checked guest access each.  An event
// therefore gets no host record, no handle and no write to its +0 word: the only guest bytes an event ever
// touches are the reference's own three fields.  No host pointer is written into guest memory either -- event+0 is
// a GUEST address (the pool's storage plus the builder's offset), exactly what the reference stores there.
// Because there is no record, there is nothing for nvnEventFinalize to release and no pending_clear case: the
// reference's Finalize is a no-op for the same reason.

// One u64 field of an event or event builder: two 32-bit stores, the high word written explicitly rather than
// trusted to whatever the guest's builder happened to hold.  The caller checked the span.
static void guest_st_u64(uint32_t addr, uint64_t v) {
    ST32(addr, (uint32_t)v);
    ST32(addr + 4u, (uint32_t)(v >> 32));
}

// Read one u64 field, refusing an unreadable span instead of faulting: the caller decides what an honest 0 is.
static bool guest_ld_u64(uint32_t addr, uint64_t *out) {
    if (!guest_span(addr, 8u, MHGU_AOT_PERM_R)) return false;
    *out = (uint64_t)LD32(addr + 4u) << 32 | (uint64_t)LD32(addr);
    return true;
}

// void nvnEventBuilderSetDefaults(NVNeventBuilder *): the reference clears both fields (objects.c:139).  A builder
// that is not a writable 0x10-byte span is a logged refusal with nothing written, not a bridge fault.
HLE_FUNC("nvnEventBuilderSetDefaults", nvn_event_builder_set_defaults) {
    uint32_t b = ARG(0);

    tally(FAM_SYNC);
    if (!guest_span(b, 0x10u, MHGU_AOT_PERM_W)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnEventBuilderSetDefaults(%08x): not a writable 0x10-byte builder; no field written\n",
                (unsigned)b);
        RET(0u);
        return;
    }
    guest_st_u64(b, 0u);        // +0: the NVNmemoryPool object pointer, cleared
    guest_st_u64(b + 8u, 0u);   // +8: the memory offset, cleared
    if (NVN_ONCE())
        LOG("[nvn] nvnEventBuilderSetDefaults(%08x): pool and offset cleared, both halves of each written\n",
            (unsigned)b);
    RET(0u);
}

// void nvnEventBuilderSetStorage(NVNeventBuilder *, NVNmemoryPool *, uint32_t memoryOffset): the reference stores
// the pool OBJECT pointer (ARG1) and the offset (ARG2) verbatim (objects.c:140).  Nothing is resolved here --
// EventInitialize is where the pool has to name a live record, so a wrong pool cannot be hidden in a builder.
HLE_FUNC("nvnEventBuilderSetStorage", nvn_event_builder_set_storage) {
    uint32_t b = ARG(0), pool = ARG(1), off = ARG(2);

    tally(FAM_SYNC);
    if (!guest_span(b, 0x10u, MHGU_AOT_PERM_W)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnEventBuilderSetStorage(%08x, %08x, %u): not a writable 0x10-byte builder; no field "
                "written\n", (unsigned)b, (unsigned)pool, (unsigned)off);
        RET(0u);
        return;
    }
    guest_st_u64(b, (uint64_t)pool);
    guest_st_u64(b + 8u, (uint64_t)off);
    if (NVN_ONCE())
        LOG("[nvn] nvnEventBuilderSetStorage(%08x, pool object %08x, offset %u): stored verbatim, resolved by "
            "nvnEventInitialize\n", (unsigned)b, (unsigned)pool, (unsigned)off);
    RET(0u);
}

// NVNboolean nvnEventInitialize(NVNevent *, const NVNeventBuilder *): the reference (objects.c:145-150) resolves
// the builder's pool object and writes storage+offset / pool / offset into the event, answering true.  The shared
// stub answered 0, which the title read as "event creation failed"; that unknown is what this entry point clears.
// Everything that cannot be proven answers an honest false and writes NO event field: the event must be a writable
// 0x18-byte object and the builder a readable 0x10 bytes; the builder's pool word must name a guest object whose
// +0 handle resolves to a live memory pool whose guest identity matches; and that pool's storage+offset must be a
// real range inside the guest limit (all arithmetic in 64 bits).  No address is invented for a failed call.
HLE_FUNC("nvnEventInitialize", nvn_event_initialize) {
    uint32_t ev = ARG(0), builder = ARG(1), handle = 0u;
    uint64_t pool_guest = 0u, offset = 0u, address = 0u;
    const char *why = NULL;
    bool ok = false;

    tally(FAM_SYNC);
    if (!guest_span(ev, 0x18u, MHGU_AOT_PERM_W)) {
        why = "the event is not a writable 0x18-byte object";
    } else if (!guest_span(builder, 0x10u, MHGU_AOT_PERM_R)) {
        why = "the builder is not a readable 0x10-byte object";
    } else if (!guest_ld_u64(builder, &pool_guest) || pool_guest > (uint64_t)UINT32_MAX) {
        why = "the builder's pool field is not a guest object address";
    } else if (!guest_ld_u64(builder + 8u, &offset)) {
        why = "the builder's offset field is unreadable";
    } else if (!guest_u32((uint32_t)pool_guest, &handle) || handle == 0u) {
        why = "the builder's pool object has no readable +0 handle";
    } else {
        NvnPool *p;
        nvn_table_enter();   // the identity check and the three writes are one step: no pool can be
        p = pool_of(handle);           // finalized between proving it and naming its storage
        if (p == NULL || !p->used || p->guest != (uint32_t)pool_guest) {
            why = "the builder's pool is not a live memory pool of that guest identity";
        } else if (p->storage == 0u || p->size == 0u) {
            why = "that memory pool has no storage or no size";
        } else if (offset >= (uint64_t)p->size) {
            why = "the offset is outside that memory pool";
        } else if (p->storage > (uint64_t)UINT32_MAX || p->storage + offset < p->storage ||
                   p->storage + offset > MHGU_AOT_GUEST_LIMIT) {
            why = "storage+offset overflows or leaves the guest range";
        } else {
            address = p->storage + offset;   // the value's address: GPU address == guest address, as everywhere
            guest_st_u64(ev, address);
            guest_st_u64(ev + 8u, pool_guest);
            guest_st_u64(ev + 0x10u, offset);
            ok = true;
        }
        nvn_table_leave();
    }
    if (ok) {
        if (NVN_ONCE())
            LOG("[nvn] nvnEventInitialize(%08x, builder %08x): value at %08x (pool object %08x handle %u + offset "
                "%llu); answering true\n", (unsigned)ev, (unsigned)builder, (unsigned)address,
                (unsigned)pool_guest, (unsigned)handle, (unsigned long long)offset);
        RET(1u);  // NVNboolean true, with the event's three reference fields written
        return;
    }
    if (spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnEventInitialize(%08x, builder %08x): %s; answering false and writing no event field\n",
            (unsigned)ev, (unsigned)builder, why);
    RET(0u);
}

// void nvnEventFinalize(NVNevent *): the reference is `(void)c` (objects.c:152) -- the value lives in the guest's
// memory and there is no record to release, so nothing is cleared here either (clearing event+0 would be inventing
// a rule the reference does not have).
HLE_FUNC("nvnEventFinalize", nvn_event_finalize) {
    tally(FAM_SYNC);
    if (NVN_ONCE())
        LOG("[nvn] nvnEventFinalize(%08x): reference no-op, the value lives in guest memory\n", (unsigned)ARG(0));
    RET(0u);
}

// uint32_t nvnEventGetValue(const NVNevent *): the reference reads the 4 bytes at the event's own storage address
// (objects.c:153).  An unusable address answers 0 with a bounded reason line -- never a FATAL and never a poisoned
// recording (this is not a nvnCommandBuffer name, so it takes part in no command recording at all).
HLE_FUNC("nvnEventGetValue", nvn_event_get_value) {
    uint32_t ev = ARG(0), v = 0u;
    uint64_t addr = 0u;
    const char *why = NULL;

    tally(FAM_SYNC);
    if (!guest_ld_u64(ev, &addr)) {
        why = "event +0 is not a readable u64";
    } else if (addr == 0u || addr > (uint64_t)UINT32_MAX) {
        why = "the event's storage address is outside the 32-bit guest range";
    } else if (!guest_span((uint32_t)addr, 4u, MHGU_AOT_PERM_R)) {
        why = "the value's 4 bytes are not readable";
    } else {
        v = LD32((uint32_t)addr);
    }
    if (why != NULL && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnEventGetValue(%08x): %s; answering 0\n", (unsigned)ev, why);
    RET(v);
}

// void nvnEventSignal(NVNevent *, uint32_t handle, uint32_t value): the reference stores ARG2 at the event's
// storage address and never uses ARG1 (objects.c:154).  Same refusal rule as GetValue: a bounded log, no write,
// no FATAL, no poisoning -- an event signal is a store to guest memory, nothing more.
HLE_FUNC("nvnEventSignal", nvn_event_signal) {
    uint32_t ev = ARG(0), value = ARG(2);
    uint64_t addr = 0u;
    const char *why = NULL;

    tally(FAM_SYNC);
    if (!guest_ld_u64(ev, &addr)) {
        why = "event +0 is not a readable u64";
    } else if (addr == 0u || addr > (uint64_t)UINT32_MAX) {
        why = "the event's storage address is outside the 32-bit guest range";
    } else if (!guest_span((uint32_t)addr, 4u, MHGU_AOT_PERM_W)) {
        why = "the value's 4 bytes are not writable";
    } else {
        ST32((uint32_t)addr, value);
    }
    if (why != NULL && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnEventSignal(%08x, handle %u, value %u): %s; nothing written\n", (unsigned)ev,
            (unsigned)ARG(1), (unsigned)value, why);
    if (why == NULL && NVN_ONCE())
        LOG("[nvn] nvnEventSignal(%08x, handle %u, value %u) -> %08x: reference store\n", (unsigned)ev,
            (unsigned)ARG(1), (unsigned)value, (unsigned)addr);
    RET(0u);
}

// ---- command buffer protocol state ----------------------------------------------------------------------
// This build keeps command-buffer identity and accounting only.  BeginRecording/EndRecording expose a
// non-zero opaque command handle so the submit protocol stays well formed, but no command record is ever
// encoded into the guest's command memory and the memory callback is never invoked.
static uint32_t g_cmd_handle_seq;  // nonzero opaque command-handle tokens; guarded by g_lock

static NvnCmdBuf *cmd_live_locked(uint32_t handle, uint32_t guest) {
    NvnCmdBuf *cb = cmd_of(handle);
    if (cb == NULL || !cb->used || cb->guest != guest || cb->finalize_pending) return NULL;
    return cb;
}

// A sampler pool identity is usable only while its parent memory pool is the same live lifetime
// recorded at Initialize.  Called with g_lock held; reads host fields only, never guest memory.
static bool sampler_pool_parent_live_locked(const NvnSamplerPool *sp) {
    NvnPool *parent;

    if (sp == NULL || !sp->used || sp->generation == 0u) return false;
    if (sp->parent_memory_pool_handle == 0u || sp->parent_memory_pool_guest == 0u) return false;
    if (sp->count == 0u || sp->count > NVN_SAMPLERPOOL_MAX_COUNT) return false;
    parent = pool_of(sp->parent_memory_pool_handle);
    if (parent == NULL || !parent->used || parent->guest != sp->parent_memory_pool_guest ||
        parent->id != sp->parent_memory_pool_id)
        return false;
    if (parent->storage == 0u || parent->size == 0u || sp->offset >= parent->size) return false;
    if ((uint64_t)sp->count * 32u > (uint64_t)parent->size - (uint64_t)sp->offset) return false;
    if ((uint64_t)parent->storage + (uint64_t)sp->offset != sp->descriptor_va) return false;
    return true;
}

static void cmd_sampler_clear_locked(NvnCmdBuf *cb) {
    cb->title_pool_handle = 0u;
    cb->title_pool_generation = 0u;
    cb->sampler_pool_valid = 0u;
    cb->sampler_pool_guest = 0u;
    cb->sampler_pool_handle = 0u;
    cb->sampler_pool_generation = 0u;
    cb->sampler_pool_id = 0u;
    cb->samplerreg_index = 0u;
    cb->samplerreg_revision = 0u;
    cb->frag_sampler_valid = 0u;
    cb->frag_sampler_handle = 0u;
}

// A recording's render-target observation belongs to that recording only: BeginRecording, any
// later SetRenderTargets and a nonempty Call/Copy all clear it so a prior draw's targets cannot
// be attributed to a later draw.  Host-only; caller holds g_lock.
static void nvn_title_gui_rt_clear_locked(NvnCmdBuf *cb) {
    if (cb != NULL) memset(&cb->rt, 0, sizeof cb->rt);
}

// The fixed-function receipt belongs to one recording exactly like the RT receipt: an accepted
// BeginRecording and a nonempty Call/Copy clear every value, so a bind from a previous recording
// can never be attributed to a later draw.  Host-only; caller holds g_lock.  A zero valid flag is
// "not bound", not an NVN default.
static void nvn_title_gui_fixed_clear_locked(NvnCmdBuf *cb) {
    if (cb != NULL) memset(&cb->fixed, 0, sizeof cb->fixed);
}

// Cache at most one live registration for the handle/pool already observed.  This is a bounded
// search on bind/pool change only; the draw revalidates the cached index, key, revision and
// lifetime instead of scanning the 4096-entry table per draw.  Called with g_lock held.
static void cmd_sampler_cache_locked(NvnCmdBuf *cb) {
    uint32_t id;

    cb->samplerreg_index = 0u;
    cb->samplerreg_revision = 0u;
    if (!cb->sampler_pool_valid || !cb->frag_sampler_valid) return;
    if (cb->frag_sampler_handle > 0xFFFFFFFFull) return;
    id = (uint32_t)((cb->frag_sampler_handle >> 20) & 0xFFFu);
    for (uint32_t i = 0u; i < NVN_MAX_SAMPLERREGS; i++) {
        const NvnSamplerRegistration *r = &g_samplerregs[i];
        if (r->used && r->pool_handle == cb->sampler_pool_handle && r->id == (int32_t)id) {
            cb->samplerreg_index = i + 1u;
            cb->samplerreg_revision = r->entry_revision;
            return;
        }
    }
}

static void cmd_sampler_bind_handle_locked(NvnCmdBuf *cb, uint64_t handle) {
    cb->frag_sampler_valid = 1u;
    cb->frag_sampler_handle = handle;
    cmd_sampler_cache_locked(cb);
}

static void cmd_sampler_bind_pool_locked(NvnCmdBuf *cb, uint32_t pool_guest, uint32_t pool_handle,
                                         bool readable) {
    NvnSamplerPool *sp;

    cb->sampler_pool_valid = 0u;
    cb->sampler_pool_guest = 0u;
    cb->sampler_pool_handle = 0u;
    cb->sampler_pool_generation = 0u;
    cb->sampler_pool_id = 0u;
    cb->samplerreg_index = 0u;
    cb->samplerreg_revision = 0u;
    if (pool_guest == 0u || !readable) return;
    sp = samplerpool_of(pool_handle);
    if (sp == NULL || sp->guest != pool_guest || !sampler_pool_parent_live_locked(sp)) return;
    cb->sampler_pool_valid = 1u;
    cb->sampler_pool_guest = sp->guest;
    cb->sampler_pool_handle = sp->handle;
    cb->sampler_pool_generation = sp->generation;
    cb->sampler_pool_id = sp->id;
    cmd_sampler_cache_locked(cb);
}

// ---- source fixed-function state objects (reference objects.c:683-805) --------------------------------
// These objects live in the guest's own blob; every access is a full checked span read/write.  SetDefaults writes
// the reference's exact packed defaults, and every setter is a read-modify-write of the source byte offsets.  No
// enum value is interpreted, no private SDK layout is assumed, and no host pointer is stored in guest memory.
static bool source_state_read(uint32_t guest, void *out, uint32_t bytes) {
    if (guest == 0u || bytes == 0u || !guest_span(guest, bytes, MHGU_AOT_PERM_R)) return false;
    return mhgu_aot_read(guest, bytes, out).status == MHGU_AOT_OK;
}

static bool source_state_write(uint32_t guest, const void *in, uint32_t bytes) {
    if (guest == 0u || bytes == 0u || !guest_span(guest, bytes, MHGU_AOT_PERM_W)) return false;
    return mhgu_aot_write(guest, bytes, in).status == MHGU_AOT_OK;
}

HLE_FUNC("nvnBlendStateSetDefaults", nvn_blend_state_set_defaults) {
    uint8_t b[8] = {0u, 2u, 1u, 2u, 1u, 1u, 1u, 0u};
    (void)source_state_write(ARG(0), b, 8u);
    RET(0u);
}

HLE_FUNC("nvnBlendStateSetBlendTarget", nvn_blend_state_set_blend_target) {
    uint8_t b[8];
    uint32_t g = ARG(0);
    if (!source_state_read(g, b, 8u)) { RET(0u); return; }
    b[0] = (uint8_t)ARG(1);
    (void)source_state_write(g, b, 8u);
    RET(0u);
}

HLE_FUNC("nvnBlendStateSetBlendFunc", nvn_blend_state_set_blend_func) {
    uint8_t b[8];
    uint32_t g = ARG(0);
    if (!source_state_read(g, b, 8u)) { RET(0u); return; }
    b[1] = (uint8_t)ARG(1);
    b[2] = (uint8_t)ARG(2);
    b[3] = (uint8_t)ARG(3);
    b[4] = (uint8_t)STK(0);
    (void)source_state_write(g, b, 8u);
    RET(0u);
}

HLE_FUNC("nvnBlendStateSetBlendEquation", nvn_blend_state_set_blend_equation) {
    uint8_t b[8];
    uint32_t g = ARG(0);
    if (!source_state_read(g, b, 8u)) { RET(0u); return; }
    b[5] = (uint8_t)ARG(1);
    b[6] = (uint8_t)ARG(2);
    (void)source_state_write(g, b, 8u);
    RET(0u);
}

HLE_FUNC("nvnBlendStateSetAdvancedMode", nvn_blend_state_set_advanced_mode) {
    uint8_t b[8];
    uint32_t g = ARG(0);
    if (!source_state_read(g, b, 8u)) { RET(0u); return; }
    b[7] = (uint8_t)ARG(1);
    (void)source_state_write(g, b, 8u);
    RET(0u);
}

HLE_FUNC("nvnBlendStateSetAdvancedOverlap", nvn_blend_state_set_advanced_overlap) { RET(0u); }
HLE_FUNC("nvnBlendStateSetAdvancedPremultipliedSrc", nvn_blend_state_set_advanced_premultiplied_src) { RET(0u); }
HLE_FUNC("nvnBlendStateSetAdvancedNormalizedDst", nvn_blend_state_set_advanced_normalized_dst) { RET(0u); }

HLE_FUNC("nvnBlendStateGetBlendTarget", nvn_blend_state_get_blend_target) {
    uint8_t b[8];
    if (!source_state_read(ARG(0), b, 8u)) { RET(0u); return; }
    RET(b[0]);
}

HLE_FUNC("nvnBlendStateGetBlendFunc", nvn_blend_state_get_blend_func) {
    uint8_t b[8];
    uint32_t g = ARG(0), out_src = ARG(1), out_dst = ARG(2), out_srca = ARG(3), out_dsta = STK(0);
    if (!source_state_read(g, b, 8u) || !guest_span(out_src, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(out_dst, 4u, MHGU_AOT_PERM_W) || !guest_span(out_srca, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(out_dsta, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(out_src, b[1]);
    ST32(out_dst, b[2]);
    ST32(out_srca, b[3]);
    ST32(out_dsta, b[4]);
    RET(0u);
}

HLE_FUNC("nvnBlendStateGetBlendEquation", nvn_blend_state_get_blend_equation) {
    uint8_t b[8];
    uint32_t g = ARG(0), out_color = ARG(1), out_alpha = ARG(2);
    if (!source_state_read(g, b, 8u) || !guest_span(out_color, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(out_alpha, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    ST32(out_color, b[5]);
    ST32(out_alpha, b[6]);
    RET(0u);
}

HLE_FUNC("nvnBlendStateGetAdvancedMode", nvn_blend_state_get_advanced_mode) {
    uint8_t b[8];
    if (!source_state_read(ARG(0), b, 8u)) { RET(0u); return; }
    RET(b[7]);
}

HLE_FUNC("nvnBlendStateGetAdvancedOverlap", nvn_blend_state_get_advanced_overlap) { RET(0u); }
HLE_FUNC("nvnBlendStateGetAdvancedPremultipliedSrc", nvn_blend_state_get_advanced_premultiplied_src) { RET(1u); }
HLE_FUNC("nvnBlendStateGetAdvancedNormalizedDst", nvn_blend_state_get_advanced_normalized_dst) { RET(1u); }

HLE_FUNC("nvnChannelMaskStateSetDefaults", nvn_channel_mask_state_set_defaults) {
    uint32_t mask = 0xFFFFFFFFu;
    (void)source_state_write(ARG(0), &mask, 4u);
    RET(0u);
}

HLE_FUNC("nvnChannelMaskStateSetChannelMask", nvn_channel_mask_state_set_channel_mask) {
    uint32_t g = ARG(0), t = ARG(1), mask = 0u;
    if (t >= 8u || !source_state_read(g, &mask, 4u)) { RET(0u); return; }
    mask = (mask & ~(0xFu << (t * 4u))) |
           (((ARG(2) ? 1u : 0u) | (ARG(3) ? 2u : 0u) | (STK(0) ? 4u : 0u) | (STK(1) ? 8u : 0u)) << (t * 4u));
    (void)source_state_write(g, &mask, 4u);
    RET(0u);
}

HLE_FUNC("nvnChannelMaskStateGetChannelMask", nvn_channel_mask_state_get_channel_mask) {
    uint32_t g = ARG(0), t = ARG(1), out = ARG(2), mask = 0u;
    uint8_t bits[4];
    if (t >= 8u || !source_state_read(g, &mask, 4u) || !guest_span(out, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    for (uint32_t i = 0u; i < 4u; i++) bits[i] = (uint8_t)((mask >> (t * 4u + i)) & 1u);
    (void)mhgu_aot_write(out, 4u, bits);
    RET(0u);
}

HLE_FUNC("nvnColorStateSetDefaults", nvn_color_state_set_defaults) {
    uint8_t color_bytes[4] = {0u, 3u, 8u, 0u};
    (void)source_state_write(ARG(0), color_bytes, 4u);
    RET(0u);
}

HLE_FUNC("nvnColorStateSetBlendEnable", nvn_color_state_set_blend_enable) {
    uint8_t color_bytes[4];
    uint32_t g = ARG(0), t = ARG(1);
    if (t >= 8u || !source_state_read(g, color_bytes, 4u)) { RET(0u); return; }
    if (ARG(2)) color_bytes[0] |= (uint8_t)(1u << t);
    else color_bytes[0] &= (uint8_t)~(1u << t);
    (void)source_state_write(g, color_bytes, 4u);
    RET(0u);
}

HLE_FUNC("nvnColorStateSetLogicOp", nvn_color_state_set_logic_op) {
    uint8_t color_bytes[4];
    uint32_t g = ARG(0);
    if (!source_state_read(g, color_bytes, 4u)) { RET(0u); return; }
    color_bytes[1] = (uint8_t)ARG(1);
    (void)source_state_write(g, color_bytes, 4u);
    RET(0u);
}

HLE_FUNC("nvnColorStateSetAlphaTest", nvn_color_state_set_alpha_test) {
    uint8_t color_bytes[4];
    uint32_t g = ARG(0);
    if (!source_state_read(g, color_bytes, 4u)) { RET(0u); return; }
    color_bytes[2] = (uint8_t)ARG(1);
    (void)source_state_write(g, color_bytes, 4u);
    RET(0u);
}

HLE_FUNC("nvnColorStateGetBlendEnable", nvn_color_state_get_blend_enable) {
    uint8_t color_bytes[4];
    uint32_t t = ARG(1);
    if (t >= 8u || !source_state_read(ARG(0), color_bytes, 4u)) { RET(0u); return; }
    RET((color_bytes[0] >> t) & 1u);
}

HLE_FUNC("nvnColorStateGetLogicOp", nvn_color_state_get_logic_op) {
    uint8_t color_bytes[4];
    if (!source_state_read(ARG(0), color_bytes, 4u)) { RET(0u); return; }
    RET(color_bytes[1]);
}

HLE_FUNC("nvnColorStateGetAlphaTest", nvn_color_state_get_alpha_test) {
    uint8_t color_bytes[4];
    if (!source_state_read(ARG(0), color_bytes, 4u)) { RET(0u); return; }
    RET(color_bytes[2]);
}

HLE_FUNC("nvnDepthStencilStateSetDefaults", nvn_depth_stencil_state_set_defaults) {
    uint8_t d[8] = {0u, 1u, 2u, 0u, 0x88u, 0x11u, 0x11u, 0x11u};
    (void)source_state_write(ARG(0), d, 8u);
    RET(0u);
}

HLE_FUNC("nvnDepthStencilStateSetDepthTestEnable", nvn_depth_stencil_state_set_depth_test_enable) {
    uint8_t d[8];
    uint32_t g = ARG(0);
    if (!source_state_read(g, d, 8u)) { RET(0u); return; }
    d[0] = (uint8_t)ARG(1);
    (void)source_state_write(g, d, 8u);
    RET(0u);
}

HLE_FUNC("nvnDepthStencilStateSetDepthWriteEnable", nvn_depth_stencil_state_set_depth_write_enable) {
    uint8_t d[8];
    uint32_t g = ARG(0);
    if (!source_state_read(g, d, 8u)) { RET(0u); return; }
    d[1] = (uint8_t)ARG(1);
    (void)source_state_write(g, d, 8u);
    RET(0u);
}

HLE_FUNC("nvnDepthStencilStateSetDepthFunc", nvn_depth_stencil_state_set_depth_func) {
    uint8_t d[8];
    uint32_t g = ARG(0);
    if (!source_state_read(g, d, 8u)) { RET(0u); return; }
    d[2] = (uint8_t)ARG(1);
    (void)source_state_write(g, d, 8u);
    RET(0u);
}

HLE_FUNC("nvnDepthStencilStateSetStencilTestEnable", nvn_depth_stencil_state_set_stencil_test_enable) {
    uint8_t d[8];
    uint32_t g = ARG(0);
    if (!source_state_read(g, d, 8u)) { RET(0u); return; }
    d[3] = (uint8_t)ARG(1);
    (void)source_state_write(g, d, 8u);
    RET(0u);
}

HLE_FUNC("nvnDepthStencilStateSetStencilFunc", nvn_depth_stencil_state_set_stencil_func) {
    uint8_t d[8];
    uint32_t g = ARG(0), face = ARG(1), fn = ARG(2) & 0xFu;
    if (!source_state_read(g, d, 8u)) { RET(0u); return; }
    if (face & 1u) d[4] = (uint8_t)((d[4] & 0xF0u) | fn);
    if (face & 2u) d[4] = (uint8_t)((d[4] & 0x0Fu) | (fn << 4));
    (void)source_state_write(g, d, 8u);
    RET(0u);
}

HLE_FUNC("nvnDepthStencilStateSetStencilOp", nvn_depth_stencil_state_set_stencil_op) {
    uint8_t d[8];
    uint32_t g = ARG(0), face = ARG(1);
    uint32_t ops, packed;
    if (!source_state_read(g, d, 8u)) { RET(0u); return; }
    ops = (ARG(2) & 0xFu) | ((ARG(3) & 0xFu) << 4) | ((STK(0) & 0xFu) << 8);
    packed = (uint32_t)d[5] | ((uint32_t)d[6] << 8) | ((uint32_t)d[7] << 16);
    if (face & 1u) packed = (packed & ~0xFFFu) | (ops & 0xFFFu);
    if (face & 2u) packed = (packed & 0xFFFu) | ((ops & 0xFFFu) << 12);
    d[5] = (uint8_t)packed;
    d[6] = (uint8_t)(packed >> 8);
    d[7] = (uint8_t)(packed >> 16);
    (void)source_state_write(g, d, 8u);
    RET(0u);
}

HLE_FUNC("nvnDepthStencilStateGetDepthTestEnable", nvn_depth_stencil_state_get_depth_test_enable) {
    uint8_t d[8];
    if (!source_state_read(ARG(0), d, 8u)) { RET(0u); return; }
    RET(d[0]);
}

HLE_FUNC("nvnDepthStencilStateGetDepthWriteEnable", nvn_depth_stencil_state_get_depth_write_enable) {
    uint8_t d[8];
    if (!source_state_read(ARG(0), d, 8u)) { RET(0u); return; }
    RET(d[1]);
}

HLE_FUNC("nvnDepthStencilStateGetDepthFunc", nvn_depth_stencil_state_get_depth_func) {
    uint8_t d[8];
    if (!source_state_read(ARG(0), d, 8u)) { RET(0u); return; }
    RET(d[2]);
}

HLE_FUNC("nvnDepthStencilStateGetStencilTestEnable", nvn_depth_stencil_state_get_stencil_test_enable) {
    uint8_t d[8];
    if (!source_state_read(ARG(0), d, 8u)) { RET(0u); return; }
    RET(d[3]);
}

HLE_FUNC("nvnDepthStencilStateGetStencilFunc", nvn_depth_stencil_state_get_stencil_func) {
    uint8_t d[8];
    uint32_t face = ARG(1);
    if (!source_state_read(ARG(0), d, 8u)) { RET(0u); return; }
    RET((face & 2u) ? (d[4] >> 4) : (d[4] & 0xFu));
}

HLE_FUNC("nvnDepthStencilStateGetStencilOp", nvn_depth_stencil_state_get_stencil_op) {
    uint8_t d[8];
    uint32_t g = ARG(0), face = ARG(1), out_fail = ARG(2), out_zfail = ARG(3);
    uint32_t out_zpass = STK(0), packed;
    if (!source_state_read(g, d, 8u) || !guest_span(out_fail, 4u, MHGU_AOT_PERM_W) ||
        !guest_span(out_zfail, 4u, MHGU_AOT_PERM_W) || !guest_span(out_zpass, 4u, MHGU_AOT_PERM_W)) {
        RET(0u);
        return;
    }
    packed = (uint32_t)d[5] | ((uint32_t)d[6] << 8) | ((uint32_t)d[7] << 16);
    if (face & 2u) packed >>= 12;
    ST32(out_fail, (packed >> 0) & 0xFu);
    ST32(out_zfail, (packed >> 4) & 0xFu);
    ST32(out_zpass, (packed >> 8) & 0xFu);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetDefaults", nvn_multisample_state_set_defaults) {
    uint8_t m[24];
    memset(m, 0, sizeof m);
    m[0] = 1u;
    m[0xDu] = 1u;
    (void)source_state_write(ARG(0), m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetMultisampleEnable", nvn_multisample_state_set_multisample_enable) {
    uint8_t m[24];
    uint32_t g = ARG(0);
    if (!source_state_read(g, m, 24u)) { RET(0u); return; }
    m[0] = (uint8_t)ARG(1);
    (void)source_state_write(g, m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetSamples", nvn_multisample_state_set_samples) {
    uint8_t m[24];
    uint32_t g = ARG(0), v = ARG(1);
    if (!source_state_read(g, m, 24u)) { RET(0u); return; }
    memcpy(m + 4u, &v, 4u);
    (void)source_state_write(g, m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetRasterSamples", nvn_multisample_state_set_raster_samples) {
    uint8_t m[24];
    uint32_t g = ARG(0), v = ARG(1);
    if (!source_state_read(g, m, 24u)) { RET(0u); return; }
    memcpy(m + 8u, &v, 4u);
    (void)source_state_write(g, m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetAlphaToCoverageEnable", nvn_multisample_state_set_alpha_to_coverage_enable) {
    uint8_t m[24];
    uint32_t g = ARG(0);
    if (!source_state_read(g, m, 24u)) { RET(0u); return; }
    m[0xCu] = (uint8_t)ARG(1);
    (void)source_state_write(g, m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetAlphaToCoverageDither", nvn_multisample_state_set_alpha_to_coverage_dither) {
    uint8_t m[24];
    uint32_t g = ARG(0);
    if (!source_state_read(g, m, 24u)) { RET(0u); return; }
    m[0xDu] = (uint8_t)ARG(1);
    (void)source_state_write(g, m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetCoverageToColorEnable", nvn_multisample_state_set_coverage_to_color_enable) {
    uint8_t m[24];
    uint32_t g = ARG(0);
    if (!source_state_read(g, m, 24u)) { RET(0u); return; }
    m[0xEu] = (uint8_t)ARG(1);
    (void)source_state_write(g, m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetCoverageToColorOutput", nvn_multisample_state_set_coverage_to_color_output) {
    uint8_t m[24];
    uint32_t g = ARG(0);
    if (!source_state_read(g, m, 24u)) { RET(0u); return; }
    m[0xFu] = (uint8_t)ARG(1);
    (void)source_state_write(g, m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetCoverageModulationMode", nvn_multisample_state_set_coverage_modulation_mode) {
    uint8_t m[24];
    uint32_t g = ARG(0);
    if (!source_state_read(g, m, 24u)) { RET(0u); return; }
    m[0x10u] = (uint8_t)ARG(1);
    (void)source_state_write(g, m, 24u);
    RET(0u);
}

HLE_FUNC("nvnMultisampleStateSetSampleLocations", nvn_multisample_state_set_sample_locations) { RET(0u); }
HLE_FUNC("nvnMultisampleStateSetSampleLocationsEnable", nvn_multisample_state_set_sample_locations_enable) { RET(0u); }
HLE_FUNC("nvnMultisampleStateSetSampleLocationsGridEnable", nvn_multisample_state_set_sample_locations_grid_enable) { RET(0u); }

HLE_FUNC("nvnMultisampleStateGetMultisampleEnable", nvn_multisample_state_get_multisample_enable) {
    uint8_t m[24];
    if (!source_state_read(ARG(0), m, 24u)) { RET(0u); return; }
    RET(m[0]);
}

HLE_FUNC("nvnMultisampleStateGetSamples", nvn_multisample_state_get_samples) {
    uint8_t m[24];
    uint32_t v;
    if (!source_state_read(ARG(0), m, 24u)) { RET(0u); return; }
    memcpy(&v, m + 4u, 4u);
    RET(v);
}

HLE_FUNC("nvnMultisampleStateGetRasterSamples", nvn_multisample_state_get_raster_samples) {
    uint8_t m[24];
    uint32_t v;
    if (!source_state_read(ARG(0), m, 24u)) { RET(0u); return; }
    memcpy(&v, m + 8u, 4u);
    RET(v);
}

HLE_FUNC("nvnMultisampleStateGetAlphaToCoverageEnable", nvn_multisample_state_get_alpha_to_coverage_enable) {
    uint8_t m[24];
    if (!source_state_read(ARG(0), m, 24u)) { RET(0u); return; }
    RET(m[0xCu]);
}

HLE_FUNC("nvnMultisampleStateGetAlphaToCoverageDither", nvn_multisample_state_get_alpha_to_coverage_dither) {
    uint8_t m[24];
    if (!source_state_read(ARG(0), m, 24u)) { RET(0u); return; }
    RET(m[0xDu]);
}

HLE_FUNC("nvnMultisampleStateGetCoverageToColorEnable", nvn_multisample_state_get_coverage_to_color_enable) {
    uint8_t m[24];
    if (!source_state_read(ARG(0), m, 24u)) { RET(0u); return; }
    RET(m[0xEu]);
}

HLE_FUNC("nvnMultisampleStateGetCoverageToColorOutput", nvn_multisample_state_get_coverage_to_color_output) {
    uint8_t m[24];
    if (!source_state_read(ARG(0), m, 24u)) { RET(0u); return; }
    RET(m[0xFu]);
}

HLE_FUNC("nvnMultisampleStateGetCoverageModulationMode", nvn_multisample_state_get_coverage_modulation_mode) {
    uint8_t m[24];
    if (!source_state_read(ARG(0), m, 24u)) { RET(0u); return; }
    RET(m[0x10u]);
}

HLE_FUNC("nvnMultisampleStateGetSampleLocationsEnable", nvn_multisample_state_get_sample_locations_enable) { RET(0u); }
HLE_FUNC("nvnMultisampleStateGetSampleLocationsGrid", nvn_multisample_state_get_sample_locations_grid) { RET(0u); }
HLE_FUNC("nvnMultisampleStateGetSampleLocationsGridEnable", nvn_multisample_state_get_sample_locations_grid_enable) { RET(0u); }

HLE_FUNC("nvnPolygonStateSetDefaults", nvn_polygon_state_set_defaults) {
    uint8_t p[4] = {0u, 1u, 2u, 0u};
    (void)source_state_write(ARG(0), p, 4u);
    RET(0u);
}

HLE_FUNC("nvnPolygonStateSetCullFace", nvn_polygon_state_set_cull_face) {
    uint8_t p[4];
    uint32_t g = ARG(0);
    if (!source_state_read(g, p, 4u)) { RET(0u); return; }
    p[0] = (uint8_t)ARG(1);
    (void)source_state_write(g, p, 4u);
    RET(0u);
}

HLE_FUNC("nvnPolygonStateSetFrontFace", nvn_polygon_state_set_front_face) {
    uint8_t p[4];
    uint32_t g = ARG(0);
    if (!source_state_read(g, p, 4u)) { RET(0u); return; }
    p[1] = (uint8_t)ARG(1);
    (void)source_state_write(g, p, 4u);
    RET(0u);
}

HLE_FUNC("nvnPolygonStateSetPolygonMode", nvn_polygon_state_set_polygon_mode) {
    uint8_t p[4];
    uint32_t g = ARG(0);
    if (!source_state_read(g, p, 4u)) { RET(0u); return; }
    p[2] = (uint8_t)ARG(1);
    (void)source_state_write(g, p, 4u);
    RET(0u);
}

HLE_FUNC("nvnPolygonStateSetPolygonOffsetEnables", nvn_polygon_state_set_polygon_offset_enables) {
    uint8_t p[4];
    uint32_t g = ARG(0);
    if (!source_state_read(g, p, 4u)) { RET(0u); return; }
    p[3] = (uint8_t)ARG(1);
    (void)source_state_write(g, p, 4u);
    RET(0u);
}

HLE_FUNC("nvnPolygonStateGetCullFace", nvn_polygon_state_get_cull_face) {
    uint8_t p[4];
    if (!source_state_read(ARG(0), p, 4u)) { RET(0u); return; }
    RET(p[0]);
}

HLE_FUNC("nvnPolygonStateGetFrontFace", nvn_polygon_state_get_front_face) {
    uint8_t p[4];
    if (!source_state_read(ARG(0), p, 4u)) { RET(0u); return; }
    RET(p[1]);
}

HLE_FUNC("nvnPolygonStateGetPolygonMode", nvn_polygon_state_get_polygon_mode) {
    uint8_t p[4];
    if (!source_state_read(ARG(0), p, 4u)) { RET(0u); return; }
    RET(p[2]);
}

HLE_FUNC("nvnPolygonStateGetPolygonOffsetEnables", nvn_polygon_state_get_polygon_offset_enables) {
    uint8_t p[4];
    if (!source_state_read(ARG(0), p, 4u)) { RET(0u); return; }
    RET(p[3]);
}

// ---- vertex stream / attrib state (the reference's whole section: objects.c:807-828) -------------------
// VertexAttribState is ONE 32-bit guest word: format bits 0-7, stream index bits 8-12, relative offset bits
// 13-31 (objects.c:807).  VertexStreamState is TWO: stride u32 then divisor u32 (objects.c:823).  Both are
// plain guest state the game fills before BindVertexStreamState/BindVertexAttribState; the values reach
// the command-buffer records through those Bind entries, so the setters here are exactly the reference's
// read-modify-write of the guest word -- no host copy, no validation beyond the span.
HLE_FUNC("nvnVertexAttribStateSetDefaults", nvn_vertex_attrib_state_set_defaults) {
    uint32_t s = ARG(0);
    uint32_t z = 0u;
    tally(FAM_VERTEX);
    if (s != 0u && guest_span(s, 4u, MHGU_AOT_PERM_W)) source_state_write(s, &z, 4u);
    RET(0u);
}

HLE_FUNC("nvnVertexAttribStateSetFormat", nvn_vertex_attrib_state_set_format) {
    uint32_t s = ARG(0), format = ARG(1), relative_offset = ARG(2);
    uint32_t v = 0u;
    tally(FAM_VERTEX);
    if (!source_state_read(s, &v, 4u)) { RET(0u); return; }
    v = (v & 0x1F00u) | (format & 0xFFu) | ((relative_offset & 0x7FFFu) << 13);
    source_state_write(s, &v, 4u);
    RET(0u);
}

HLE_FUNC("nvnVertexAttribStateSetStreamIndex", nvn_vertex_attrib_state_set_stream_index) {
    uint32_t s = ARG(0), index = ARG(1);
    uint32_t v = 0u;
    tally(FAM_VERTEX);
    if (!source_state_read(s, &v, 4u)) { RET(0u); return; }
    v = (v & ~0x1F00u) | ((index & 0x1Fu) << 8);
    source_state_write(s, &v, 4u);
    RET(0u);
}

// void nvnVertexAttribStateGetFormat(const NVNvertexAttribState *, NVNformat *, ptrdiff_t *): two guest
// out-words; the relative offset is the sign-extended bits 13-31 (objects.c:816).
HLE_FUNC("nvnVertexAttribStateGetFormat", nvn_vertex_attrib_state_get_format) {
    uint32_t s = ARG(0), o_format = ARG(1), o_offset = ARG(2);
    uint32_t v = 0u;
    int32_t off;
    tally(FAM_VERTEX);
    if (!source_state_read(s, &v, 4u)) { RET(0u); return; }
    off = (int32_t)(v << 0) >> 13;  // bits 13-31 sign-extended, as the reference's cast of (v >> 13) to int32
    if (guest_span(o_format, 4u, MHGU_AOT_PERM_W)) ST32(o_format, v & 0xFFu);
    if (guest_span(o_offset, 4u, MHGU_AOT_PERM_W)) ST32(o_offset, (uint32_t)off);
    RET(0u);
}

HLE_FUNC("nvnVertexAttribStateGetStreamIndex", nvn_vertex_attrib_state_get_stream_index) {
    uint32_t s = ARG(0), v = 0u;
    tally(FAM_VERTEX);
    if (!source_state_read(s, &v, 4u)) { RET(0u); return; }
    RET((v >> 8) & 0x1Fu);
}

HLE_FUNC("nvnVertexStreamStateSetDefaults", nvn_vertex_stream_state_set_defaults) {
    uint32_t s = ARG(0);
    uint8_t z[8] = {0u};
    tally(FAM_VERTEX);
    if (s != 0u && guest_span(s, 8u, MHGU_AOT_PERM_W)) source_state_write(s, z, 8u);
    RET(0u);
}

HLE_FUNC("nvnVertexStreamStateSetStride", nvn_vertex_stream_state_set_stride) {
    uint32_t s = ARG(0), stride = ARG(1);
    tally(FAM_VERTEX);
    if (s == 0u || !guest_span(s, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(s, stride);
    RET(0u);
}

HLE_FUNC("nvnVertexStreamStateSetDivisor", nvn_vertex_stream_state_set_divisor) {
    uint32_t s = ARG(0), divisor = ARG(1);
    tally(FAM_VERTEX);
    if (s == 0u || !guest_span(s + 4u, 4u, MHGU_AOT_PERM_W)) { RET(0u); return; }
    ST32(s + 4u, divisor);
    RET(0u);
}

HLE_FUNC("nvnVertexStreamStateGetStride", nvn_vertex_stream_state_get_stride) {
    uint32_t s = ARG(0), v = 0u;
    tally(FAM_VERTEX);
    if (!source_state_read(s, &v, 4u)) { RET(0u); return; }
    RET(v);
}

HLE_FUNC("nvnVertexStreamStateGetDivisor", nvn_vertex_stream_state_get_divisor) {
    uint32_t s = ARG(0), v = 0u;
    tally(FAM_VERTEX);
    if (!source_state_read(s + 4u, &v, 4u)) { RET(0u); return; }
    RET(v);
}

HLE_FUNC("nvnCommandBufferBindBlendState", nvn_command_buffer_bind_blend_state) {
    uint32_t guest = ARG(0), src = ARG(1), cmd_handle = 0u;
    uint8_t b[TITLE_GUI_BLEND_BYTES];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, sizeof b) || b[0] >= 8u) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    // The original NVNblendState blob is target, srcC, dstC, srcA, dstA, eqC, eqA, advanced.
    // Only the RT0 record is kept; a bind for another target leaves this receipt untouched, and
    // an absent receipt is unknown rather than a default blend.  The existing range check above
    // is unchanged, and a missing live command buffer stores nothing without adding poison.
    if (b[0] == 0u && guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.blend_valid = 1u;
                cb->fixed.blend_src_color = b[1];
                cb->fixed.blend_dst_color = b[2];
                cb->fixed.blend_src_alpha = b[3];
                cb->fixed.blend_dst_alpha = b[4];
                cb->fixed.blend_eq_color = b[5];
                cb->fixed.blend_eq_alpha = b[6];
                cb->fixed.blend_advanced = b[7];
            }
        }
        nvn_table_leave();
    }
    RET(0u);
}


HLE_FUNC("nvnCommandBufferBindChannelMaskState", nvn_command_buffer_bind_channel_mask_state) {
    uint32_t guest = ARG(0), src = ARG(1), cmd_handle = 0u;
    uint8_t b[TITLE_GUI_CHANNEL_MASK_BYTES];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, sizeof b)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.channel_mask_valid = 1u;
                cb->fixed.channel_mask = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                                         ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
            }
        }
        nvn_table_leave();
    }
    RET(0u);
}


HLE_FUNC("nvnCommandBufferBindColorState", nvn_command_buffer_bind_color_state) {
    uint32_t guest = ARG(0), src = ARG(1), cmd_handle = 0u;
    uint8_t b[TITLE_GUI_COLOR_STATE_BYTES];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, sizeof b)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    // Byte 0 is the per-target blend-enable mask, byte 1 the logic op and byte 2 the alpha test.
    // Those raw bytes are kept as they are; no GXM mapping or enable interpretation happens here.
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.color_valid = 1u;
                cb->fixed.color_blend_enable = b[0];
                cb->fixed.color_logic_op = b[1];
                cb->fixed.color_alpha_test = b[2];
            }
        }
        nvn_table_leave();
    }
    RET(0u);
}


HLE_FUNC("nvnCommandBufferBindDepthStencilState", nvn_command_buffer_bind_depth_stencil_state) {
    uint32_t guest = ARG(0), src = ARG(1), cmd_handle = 0u;
    uint8_t b[TITLE_GUI_DEPTH_STENCIL_BYTES];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, sizeof b)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.depth_stencil_valid = 1u;
                memcpy(cb->fixed.depth_stencil, b, sizeof b);
            }
        }
        nvn_table_leave();
    }
    RET(0u);
}


HLE_FUNC("nvnCommandBufferBindMultisampleState", nvn_command_buffer_bind_multisample_state) {
    uint32_t guest = ARG(0), src = ARG(1), cmd_handle = 0u;
    uint8_t b[TITLE_GUI_MULTISAMPLE_BYTES];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, sizeof b)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.multisample_valid = 1u;
                memcpy(cb->fixed.multisample, b, sizeof b);
            }
        }
        nvn_table_leave();
    }
    RET(0u);
}


HLE_FUNC("nvnCommandBufferBindPolygonState", nvn_command_buffer_bind_polygon_state) {
    uint32_t guest = ARG(0), src = ARG(1), cmd_handle = 0u;
    uint8_t b[TITLE_GUI_POLYGON_BYTES];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, sizeof b)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.polygon_valid = 1u;
                memcpy(cb->fixed.polygon, b, sizeof b);
            }
        }
        nvn_table_leave();
    }
    RET(0u);
}


// ---- original mandatory void command-buffer protocol setters (reference cmdbuf.c:217-230) ----
// SetBlendColor (4 floats), SetAlphaRef (1 float), SetPolygonOffsetClamp (3 floats),
// SetDepthClamp (raw u32), SetStencilRef/Mask/ValueMask (face, value).  The reference stores these
// values without masking them.  The original call site passes face in r1 and the value in r2
// (0xdc1600/0xdc1618/0xdc1638 through GOT cells 0x1a4187c/0x1a41880/0x1a41884); face 1/2/3
// selects the front/back fields and every value stays raw.  SetDepthClamp's original argument is
// the byte XOR 1 at 0xdc1708/0xdc170c, so any u32 is representable and is stored raw.  This HLE
// poisons only SetBlendColor's unreadable 16-byte array; non-finite float values are stored raw
// with valid=0 (unknown), and a stencil face outside 1..3 stores nothing without poisoning the
// recording.  Values are stored even when the title observer is not installed.  These are CPU
// protocol values: they do not imply rasterization, GPU support, a present or activation.
static bool nvn_float_finite(float v) {
    uint32_t bits;
    memcpy(&bits, &v, sizeof bits);
    return (bits & 0x7F800000u) != 0x7F800000u;
}

// Face 1 is front, 2 back and 3 both, exactly the reference's stencil-face bit test.  Each face
// keeps its own value and valid bit, so a later call for one face never invents the other.
static void nvn_fixed_stencil_store(uint32_t face, uint32_t value, uint32_t *valid,
                                    uint32_t *front, uint32_t *back) {
    if ((face & 1u) != 0u) {
        *front = value;
        *valid |= 1u;
    }
    if ((face & 2u) != 0u) {
        *back = value;
        *valid |= 2u;
    }
}

HLE_FUNC("nvnCommandBufferSetBlendColor", nvn_command_buffer_set_blend_color) {
    uint32_t guest = ARG(0), src = ARG(1), cmd_handle = 0u;
    uint8_t raw[4u * 4u];
    float color[4];
    bool finite = true;
    tally(FAM_CMDBUF);
    if (!source_state_read(src, raw, sizeof raw)) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE())
            LOG("[nvn] nvnCommandBufferSetBlendColor(%08x, %08x): the 16-byte array is unreadable; "
                "refused and the recording is poisoned\n", (unsigned)guest, (unsigned)src);
        RET(0u);
        return;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        memcpy(&color[i], raw + i * 4u, 4u);
        if (!nvn_float_finite(color[i])) finite = false;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                memcpy(cb->fixed.blend_color, color, sizeof color);
                cb->fixed.blend_color_valid = finite ? 1u : 0u;
            }
        }
        nvn_table_leave();
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetBlendColor(%08x, %08x): four raw float values stored as protocol "
            "state only; finite=%u\n", (unsigned)guest, (unsigned)src, finite ? 1u : 0u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetAlphaRef", nvn_command_buffer_set_alpha_ref) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    float alpha = ARGF(0);
    bool finite = nvn_float_finite(alpha);
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.alpha_ref = alpha;
                cb->fixed.alpha_ref_valid = finite ? 1u : 0u;
            }
        }
        nvn_table_leave();
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetAlphaRef(%08x, %f): one raw float stored as protocol state only; "
            "finite=%u\n", (unsigned)guest, (double)alpha, finite ? 1u : 0u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetPolygonOffsetClamp", nvn_command_buffer_set_polygon_offset_clamp) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    float factor = ARGF(0), units = ARGF(1), clamp = ARGF(2);
    bool finite = nvn_float_finite(factor) && nvn_float_finite(units) && nvn_float_finite(clamp);
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.polygon_offset_factor = factor;
                cb->fixed.polygon_offset_units = units;
                cb->fixed.polygon_offset_clamp = clamp;
                cb->fixed.polygon_offset_valid = finite ? 1u : 0u;
            }
        }
        nvn_table_leave();
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetPolygonOffsetClamp(%08x, %f, %f, %f): three raw floats stored as "
            "protocol state only; finite=%u\n", (unsigned)guest, (double)factor, (double)units,
            (double)clamp, finite ? 1u : 0u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetDepthClamp", nvn_command_buffer_set_depth_clamp) {
    uint32_t guest = ARG(0), clamp = ARG(1), cmd_handle = 0u;
    tally(FAM_CMDBUF);
    // The original call passes (byte ^ 1) as the boolean at 0xdc1708/0xdc170c; the reference
    // PLAIN body records the word unchanged.  Store any u32 raw instead of rejecting values > 1.
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.depth_clamp_valid = 1u;
                cb->fixed.depth_clamp = clamp;
            }
        }
        nvn_table_leave();
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetDepthClamp(%08x, %u): raw word stored as protocol state only\n",
            (unsigned)guest, (unsigned)clamp);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetStencilRef", nvn_command_buffer_set_stencil_ref) {
    uint32_t guest = ARG(0), face = ARG(1), value = ARG(2), cmd_handle = 0u;
    tally(FAM_CMDBUF);
    if (face == 0u || face > 3u) {
        // The reference records the face word unchanged; values outside 1..3 match neither
        // front nor back, so this call stores nothing.  Do not poison the recording and do not
        // change either face's stored value or valid bit.
        if (NVN_ONCE())
            LOG("[nvn] nvnCommandBufferSetStencilRef(%08x, face %u, %u): face is outside 1..3; ignored, "
                "nothing stored\n", (unsigned)guest, (unsigned)face, (unsigned)value);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL)
                nvn_fixed_stencil_store(face, value, &cb->fixed.stencil_ref_valid,
                                        &cb->fixed.stencil_ref_front, &cb->fixed.stencil_ref_back);
        }
        nvn_table_leave();
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetStencilRef(%08x, face %u, %u): raw value stored as protocol state "
            "only\n", (unsigned)guest, (unsigned)face, (unsigned)value);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetStencilMask", nvn_command_buffer_set_stencil_mask) {
    uint32_t guest = ARG(0), face = ARG(1), value = ARG(2), cmd_handle = 0u;
    tally(FAM_CMDBUF);
    if (face == 0u || face > 3u) {
        if (NVN_ONCE())
            LOG("[nvn] nvnCommandBufferSetStencilMask(%08x, face %u, %u): face is outside 1..3; ignored, "
                "nothing stored\n", (unsigned)guest, (unsigned)face, (unsigned)value);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL)
                nvn_fixed_stencil_store(face, value, &cb->fixed.stencil_mask_valid,
                                        &cb->fixed.stencil_mask_front, &cb->fixed.stencil_mask_back);
        }
        nvn_table_leave();
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetStencilMask(%08x, face %u, %u): raw value stored as protocol state "
            "only\n", (unsigned)guest, (unsigned)face, (unsigned)value);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetStencilValueMask", nvn_command_buffer_set_stencil_value_mask) {
    uint32_t guest = ARG(0), face = ARG(1), value = ARG(2), cmd_handle = 0u;
    tally(FAM_CMDBUF);
    if (face == 0u || face > 3u) {
        if (NVN_ONCE())
            LOG("[nvn] nvnCommandBufferSetStencilValueMask(%08x, face %u, %u): face is outside 1..3; "
                "ignored, nothing stored\n", (unsigned)guest, (unsigned)face, (unsigned)value);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL)
                nvn_fixed_stencil_store(face, value, &cb->fixed.stencil_value_mask_valid,
                                        &cb->fixed.stencil_value_mask_front,
                                        &cb->fixed.stencil_value_mask_back);
        }
        nvn_table_leave();
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetStencilValueMask(%08x, face %u, %u): raw value stored as protocol "
            "state only\n", (unsigned)guest, (unsigned)face, (unsigned)value);
    RET(0u);
}


HLE_FUNC("nvnCommandBufferSetDepthRange", nvn_command_buffer_set_depth_range) {
    uint32_t guest = ARG(0), handle = 0u;
    float lo = ARGF(0), hi = ARGF(1);
    tally(FAM_CMDBUF);
    (void)guest_u32(guest, &handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetDepthRange(%08x, %f, %f): protocol no-op; no command stream is encoded\n",
            (unsigned)guest, (double)lo, (double)hi);
    RET(0u);
}


HLE_FUNC("nvnCommandBufferSetDepthRanges", nvn_command_buffer_set_depth_ranges) {
    uint32_t guest = ARG(0), ranges = ARG(3), handle = 0u;
    int32_t first = (int32_t)ARG(1), count = (int32_t)ARG(2);
    tally(FAM_CMDBUF);
    (void)guest_u32(guest, &handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetDepthRanges(%08x, first %d, count %d, ranges %08x): protocol no-op; no "
            "command stream is encoded\n", (unsigned)guest, (int)first, (int)count, (unsigned)ranges);
    RET(0u);
}


HLE_FUNC("nvnCommandBufferInitialize", nvn_command_buffer_initialize) {
    uint32_t guest = ARG(0);
    NvnCmdBuf *cb;

    tally(FAM_CMDBUF);
    if (guest == 0u) {
        if (NVN_ONCE()) LOG("[nvn] nvnCommandBufferInitialize(NULL): no object to initialize; answering false\n");
        RET(0u);
        return;
    }
    cb = cmd_new(guest);
    if (cb == NULL) {
        if (NVN_ONCE())
            LOG("[nvn] nvnCommandBufferInitialize(%08x): all %u command-buffer records are in use; answering "
                "false\n", (unsigned)guest, (unsigned)NVN_MAX_CMDBUFS);
        RET(0u);
        return;
    }
    publish(guest, cb->handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferInitialize(%08x): command buffer %u (debug id %llu); protocol state only, no "
            "command stream is encoded\n", (unsigned)guest, (unsigned)cb->handle,
            (unsigned long long)cb->id);
    RET(1u);  // NVNboolean true
}

HLE_FUNC("nvnCommandBufferFinalize", nvn_command_buffer_finalize) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    bool released = false, pending = false;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferFinalize(%08x): no readable command-buffer object; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_of(cmd_handle);
        if (cb != NULL && cb->used && cb->guest == guest) {
            if (cb->pins != 0u) {
                cb->finalize_pending = true;
                cb->recording_failed = true;
                pending = true;
            } else {
                memset(cb, 0, sizeof *cb);
                released = true;
            }
        }
    }
    nvn_table_leave();
    if (guest_span(guest, 4u, MHGU_AOT_PERM_W)) ST32(guest, 0u);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferFinalize(%08x): host command-buffer record %s; guest command bytes are not "
            "cleared and no handle token is invalidated\n", (unsigned)guest,
            released ? "released" : (pending ? "pinned; finalize deferred to the callback unpin" : "absent"));
    RET(0u);
}

// void nvnCommandBufferAddCommandMemory(NVNcommandBuffer *, const NVNmemoryPool *, ptrdiff_t, size_t): accounts
// where the game's command memory is.  Its address is the pool's storage plus the offset, the same rule the
// reference uses.  Nothing is written there in this build.
HLE_FUNC("nvnCommandBufferAddCommandMemory", nvn_command_buffer_add_command_memory) {
    uint32_t guest = ARG(0), pool = ARG(1), offset = ARG(2), size = ARG(3), cmd_handle = 0u;
    int32_t soffset = (int32_t)offset;
    uint32_t new_mem = 0u, pool_handle = 0u;
    bool ok = false, pool_read = false;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle) || size == 0u) {
        cmd_mark_failed_guest(guest);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x, pool %08x, offset %d, size %u): no readable "
                "command buffer or zero size; refused\n", (unsigned)guest, (unsigned)pool, (int)soffset,
                (unsigned)size);
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        NvnPool *p;
        uint64_t mem = 0u;
        pool_read = pool != 0u && guest_u32(pool, &pool_handle);
        p = pool_read ? pool_of(pool_handle) : NULL;
        if (p != NULL && (!p->used || p->guest != pool)) p = NULL;
        if (cb == NULL) {
            nvn_table_leave();
            if (spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x): no live command buffer handle; refused\n",
                    (unsigned)guest);
            RET(0u);
            return;
        }
        if (p != NULL && p->used && soffset >= 0 && p->storage != 0u && p->storage <= UINT32_MAX) {
            uint64_t off = (uint64_t)(uint32_t)soffset;
            if (off <= p->size && (uint64_t)size <= p->size - off && off <= UINT32_MAX &&
                p->storage + off <= UINT32_MAX &&
                (uint64_t)size <= MHGU_AOT_GUEST_LIMIT - p->storage - off) {
                mem = p->storage + off;
                ok = check_span((uint32_t)mem, size, MHGU_AOT_PERM_W, true);
            }
        }
        if (!ok) {
            cb->recording_failed = true;
            nvn_table_leave();
            if (spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x, pool %08x, offset %d, size %u): the pool "
                    "storage/offset/size is not a writable bounded guest span; refused\n",
                    (unsigned)guest, (unsigned)pool, (int)soffset, (unsigned)size);
            RET(0u);
            return;
        }
        cb->mem = mem;
        cb->mem_size = size;
        cb->mem_used = 0u;
        new_mem = (uint32_t)mem;
    }
    nvn_table_leave();
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x, pool %08x, offset %u, size %u) -> command memory at "
            "%08x; accounted only, no command bytes are written\n", (unsigned)guest, (unsigned)pool,
            (unsigned)offset, (unsigned)size, (unsigned)new_mem);
    RET(0u);
}


// void nvnCommandBufferAddControlMemory(NVNcommandBuffer *, void *, size_t): stored as protocol state (the
// reference ignores it as well: its control memory is the game's, and it encodes nothing into it).
HLE_FUNC("nvnCommandBufferAddControlMemory", nvn_command_buffer_add_control_memory) {
    uint32_t guest = ARG(0), memory = ARG(1), size = ARG(2), cmd_handle = 0u;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferAddControlMemory(%08x): no readable command buffer\n", (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnCmdBuf *live = cmd_live_locked(cmd_handle, guest);
        if (live != NULL) {
            live->ctrl_mem = memory;
            live->ctrl_mem_size = size;
        }
    }
    nvn_table_leave();
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferAddControlMemory(%08x, %08x, %u): stored; this build writes no control "
            "stream\n", (unsigned)guest, (unsigned)memory, (unsigned)size);
    RET(0u);
}

// void nvnCommandBufferSetMemoryCallback(NVNcommandBuffer *, NVNcommandBufferMemoryCallback): stored as protocol
// state.  This build never fills command memory, so the callback is never invoked.
HLE_FUNC("nvnCommandBufferSetMemoryCallback", nvn_command_buffer_set_memory_callback) {
    uint32_t guest = ARG(0), callback = ARG(1), cmd_handle = 0u;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetMemoryCallback(%08x): no readable command buffer\n", (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) cb->callback = callback;
    }
    nvn_table_leave();
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetMemoryCallback(%08x, %08x): stored; this build never fills command "
            "memory, so it is not invoked\n", (unsigned)guest, (unsigned)callback);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetMemoryCallbackData", nvn_command_buffer_set_memory_callback_data) {
    uint32_t guest = ARG(0), data = ARG(1), cmd_handle = 0u;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetMemoryCallbackData(%08x): no readable command buffer\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) cb->callback_data = data;
    }
    nvn_table_leave();
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetMemoryCallbackData(%08x, %08x): stored as the callback's fourth argument\n",
            (unsigned)guest, (unsigned)data);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferBeginRecording", nvn_command_buffer_begin_recording) {
    uint32_t guest = ARG(0), cmd_handle = 0u;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBeginRecording(%08x): no readable command buffer\n", (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb == NULL || cb->recording) {
            if (cb != NULL) cb->recording_failed = true;
            nvn_table_leave();
            if (spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferBeginRecording(%08x): nested/duplicate Begin; refused\n",
                    (unsigned)guest);
            RET(0u);
            return;
        }
        cb->recording = true;
        cb->recording_failed = false;
        cb->mem_used = 0u;
        cb->start = 0u;
        cmd_sampler_clear_locked(cb);
        nvn_title_gui_rt_clear_locked(cb);
        nvn_title_gui_fixed_clear_locked(cb);
    }
    nvn_table_leave();
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBeginRecording(%08x): recording state set; no command bytes are written\n",
            (unsigned)guest);
    RET(0u);
}


// NVNcommandHandle nvnCommandBufferEndRecording(NVNcommandBuffer *): the reference appends CMD_END and returns
// the guest address of the first record.  On any failure this returns 0 instead of a valid-looking half list.
HLE_FUNC("nvnCommandBufferEndRecording", nvn_command_buffer_end_recording) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    uint64_t start = 0u;
    bool ok = false;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferEndRecording(%08x): no readable command buffer; answering 0\n",
                (unsigned)guest);
        RET64(0u);
        return;
    }
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb == NULL || !cb->recording) {
            if (cb != NULL) cb->recording_failed = true;
            nvn_table_leave();
            RET64(0u);
            return;
        }
        if (!cb->recording_failed && cb->mem != 0u) {
            g_cmd_handle_seq++;
            if (g_cmd_handle_seq == 0u) g_cmd_handle_seq = 1u;
            start = 0x10000u + (uint64_t)g_cmd_handle_seq * 8u;
            cb->start = start;
            ok = true;
        }
        cb->recording = false;
    }
    nvn_table_leave();
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferEndRecording(%08x): %s%08llx; no command list is encoded in this build\n",
            (unsigned)guest, ok ? "opaque command handle " : "no valid command handle; would have been ",
            (unsigned long long)(ok ? start : 0u));
    RET64(ok ? start : 0u);
}


HLE_FUNC("nvnCommandBufferGetCommandMemorySize", nvn_command_buffer_get_command_memory_size) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = (uint32_t)cb->mem_size;
        }
        nvn_table_leave();
    }
    RET(out);
}

HLE_FUNC("nvnCommandBufferGetCommandMemoryUsed", nvn_command_buffer_get_command_memory_used) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = (uint32_t)cb->mem_used;
        }
        nvn_table_leave();
    }
    RET(out);
}

HLE_FUNC("nvnCommandBufferGetCommandMemoryFree", nvn_command_buffer_get_command_memory_free) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL && cb->mem_size > cb->mem_used) out = (uint32_t)(cb->mem_size - cb->mem_used);
        }
        nvn_table_leave();
    }
    RET(out);
}


HLE_FUNC("nvnCommandBufferGetControlMemorySize", nvn_command_buffer_get_control_memory_size) {
    tally(FAM_CMDBUF);
    RET(0x10000u);
}
HLE_FUNC("nvnCommandBufferGetControlMemoryUsed", nvn_command_buffer_get_control_memory_used) {
    tally(FAM_CMDBUF);
    RET(0u);
}
HLE_FUNC("nvnCommandBufferGetControlMemoryFree", nvn_command_buffer_get_control_memory_free) {
    tally(FAM_CMDBUF);
    RET(0x10000u);
}
HLE_FUNC("nvnCommandBufferIsRecording", nvn_command_buffer_is_recording) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = cb->recording ? 1u : 0u;
        }
        nvn_table_leave();
    }
    RET(out);
}
HLE_FUNC("nvnCommandBufferGetMemoryCallback", nvn_command_buffer_get_memory_callback) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = cb->callback;
        }
        nvn_table_leave();
    }
    RET(out);
}
HLE_FUNC("nvnCommandBufferGetMemoryCallbackData", nvn_command_buffer_get_memory_callback_data) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = cb->callback_data;
        }
        nvn_table_leave();
    }
    RET(out);
}
HLE_FUNC("nvnCommandBufferSetCommandMemoryCallbackEnabled", nvn_command_buffer_set_memory_callback_enabled) {
    tally(FAM_CMDBUF);
    RET(0u);
}
HLE_FUNC("nvnCommandBufferSetDebugLabel", nvn_command_buffer_set_debug_label) {
    tally(FAM_CMDBUF);
    RET(0u);
}
HLE_FUNC("nvnCommandBufferGetCopyRowStride", nvn_command_buffer_get_copy_row_stride) {
    tally(FAM_CMDBUF);
    RET(0u);
}
HLE_FUNC("nvnCommandBufferGetCopyImageStride", nvn_command_buffer_get_copy_image_stride) {
    tally(FAM_CMDBUF);
    RET(0u);
}

// void nvnCommandBufferClearColor(NVNcommandBuffer *, int, const float *, int), with the i/ui/discard variants:
// the arguments are read for the protocol call and the entry returns.  No clear is encoded or executed.
static void nvn_command_buffer_clear_color_common(Cpu *c, uint32_t guest, uint32_t index_raw,
                                                  uint32_t color, uint32_t mask, uint32_t mode,
                                                  bool read_color) {
    int32_t index = (int32_t)index_raw;
    uint32_t bits[4] = {0u, 0u, 0u, 0u};
    uint32_t handle = 0u;
    bool read_ok = false;

    (void)c;
    (void)guest_u32(guest, &handle);
    if (read_color && color != 0u)
        read_ok = guest_span(color, 16u, MHGU_AOT_PERM_R) &&
                  mhgu_aot_read(color, 16u, bits).status == MHGU_AOT_OK;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferClearColor(mode %u, index %d, colour %08x [%s], mask %#x): protocol no-op; "
            "no clear is encoded or executed\n", (unsigned)mode, (int)index, (unsigned)color,
            read_color ? (read_ok ? "read" : "not read") : "not read", (unsigned)mask);
}

HLE_FUNC("nvnCommandBufferClearColor", nvn_command_buffer_clear_color) {
    tally(FAM_CMDBUF);
    nvn_command_buffer_clear_color_common(c, ARG(0), ARG(1), ARG(2), ARG(3), 0u, true);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferClearColori", nvn_command_buffer_clear_colori) {
    tally(FAM_CMDBUF);
    nvn_command_buffer_clear_color_common(c, ARG(0), ARG(1), ARG(2), ARG(3), 1u, true);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferClearColorui", nvn_command_buffer_clear_colorui) {
    tally(FAM_CMDBUF);
    nvn_command_buffer_clear_color_common(c, ARG(0), ARG(1), ARG(2), ARG(3), 2u, true);
    RET(0u);
}

// void nvnCommandBufferDiscardColor(NVNcommandBuffer *, int): same protocol no-op with mask 0xF.
HLE_FUNC("nvnCommandBufferDiscardColor", nvn_command_buffer_discard_color) {
    tally(FAM_CMDBUF);
    nvn_command_buffer_clear_color_common(c, ARG(0), ARG(1), 0u, 0xFu, 0u, false);
    RET(0u);
}

// void nvnCommandBufferClearDepthStencil(NVNcommandBuffer *, float, int, int, int): signature "ifiii", so the
// depth float is in s0 and r1/r2/r3 carry depthMask/stencil/stencilMask.  The arguments are read and the call
// returns; no clear is encoded or executed.
HLE_FUNC("nvnCommandBufferClearDepthStencil", nvn_command_buffer_clear_depth_stencil) {
    uint32_t guest = ARG(0);
    uint32_t depth_mask = ARG(1), stencil = ARG(2), mask = ARG(3);
    float depth = ARGF(0);

    tally(FAM_CMDBUF);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferClearDepthStencil(%08x, depth %f, depth mask %u, stencil %u, stencil mask "
            "%u): protocol no-op; no clear is encoded or executed\n", (unsigned)guest, (double)depth,
            (unsigned)depth_mask, (unsigned)stencil, (unsigned)mask);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetViewport", nvn_command_buffer_set_viewport) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    int32_t x = (int32_t)ARG(1), y = (int32_t)ARG(2), w = (int32_t)ARG(3), h = (int32_t)STK(0);
    bool found = false;

    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) {
            cb->viewport[0] = x;
            cb->viewport[1] = y;
            cb->viewport[2] = w;
            cb->viewport[3] = h;
            cb->viewport_set = true;
            // The existing fields keep their original behavior; the fixed receipt uses its own
            // validity and the named int arguments, with no conversion or substitution.
            cb->fixed.viewport_valid = 1u;
            cb->fixed.viewport_x = x;
            cb->fixed.viewport_y = y;
            cb->fixed.viewport_w = w;
            cb->fixed.viewport_h = h;
            found = true;
        }
        nvn_table_leave();
    }
    if (!found && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnCommandBufferSetViewport(%08x): no live command buffer handle there; nothing stored\n",
            (unsigned)guest);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetViewport(%08x, %d, %d, %d, %d): protocol state only\n", (unsigned)guest,
            (int)x, (int)y, (int)w, (int)h);
    RET(0u);
}


HLE_FUNC("nvnCommandBufferSetScissor", nvn_command_buffer_set_scissor) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    int32_t x = (int32_t)ARG(1), y = (int32_t)ARG(2), w = (int32_t)ARG(3), h = (int32_t)STK(0);
    bool found = false;

    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) {
            cb->scissor[0] = x;
            cb->scissor[1] = y;
            cb->scissor[2] = w;
            cb->scissor[3] = h;
            cb->scissor_set = true;
            cb->fixed.scissor_valid = 1u;
            cb->fixed.scissor_x = x;
            cb->fixed.scissor_y = y;
            cb->fixed.scissor_w = w;
            cb->fixed.scissor_h = h;
            found = true;
        }
        nvn_table_leave();
    }
    if (!found && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnCommandBufferSetScissor(%08x): no live command buffer handle there; nothing stored\n",
            (unsigned)guest);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetScissor(%08x, %d, %d, %d, %d): protocol state only\n", (unsigned)guest,
            (int)x, (int)y, (int)w, (int)h);
    RET(0u);
}


// void nvnCommandBufferBindVertexBuffer(NVNcommandBuffer *, int, NVNbufferAddress, size_t): the reference
// signature is "iili", so r0 is the command buffer, r1 the index, the 64-bit address is the even/odd pair
// r2:r3, and size_t (32-bit in the guest ABI) is stack word 0 only.  The address and size are stored complete;
// a zero/short address keeps the raw size and is marked unresolved, leaving every other stream untouched.
HLE_FUNC("nvnCommandBufferBindVertexBuffer", nvn_command_buffer_bind_vertex_buffer) {
    uint32_t guest = ARG(0), index = ARG(1), cmd_handle = 0u, resolved;
    uint64_t address = ARG64(2);
    uint64_t size = (uint64_t)STK(0);
    bool cmd_read, live = false, first_call = NVN_ONCE();

    tally(FAM_CMDBUF);
    if (index >= NVN_MAX_VSTREAMS) {
        cmd_mark_failed_guest(guest);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffer: stream %u is past NVN's %u-stream bound; refused\n",
                (unsigned)index, (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    resolved = vertex_span_resolved(address, size) ? 1u : 0u;
    cmd_read = guest_u32(guest, &cmd_handle);
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            cb->vb[index].address = address;
            cb->vb[index].size = size;
            cb->vb[index].resolved = resolved;
            cb->vb[index].reserved = 0u;
            if (index + 1u > cb->streams) cb->streams = index + 1u;
            live = true;
        }
    }
    nvn_table_leave();
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffer(%08x): the command buffer changed/finalized; nothing "
                "stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindVertexBuffer(%08x, stream %u, address %016llx, size %llu, resolved "
            "%u): protocol state only\n", (unsigned)guest, (unsigned)index, (unsigned long long)address,
            (unsigned long long)size, (unsigned)resolved);
    RET(0u);
}

// void nvnCommandBufferBindVertexBuffers(NVNcommandBuffer *, int, int, const NVNbufferRange *): NVNbufferRange is
// {u64 address, u64 size}, 16 bytes per stream.  The whole guest array is copied into one bounded local array
// before the lock; a short/unreadable array or an out-of-range first/count rejects the whole call and changes no
// slot.  A successful call commits exactly [first, first+count) under one lock, with each full address and size.
HLE_FUNC("nvnCommandBufferBindVertexBuffers", nvn_command_buffer_bind_vertex_buffers) {
    uint32_t guest = ARG(0), ranges = ARG(3), cmd_handle = 0u, bytes = 0u, high_water = 0u;
    int32_t first_index = (int32_t)ARG(1), count = (int32_t)ARG(2);
    NvnVertexBuffer local[NVN_MAX_VSTREAMS];
    uint64_t raw_ranges[NVN_MAX_VSTREAMS * 2u];  // guest NVNbufferRange is exactly {u64 address, u64 size}
    bool cmd_read, live = false, first_call = NVN_ONCE();

    memset(local, 0, sizeof local);
    memset(raw_ranges, 0, sizeof raw_ranges);
    tally(FAM_CMDBUF);
    if (first_index < 0 || count < 0 || count > (int32_t)NVN_MAX_VSTREAMS ||
        (uint64_t)(uint32_t)first_index + (uint64_t)(uint32_t)count > (uint64_t)NVN_MAX_VSTREAMS) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffers(%08x, first %d, count %d): [first, first+count) must lie "
                "in 0..%u; refused\n", (unsigned)guest, (int)first_index, (int)count,
                (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    if (count != 0) {
        bytes = (uint32_t)count * 16u;
        if (ranges == 0u || !guest_span(ranges, bytes, MHGU_AOT_PERM_R) ||
            mhgu_aot_read(ranges, bytes, raw_ranges).status != MHGU_AOT_OK) {
            cmd_mark_failed_guest(guest);
            if (first_call || spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferBindVertexBuffers(%08x, first %d, count %d, ranges %08x): the whole "
                    "%u-byte range array is not readable through the bridge; refused\n", (unsigned)guest,
                    (int)first_index, (int)count, (unsigned)ranges, (unsigned)bytes);
            RET(0u);
            return;
        }
        for (uint32_t i = 0; i < (uint32_t)count; i++) {
            local[i].address = raw_ranges[2u * i];
            local[i].size = raw_ranges[2u * i + 1u];
            local[i].resolved = vertex_span_resolved(local[i].address, local[i].size) ? 1u : 0u;
            local[i].reserved = 0u;
        }
    }
    cmd_read = guest_u32(guest, &cmd_handle);
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            for (uint32_t i = 0; i < (uint32_t)count; i++) cb->vb[(uint32_t)first_index + i] = local[i];
            if (count != 0 && (uint32_t)(first_index + count) > cb->streams)
                cb->streams = (uint32_t)(first_index + count);
            high_water = cb->streams;
            live = true;
        }
    }
    nvn_table_leave();
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffers(%08x): the command buffer changed/finalized; nothing "
                "stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindVertexBuffers(%08x, first %d, count %d, ranges %08x): stored %d stream "
            "range(s) with full address/size; high-water mark %u\n", (unsigned)guest, (int)first_index,
            (int)count, (unsigned)ranges, (int)count, (unsigned)high_water);
    RET(0u);
}


// void nvnCommandBufferBindVertexAttribFormat(NVNcommandBuffer *, int, const NVNvertexAttribFormat *): NOT in the
// reference, and no NVNvertexAttribFormat layout is available.  This non-authoritative entry point changes
// nothing rather than guessing.  The title's real path is nvnCommandBufferBindVertexAttribState below.
HLE_FUNC("nvnCommandBufferBindVertexAttribFormat", nvn_command_buffer_bind_vertex_attrib_format) {
    uint32_t guest = ARG(0), count = ARG(1), state = ARG(2);

    tally(FAM_CMDBUF);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindVertexAttribFormat(%08x, %u attribute(s), %08x): layout unavailable; "
            "refused rather than pairing a count with unknown state\n", (unsigned)guest, (unsigned)count,
            (unsigned)state);
    cmd_mark_failed_guest(guest);
    RET(0u);
}

// void nvnCommandBufferBindVertexAttribState(NVNcommandBuffer *, int, const NVNvertexAttribState *): the
// reference copies count * 4 raw bytes of packed attribute state.  The whole guest array is read into a bounded
// local buffer before the lock; a bad count or a short/unreadable array rejects the whole call.  On success one
// lock commits [0,count) and clears the historical slots above count.  count 0 is the reference's replacement
// form, not a no-op: it clears the active count and every raw slot.
HLE_FUNC("nvnCommandBufferBindVertexAttribState", nvn_command_buffer_bind_vertex_attrib_state) {
    uint32_t guest = ARG(0), state = ARG(2), cmd_handle = 0u;
    int32_t count = (int32_t)ARG(1);
    uint32_t raw[NVN_MAX_VSTREAMS];
    bool cmd_read, live = false, first_call = NVN_ONCE();

    memset(raw, 0, sizeof raw);
    tally(FAM_CMDBUF);
    if (count < 0 || count > (int32_t)NVN_MAX_VSTREAMS) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x, count %d): count must be 0..%u; refused\n",
                (unsigned)guest, (int)count, (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    if (count != 0 &&
        (state == 0u || !guest_span(state, (uint32_t)count * 4u, MHGU_AOT_PERM_R) ||
         mhgu_aot_read(state, (uint32_t)count * 4u, raw).status != MHGU_AOT_OK)) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x, count %d, state %08x): the whole %u-byte "
                "state array is not readable through the bridge; refused\n", (unsigned)guest,
                (int)count, (unsigned)state, (unsigned)((uint32_t)count * 4u));
        RET(0u);
        return;
    }
    cmd_read = guest_u32(guest, &cmd_handle);
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            for (uint32_t i = 0; i < (uint32_t)count; i++) cb->attrib_state[i] = raw[i];
            for (uint32_t i = (uint32_t)count; i < NVN_MAX_VSTREAMS; i++) cb->attrib_state[i] = 0u;
            cb->attribs = (uint32_t)count;
            live = true;
        }
    }
    nvn_table_leave();
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x): the command buffer changed/finalized; "
                "nothing stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x, count %d, state %08x): stored raw packed "
            "word(s); slots >= count cleared\n", (unsigned)guest, (int)count, (unsigned)state);
    RET(0u);
}

// void nvnCommandBufferBindVertexStreamState(NVNcommandBuffer *, int, const NVNvertexStreamState *): the
// reference copies count * 8 bytes, {stride u32, divisor u32}.  The same whole-array, one-lock commit rule as
// the attribute bind applies; count 0 clears the active count and all 16 raw stream slots.
HLE_FUNC("nvnCommandBufferBindVertexStreamState", nvn_command_buffer_bind_vertex_stream_state) {
    uint32_t guest = ARG(0), state = ARG(2), cmd_handle = 0u;
    int32_t count = (int32_t)ARG(1);
    NvnVertexStream raw[NVN_MAX_VSTREAMS];
    bool cmd_read, live = false, first_call = NVN_ONCE();

    memset(raw, 0, sizeof raw);
    tally(FAM_CMDBUF);
    if (count < 0 || count > (int32_t)NVN_MAX_VSTREAMS) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexStreamState(%08x, count %d): count must be 0..%u; refused\n",
                (unsigned)guest, (int)count, (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    if (count != 0 &&
        (state == 0u || !guest_span(state, (uint32_t)count * 8u, MHGU_AOT_PERM_R) ||
         mhgu_aot_read(state, (uint32_t)count * 8u, raw).status != MHGU_AOT_OK)) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexStreamState(%08x, count %d, state %08x): the whole %u-byte "
                "stream array is not readable through the bridge; refused\n", (unsigned)guest,
                (int)count, (unsigned)state, (unsigned)((uint32_t)count * 8u));
        RET(0u);
        return;
    }
    cmd_read = guest_u32(guest, &cmd_handle);
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            for (uint32_t i = 0; i < (uint32_t)count; i++) cb->stream[i] = raw[i];
            for (uint32_t i = (uint32_t)count; i < NVN_MAX_VSTREAMS; i++) {
                cb->stream[i].stride = 0u;
                cb->stream[i].divisor = 0u;
            }
            cb->stream_count = (uint32_t)count;
            live = true;
        }
    }
    nvn_table_leave();
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexStreamState(%08x): the command buffer changed/finalized; "
                "nothing stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindVertexStreamState(%08x, count %d, state %08x): stored raw "
            "stride/divisor word(s); slots >= count cleared\n", (unsigned)guest, (int)count, (unsigned)state);
    RET(0u);
}

// void nvnCommandBufferBindElementBuffer(NVNcommandBuffer *, NVNbufferAddress): not in the reference, which passes
// the index buffer per draw (DrawElements' fifth argument).  It is one 64-bit address in the even/odd pair r2:r3
// after the command-buffer pointer (r1 padding).  The full value is stored as protocol state but has no consumer
// in this build; a non-zero high word is marked unresolved rather than truncated.  It is never substituted for a
// missing DrawElements index argument.
HLE_FUNC("nvnCommandBufferBindElementBuffer", nvn_command_buffer_bind_element_buffer) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    uint64_t address = ARG64(2);
    uint32_t resolved = vertex_span_resolved(address, 1u) ? 1u : 0u;
    bool cmd_read, live = false, first_call = NVN_ONCE();

    tally(FAM_CMDBUF);
    cmd_read = guest_u32(guest, &cmd_handle);
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            cb->ib_addr = gpu_addr(address, "nvnCommandBufferBindElementBuffer");
            cb->ib_addr64 = address;
            cb->ib_resolved = resolved;
            live = true;
        }
    }
    nvn_table_leave();
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindElementBuffer(%08x): the command buffer changed/finalized; nothing "
                "stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindElementBuffer(%08x, address %016llx, summary %08x, resolved %u): "
            "not in the reference; unsupported\n", (unsigned)guest, (unsigned long long)address,
            (unsigned)(uint32_t)address, (unsigned)resolved);
    cmd_mark_failed_guest(guest);
    RET(0u);
}

// void nvnCommandBufferBindProgram(NVNcommandBuffer *, NVNprogram *, NVNshaderStageBits): the program pointer is
// the second argument and the stage mask is the third.  The guest program identity and the live host handle are
// validated and stored as protocol state; no host pointer enters guest memory and no shader is compiled.
HLE_FUNC("nvnCommandBufferBindProgram", nvn_command_buffer_bind_program) {
    uint32_t guest = ARG(0), program = ARG(1), stage_mask = ARG(2);
    uint32_t cmd_handle = 0u, program_handle = 0u;
    uint64_t program_id = 0u;
    NvnCmdBuf *cb = NULL;
    bool valid = (stage_mask & ~((1u << NVN_PROG_STAGES) - 1u)) == 0u;

    tally(FAM_CMDBUF);
    if (valid && program != 0u && !guest_u32(program, &program_handle)) valid = false;
    nvn_table_enter();
    if (valid) {
        if (guest_u32(guest, &cmd_handle)) cb = cmd_of(cmd_handle);
        if (cb == NULL || !cb->used || cb->guest != guest) {
            valid = false;
        } else if (program != 0u) {
            NvnProgram *p = prog_of(program_handle);
            if (p == NULL || !p->used || p->guest != program)
                valid = false;
            else
                program_id = p->id;
        }
        if (valid) cb->program = program;
    }
    nvn_table_leave();
    if (!valid) {
        cmd_mark_failed_guest(guest);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindProgram(%08x, mask %#x, program %08x): invalid mask or no live "
                "program/cmdbuf; refused\n", (unsigned)guest, (unsigned)stage_mask, (unsigned)program);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindProgram(%08x, stage mask %#x, program %08x): guest identity and handle "
            "%u, id %llu stored; not compiled\n", (unsigned)guest, (unsigned)stage_mask, (unsigned)program,
            (unsigned)program_handle, (unsigned long long)program_id);
    RET(0u);
}


// void nvnCommandBufferBindUniformBuffer(NVNcommandBuffer *, int stage, int index, NVNbufferAddress,
// size_t): the reference signature is "iiili" (cmdbuf.c:132).  r0/r1/r2 carry cmd/stage/index; the 64-bit
// address forces the next even register pair, so r3 is the padding word and the address is stack words 0:1;
// the 32-bit size is stack word 2.  The arguments are validated and read; the bind is a protocol no-op.
HLE_FUNC("nvnCommandBufferBindUniformBuffer", nvn_command_buffer_bind_uniform_buffer) {
    uint32_t guest = ARG(0), stage = ARG(1), cmd_handle = 0u;
    int32_t index = (int32_t)ARG(2);
    uint64_t address = ((uint64_t)STK(1) << 32) | STK(0);
    uint64_t size = (uint64_t)STK(2);

    tally(FAM_CMDBUF);
    if (stage >= NVN_UBO_STAGES || index < 0 || index >= (int32_t)NVN_UBO_SLOTS) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE() || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindUniformBuffer(%08x, stage %u, index %d): stage must be 0..%u and "
                "index 0..%u; refused\n", (unsigned)guest, (unsigned)stage, (int)index,
                (unsigned)(NVN_UBO_STAGES - 1u), (unsigned)(NVN_UBO_SLOTS - 1u));
        RET(0u);
        return;
    }
    (void)guest_u32(guest, &cmd_handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindUniformBuffer(%08x, stage %u, index %d, address %016llx, size %llu): "
            "protocol no-op\n", (unsigned)guest, (unsigned)stage, (int)index, (unsigned long long)address,
            (unsigned long long)size);
    RET(0u);
}


// void nvnCommandBufferBindUniformBuffers(NVNcommandBuffer *, int stage, int first, int count,
// const NVNbufferRange *ranges): all five arguments are 32-bit (cmdbuf.c:131), so the range-array pointer is
// stack word 0.  Each NVNbufferRange is exactly {u64 address, u64 size}; a bad stage/count or a short array is
// refused, and a valid call is a protocol no-op.
HLE_FUNC("nvnCommandBufferBindUniformBuffers", nvn_command_buffer_bind_uniform_buffers) {
    uint32_t guest = ARG(0), stage = ARG(1);
    int32_t first = (int32_t)ARG(2), count = (int32_t)ARG(3);
    uint32_t ranges = STK(0), cmd_handle = 0u;

    tally(FAM_CMDBUF);
    if (stage >= NVN_UBO_STAGES || first < 0 || count < 0 ||
        (uint64_t)(uint32_t)first + (uint64_t)(uint32_t)count > (uint64_t)NVN_UBO_SLOTS) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE() || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindUniformBuffers(%08x, stage %u, first %d, count %d): stage must be "
                "0..%u and [first, first+count) must lie in 0..%u; refused\n", (unsigned)guest,
                (unsigned)stage, (int)first, (int)count, (unsigned)(NVN_UBO_STAGES - 1u),
                (unsigned)NVN_UBO_SLOTS);
        RET(0u);
        return;
    }
    if (count != 0) {
        uint32_t bytes = (uint32_t)count * 16u;
        if (ranges == 0u || !guest_span(ranges, bytes, MHGU_AOT_PERM_R)) {
            cmd_mark_failed_guest(guest);
            if (NVN_ONCE() || spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferBindUniformBuffers(%08x, stage %u, first %d, count %d, ranges "
                    "%08x): the whole %u-byte range array is not readable; refused\n", (unsigned)guest,
                    (unsigned)stage, (int)first, (int)count, (unsigned)ranges, (unsigned)bytes);
            RET(0u);
            return;
        }
    }
    (void)guest_u32(guest, &cmd_handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindUniformBuffers(%08x, stage %u, first %d, count %d, ranges %08x): "
            "protocol no-op\n", (unsigned)guest, (unsigned)stage, (int)first, (int)count, (unsigned)ranges);
    RET(0u);
}


// void nvnCommandBufferSetTexturePool(NVNcommandBuffer *, const NVNtexturePool *): the command buffer and the
// pool's opaque +0 word are read; retain only the active pool generation for title extraction.
HLE_FUNC("nvnCommandBufferSetTexturePool", nvn_command_buffer_set_texture_pool) {
    uint32_t guest = ARG(0), pool_guest = ARG(1), pool_handle = 0u, cmd_handle = 0u;
    bool readable = pool_guest == 0u || guest_u32(pool_guest, &pool_handle);
    bool live = false;

    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        live = cb != NULL;
        if (cb) {
            NvnTexPool *pool = readable && cb->recording ? texpool_of(pool_handle) : NULL;
            if (pool && pool->guest != pool_guest) pool = NULL;
            cb->title_pool_handle = pool ? pool_handle : 0u;
            cb->title_pool_generation = pool ? pool->title_generation : 0u;
        }
        nvn_table_leave();
    }
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetTexturePool(%08x): the command buffer changed/finalized; nothing "
                "stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (pool_guest != 0u && !readable) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetTexturePool(%08x, %08x): opaque pool handle %08x (%s); title observation\n",
            (unsigned)guest, (unsigned)pool_guest, (unsigned)pool_handle,
            readable ? "read from the object's +0 word" : "no pool object");
    RET(0u);
}


// void nvnCommandBufferSetSamplerPool(NVNcommandBuffer *, const NVNsamplerPool *): the command buffer and the
// sampler pool's opaque +0 word are read; the call still encodes no command stream.  This build keeps only the
// reviewed recording observation of that pool's live guest/handle/generation identity and parent lifetime.
HLE_FUNC("nvnCommandBufferSetSamplerPool", nvn_command_buffer_set_sampler_pool) {
    uint32_t guest = ARG(0), pool_guest = ARG(1), pool_handle = 0u, cmd_handle = 0u;
    bool readable = pool_guest == 0u || guest_u32(pool_guest, &pool_handle);
    bool live = false;

    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) {
            // Store only a fully checked pool identity.  A null, unreadable, non-live or
            // parent-dead pool clears it; the fragment handle is left to be resolved
            // against the new pool or rejected as unknown.
            cmd_sampler_bind_pool_locked(cb, pool_guest, pool_handle, readable);
            live = true;
        }
        nvn_table_leave();
    }
    if (!live) {
        RET(0u);
        return;
    }
    if (pool_guest != 0u && !readable) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetSamplerPool(%08x, %08x): opaque pool handle %08x; protocol no-op\n",
            (unsigned)guest, (unsigned)pool_guest, (unsigned)pool_handle);
    RET(0u);
}


// ---- exact original SetRenderTargets / acquired-window observation --------------------------------------
// The title path reaches the NVN HLE through 0xdc1200 blx, so only LR 0xdc1204 is captured.  The
// original register/stack mapping is: r0 command buffer, r1 raw packed nonnull count, r2 colors
// (NVNtexture*[]), r3 views (NVNtextureView*[]), stack word 0 depth texture and word 1 depthView
// (pin: title-gui-render-target-wire-v1: 0xdc11f4 stores depth/depthView, 0xdc11f8 builds the
// r2 colors array at sp+0x14, 0xdc11e8 builds the r3 views array at sp+0x54, 0xdc1200 blx).
// No acceptance, poison or return value is changed here; the existing HLE still decides both.

static bool nvn_title_gui_rt_prefix(uint32_t guest, uint8_t *dst) {
    mhgu_aot_result r;

    if (guest == 0u || dst == NULL) return false;
    if (!guest_span(guest, TITLE_GUI_VIEW_PREFIX_BYTES, MHGU_AOT_PERM_R)) return false;
    r = mhgu_aot_read(guest, TITLE_GUI_VIEW_PREFIX_BYTES, dst);
    return r.status == MHGU_AOT_OK && r.bytes_completed == TITLE_GUI_VIEW_PREFIX_BYTES;
}

// Read the exact call's raw values outside g_lock, resolve the guest texture handle there, then
// store only value copies/host table identities under g_lock.  A read failure leaves valid=0 but
// the raw n/pointers still describe the wire attempt; it does not change the HLE's refusal.
static void nvn_title_gui_rt_observe(uint32_t guest, uint32_t cmd_handle, uint32_t n_raw,
                                     uint32_t colors, uint32_t views,
                                     const uint32_t *raw_colors, bool colors_read,
                                     const uint32_t *raw_views, bool views_read,
                                     uint32_t depth, uint32_t depth_view) {
    NvnRtObservation obs;
    uint32_t color_handle = 0u, depth_handle = 0u;
    uint32_t readable = n_raw <= TITLE_GUI_RT_COLORS ? n_raw : 0u;
    bool wire = n_raw <= TITLE_GUI_RT_COLORS;

    memset(&obs, 0, sizeof obs);
    obs.n = n_raw;
    obs.colors = colors;
    obs.views = views;
    obs.depth = depth;
    obs.depth_view = depth_view;
    if (readable > 0u) {
        if (colors == 0u || !colors_read) {
            wire = false;
        } else {
            obs.first_color = raw_colors[0];
        }
        if (views != 0u) {
            if (!views_read) wire = false;
            else obs.first_view = raw_views[0];
        }
    }
    obs.valid = wire ? 1u : 0u;
    // Round-3 diagnostic: this is the LR-0xDC1204 observation point itself, so the printed n/wire
    // are exactly what gate2's RT check will later read back.  Observation only.
    g_rt_obs_diag++;
    if (MHGU_VERBOSE_PROBES && (g_rt_obs_diag <= 8u || (g_rt_obs_diag & 63u) == 0u))
        LOG("[nvn-diag] rt_observe #%u n %u wire %u colors %08x views %08x first_color %08x "
            "depth %08x depthView %08x colors_read %u views_read %u\n",
            (unsigned)g_rt_obs_diag, (unsigned)n_raw, (unsigned)obs.valid, (unsigned)colors,
            (unsigned)views, (unsigned)obs.first_color, (unsigned)depth, (unsigned)depth_view,
            (unsigned)colors_read, (unsigned)views_read);
    if (obs.first_view != 0u && nvn_title_gui_rt_prefix(obs.first_view, obs.first_view_prefix))
        obs.first_view_valid = 1u;
    if (depth_view != 0u && nvn_title_gui_rt_prefix(depth_view, obs.depth_view_prefix))
        obs.depth_view_valid = 1u;
    if (obs.first_color != 0u && guest_u32(obs.first_color, &color_handle)) { /* recorded below */ }
    if (depth != 0u && guest_u32(depth, &depth_handle)) { /* recorded below */ }

    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_handle != 0u ? cmd_live_locked(cmd_handle, guest) : NULL;
        // Only the current recording owns a RT observation.  A later SetRenderTargets without
        // an active recording clears the old value and stores nothing (the caller already
        // cleared it); a recording_failed view refusal still stores, because recording remains
        // active and its raw wire receipt is reported without any draw acceptance.
        if (cb != NULL && cb->recording) {
            NvnRtObservation stored = obs;
            if (color_handle != 0u) {
                NvnTexture *t = tex_of(color_handle);
                if (t != NULL && t->used && t->guest == obs.first_color) {
                    stored.color_handle = color_handle;
                    stored.color_guest = t->guest;
                    stored.color_id = t->id;
                }
            }
            if (depth_handle != 0u) {
                NvnTexture *t = tex_of(depth_handle);
                if (t != NULL && t->used && t->guest == depth) {
                    stored.depth_handle = depth_handle;
                    stored.depth_guest = t->guest;
                    stored.depth_id = t->id;
                }
            }
            cb->rt = stored;
        }
    }
    nvn_table_leave();
}

static void nvn_title_gui_texture_meta_locked(TitleGuiTextureMeta *dst, const NvnTexture *t) {
    dst->valid = 1u;
    dst->guest = t->guest;
    dst->lifetime = t->id;
    dst->target = t->target;
    dst->format = t->format;
    dst->flags = t->flags;
    dst->width = t->width;
    dst->height = t->height;
    dst->depth = t->depth;
    dst->levels = t->levels;
    dst->samples = t->samples;
    dst->swizzle[0] = t->swizzle[0];
    dst->swizzle[1] = t->swizzle[1];
    dst->swizzle[2] = t->swizzle[2];
    dst->swizzle[3] = t->swizzle[3];
    dst->depth_stencil_mode = t->depth_stencil_mode;
}

// Copy the current recording's RT wire values and revalidate the NvnTexture handle/id and parent
// lifetime under g_lock.  No guest read and no table scan happens here.
static void nvn_title_gui_rt_copy_locked(TitleGuiRenderTarget *dst, const NvnRtObservation *src) {
    memset(dst, 0, sizeof *dst);
    dst->valid = src->valid;
    dst->n = src->n;
    dst->colors = src->colors;
    dst->views = src->views;
    dst->depth = src->depth;
    dst->depth_view = src->depth_view;
    dst->first_color = src->first_color;
    dst->first_view = src->first_view;
    dst->first_view_valid = src->first_view_valid;
    memcpy(dst->first_view_prefix, src->first_view_prefix, sizeof dst->first_view_prefix);
    dst->depth_view_valid = src->depth_view_valid;
    memcpy(dst->depth_view_prefix, src->depth_view_prefix, sizeof dst->depth_view_prefix);
    if (src->color_handle != 0u) {
        NvnTexture *t = tex_of(src->color_handle);
        if (t != NULL && t->used && t->guest == src->first_color && t->id == src->color_id &&
            texture_parent_live_locked(t, NULL))
            nvn_title_gui_texture_meta_locked(&dst->color, t);
    }
    if (src->depth_handle != 0u) {
        NvnTexture *t = tex_of(src->depth_handle);
        if (t != NULL && t->used && t->guest == src->depth_guest && t->id == src->depth_id &&
            texture_parent_live_locked(t, NULL))
            nvn_title_gui_texture_meta_locked(&dst->depth_texture, t);
    }
}

// Draw-time owner is renderer+0x34100 from the exact 0xdbe9c8 consumer TLS scope.  Guest memory
// is read before the lock; only live table records and the token are checked under g_lock.
static bool nvn_title_gui_owner_for_draw(uint32_t cmd_buffer, uint32_t *owner) {
    uint32_t renderer = 0u, scope_cmd = 0u;
    uint64_t sum;

    if (!title_gui_capture_current_consumer(&renderer, &scope_cmd)) return false;
    if (renderer == 0u || scope_cmd != cmd_buffer) return false;
    sum = (uint64_t)renderer + (uint64_t)NVN_TITLE_GUI_OWNER_OFF;
    if (sum > (uint64_t)UINT32_MAX) return false;
    *owner = (uint32_t)sum;
    return true;
}

// Value-only guest reads for the acquired-window receipt.  No lock is held and no table
// record is touched: this is only a candidate key for the draw's existing final g_lock
// section.  `[low+0x3c]` must be readable and nonzero; without it the slot cannot name the
// original acquired texture and no receipt is claimed.
typedef struct {
    bool valid;
    uint32_t owner, slot, low, low_texture, window_handle;
} NvnWindowReceiptCandidate;

static void nvn_title_gui_window_candidate(uint32_t cmd_buffer, NvnWindowReceiptCandidate *cand) {
    uint32_t owner = 0u, slot = 0u, low = 0u, saved_low = 0u, saved_slot = 0u;
    uint32_t low_texture = 0u, window_handle = 0u;
    bool slot_read, low_read, saved_low_read, saved_slot_read, window_read, low_texture_read = false;

    memset(cand, 0, sizeof *cand);
    if (!nvn_title_gui_owner_for_draw(cmd_buffer, &owner)) return;
    cand->owner = owner;
    slot_read = guest_u32_add(owner, NVN_TITLE_GUI_SLOT_OFF, &slot);
    if (!slot_read) return;
    cand->slot = slot;
    if (slot >= NVN_MAX_WINDOW_TEX) return;
    low_read = guest_u32_add(owner, NVN_TITLE_GUI_LOW_TABLE_OFF + slot * 4u, &low);
    saved_low_read = guest_u32_add(owner, NVN_TITLE_GUI_LOW_SAVED_OFF, &saved_low);
    saved_slot_read = guest_u32_add(owner, NVN_TITLE_GUI_SLOT_SAVED_OFF, &saved_slot);
    window_read = guest_u32_add(owner, NVN_TITLE_GUI_WINDOW_OFF, &window_handle);
    cand->low = low;
    if (low_read && low != 0u)
        low_texture_read = guest_u32_add(low, NVN_TITLE_GUI_LOW_TEXTURE_OFF, &low_texture);
    cand->low_texture = low_texture;
    // "same nonzero low and these indices": the collection entry, the saved low and the saved slot
    // must all describe the same acquisition, and [low+0x3c] must be a real nonzero texture pointer.
    if (!low_read || !saved_low_read || !saved_slot_read || !window_read || !low_texture_read ||
        low == 0u || low_texture == 0u || saved_low != low || saved_slot != slot)
        return;
    cand->window_handle = window_handle;
    cand->valid = true;
}

// Resolve a value-only candidate against the token and live tables.  Caller holds the same
// final g_lock section that copied the RT/recording state; no guest read or lock happens here.
// The wire receipt is independent of cb->recording/recording_failed: a refused view can still
// leave a readable receipt, but it is never a draw or device-acceptance claim.
static void nvn_title_gui_window_receipt_locked(const NvnWindowReceiptCandidate *cand,
                                                TitleGuiWindowReceipt *out) {
    const NvnWindowAcquireObservation *a = &g_window_acquire;
    NvnWindow *w;
    NvnTexture *t;

    memset(out, 0, sizeof *out);
    out->owner = cand->owner;
    out->slot = cand->slot;
    out->low = cand->low;
    out->low_texture = cand->low_texture;
    if (!cand->valid) return;
    if (a->token == 0u || a->owner != cand->owner || a->slot != cand->slot ||
        a->window_handle != cand->window_handle ||
        (uint64_t)a->out_guest != (uint64_t)cand->owner + (uint64_t)NVN_TITLE_GUI_SLOT_OFF ||
        (uint64_t)a->window_guest != (uint64_t)cand->owner + (uint64_t)NVN_TITLE_GUI_WINDOW_OFF ||
        a->texture_guest == 0u || a->texture_handle == 0u)
        return;
    w = win_of(a->window_handle);
    t = tex_of(a->texture_handle);
    if (w != NULL && w->used && !w->pending_clear && w->guest == a->window_guest &&
        w->id == a->window_id && cand->slot < w->num && cand->slot < w->active &&
        w->slot_state[cand->slot] == NVN_WINDOW_SLOT_ACQUIRED &&
        w->textures[cand->slot] == a->texture_guest &&
        w->tex_handle[cand->slot] == a->texture_handle &&
        w->tex_id[cand->slot] == a->texture_id && t != NULL && t->used &&
        t->guest == a->texture_guest && t->id == a->texture_id &&
        texture_parent_live_locked(t, NULL)) {
        out->valid = 1u;
        out->acquire_token = a->token;
        out->window = a->window_guest;
        out->window_lifetime = w->id;
        out->slot = cand->slot;
        nvn_title_gui_texture_meta_locked(&out->texture, t);
    }
}


// void nvnCommandBufferSetRenderTargets(NVNcommandBuffer *, int n, const NVNtexture *const *colors,
// const NVNtextureView *const *views, const NVNtexture *depth, const NVNtextureView *depthView): all six
// arguments are 32-bit, so depth is stack word 0 and depthView stack word 1 (cmdbuf.c:175).  The accepted subset
// is the view-NULL one: views may be NULL or hold zero in every entry, and depthView must be 0.  The arrays are
// validated and read, then the call returns; no target list is stored or submitted.
HLE_FUNC("nvnCommandBufferSetRenderTargets", nvn_command_buffer_set_render_targets) {
    uint32_t guest = ARG(0), colors = ARG(2), views = ARG(3);
    uint32_t depth = STK(0), depth_view = STK(1);
    int32_t n = (int32_t)ARG(1);
    uint32_t raw_colors[NVN_RT_COLORS], raw_views[NVN_RT_COLORS];
    uint32_t cmd_handle = 0u, i;
    bool ok = true, colors_read = false, views_read = false;
    bool observe = title_gui_capture_installed();

    memset(raw_colors, 0, sizeof raw_colors);
    memset(raw_views, 0, sizeof raw_views);
    tally(FAM_CMDBUF);
    // Round-3 diagnostic: every call's n, not only the first one NVN_ONCE would ever name.  The
    // existing NVN_ONCE line below stays untouched; this is an additional bounded counter.
    g_srt_diag_total++;
    if (MHGU_VERBOSE_PROBES && (g_srt_diag_total <= 8u || (g_srt_diag_total & 63u) == 0u))
        LOG("[nvn-diag] SetRenderTargets #%u guest %08x n %d colors %08x views %08x depth %08x "
            "depthView %08x LR %08x observe %u\n",
            (unsigned)g_srt_diag_total, (unsigned)guest, (int)n, (unsigned)colors, (unsigned)views,
            (unsigned)depth, (unsigned)depth_view, (unsigned)c->r[14], (unsigned)observe);
    // Any later SetRenderTargets supersedes the previous observation, including a call from a
    // different LR or one this HLE refuses.  The clear is host-only and happens before reads;
    // without an installed observer the original HLE path is untouched.
    if (observe && guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            nvn_title_gui_rt_clear_locked(cb);
        }
        nvn_table_leave();
    }
    if (n < 0 || n > (int32_t)NVN_RT_COLORS) ok = false;
    if (ok && n != 0) {
        uint32_t bytes = (uint32_t)n * 4u;
        if (colors != 0u) {
            if (!guest_span(colors, bytes, MHGU_AOT_PERM_R) ||
                mhgu_aot_read(colors, bytes, raw_colors).status != MHGU_AOT_OK)
                ok = false;
            else
                colors_read = true;
        }
        if (ok && views != 0u) {
            if (!guest_span(views, bytes, MHGU_AOT_PERM_R) ||
                mhgu_aot_read(views, bytes, raw_views).status != MHGU_AOT_OK)
                ok = false;
            else {
                views_read = true;
                for (i = 0u; ok && i < (uint32_t)n; i++)
                    if (raw_views[i] != 0u) ok = false;
            }
        }
    }
    if (ok && depth_view != 0u) ok = false;
    if (ok && cmd_handle == 0u) (void)guest_u32(guest, &cmd_handle);
    // Record the exact original call even when the existing validation refuses it because the
    // views are nonempty or depthView is nonzero.  The observer does not alter ok, poison,
    // logging or the return value.
    // Round-3 diagnostic: count exact-LR hits separately from cmd_handle validity, so "the LR never
    // fired" and "the LR fired but the handle did not validate" stay distinguishable.  The block
    // below is untouched.
    if (observe && c->r[14] == NVN_TITLE_GUI_RT_LR) {
        g_srt_diag_lr++;
        if (MHGU_VERBOSE_PROBES && (g_srt_diag_lr <= 8u || (g_srt_diag_lr & 63u) == 0u))
            LOG("[nvn-diag] SetRenderTargets exact-LR %08x hit #%u guest %08x n %d cmd_handle %u\n",
                (unsigned)NVN_TITLE_GUI_RT_LR, (unsigned)g_srt_diag_lr, (unsigned)guest, (int)n,
                (unsigned)cmd_handle);
    }
    if (observe && c->r[14] == NVN_TITLE_GUI_RT_LR && cmd_handle != 0u) {
        uint32_t renderer = 0u, scope_cmd = 0u;
        if (title_gui_capture_current_consumer(&renderer, &scope_cmd) && scope_cmd == guest)
            nvn_title_gui_rt_observe(guest, cmd_handle, ARG(1), colors, views, raw_colors, colors_read,
                                      raw_views, views_read, depth, depth_view);
    }
    if (!ok) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE() || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetRenderTargets(%08x, n %d, colors %08x, views %08x, depth %08x, "
                "depthView %08x): n must be 0..%u, a non-NULL view/depthView is unsupported, and every read "
                "array must be complete; refused\n", (unsigned)guest, (int)n, (unsigned)colors, (unsigned)views,
                (unsigned)depth, (unsigned)depth_view, (unsigned)NVN_RT_COLORS);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetRenderTargets(%08x, n %d, colors %08x, depth %08x): validated; protocol "
            "no-op\n", (unsigned)guest, (int)n, (unsigned)colors, (unsigned)depth);
    RET(0u);
}


// void nvnCommandBufferBindTexture(NVNcommandBuffer *, NVNshaderStage, int, NVNtextureHandle): one 64-bit
// handle after three packed arguments, so it is the first stacked argument.  The stage/index bounds and the
// command buffer are checked; the call is still a protocol no-op, but the reviewed fragment stage 1 / index 0
// combined handle is observed for the sampler receipt.
HLE_FUNC("nvnCommandBufferBindTexture", nvn_command_buffer_bind_texture) {
    uint32_t guest = ARG(0), stage = ARG(1), index_raw = ARG(2), cmd_handle = 0u;
    uint64_t handle = ((uint64_t)STK(1) << 32) | STK(0);
    int32_t index = (int32_t)index_raw;
    bool live = false;

    tally(FAM_CMDBUF);
    if (stage >= NVN_TEX_STAGES || index < 0 || index >= (int32_t)NVN_TEX_SLOTS) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE() || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTexture(%08x, stage %u, index %d, handle %016llx): stage must be "
                "0..%u and index 0..%u; refused\n", (unsigned)guest, (unsigned)stage, (int)index,
                (unsigned long long)handle, (unsigned)(NVN_TEX_STAGES - 1u), (unsigned)(NVN_TEX_SLOTS - 1u));
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) {
            live = true;
            // Only the reviewed fragment slot is observed.  The handle is the original
            // combined NVNtextureHandle; it is not decoded or turned into a GXM sampler.
            if (stage == 1u && index == 0) cmd_sampler_bind_handle_locked(cb, handle);
        }
        nvn_table_leave();
    }
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTexture(%08x): the command buffer changed/finalized; nothing "
                "stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindTexture(%08x, stage %u, index %u, handle %016llx): protocol no-op\n",
            (unsigned)guest, (unsigned)stage, (unsigned)index, (unsigned long long)handle);
    RET(0u);
}


// void nvnCommandBufferBindTextures(NVNcommandBuffer *, NVNshaderStage, int, int, const NVNtextureHandle *):
// the reference's five arguments (exec.c:695 tex[6][32], cmdbuf.c:146), with r0..r3 carrying cb/stage/first/count
// and the handles pointer as the first stacked argument.  stage is the 6x32 array's first index, NOT a mask.
// Every count*8 handle byte is read through the bridge into one bounded local array; the call then returns as a
// protocol no-op.  An array that covers stage 1 / index 0 is the authoritative source of that one observation;
// an empty or non-overlapping array leaves it untouched.
HLE_FUNC("nvnCommandBufferBindTextures", nvn_command_buffer_bind_textures) {
    uint32_t guest = ARG(0), stage = ARG(1), first_raw = ARG(2), count_raw = ARG(3);
    int32_t first_index = (int32_t)first_raw, count = (int32_t)count_raw;
    uint32_t cmd_handle = 0u, handles_guest = 0u;
    uint64_t handles[NVN_TEX_SLOTS] = {0u};
    bool live = false;
    bool first_call = NVN_ONCE();

    tally(FAM_CMDBUF);
    if (stage >= NVN_TEX_STAGES || first_index < 0 || count < 0 ||
        (uint64_t)(uint32_t)first_index + (uint64_t)(uint32_t)count > (uint64_t)NVN_TEX_SLOTS) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTextures(%08x, stage %u, first %d, count %d): stage must be 0..%u "
                "and [first, first+count) must lie in 0..%u; refused\n", (unsigned)guest,
                (unsigned)stage, (int)first_index, (int)count, (unsigned)(NVN_TEX_STAGES - 1u),
                (unsigned)NVN_TEX_SLOTS);
        RET(0u);
        return;
    }
    if (count != 0) {
        uint32_t bytes = (uint32_t)count * 8u;
        handles_guest = STK(0);  // the pointer is the first stacked argument
        if (handles_guest == 0u || !guest_span(handles_guest, bytes, MHGU_AOT_PERM_R) ||
            mhgu_aot_read(handles_guest, bytes, handles).status != MHGU_AOT_OK) {
            cmd_mark_failed_guest(guest);
            if (first_call || spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferBindTextures(%08x, stage %u, first %d, count %d, handles %08x): the "
                    "whole %u-byte handle array is not readable through the bridge\n", (unsigned)guest,
                    (unsigned)stage, (int)first_index, (int)count, (unsigned)handles_guest,
                    (unsigned)((uint32_t)count * 8u));
            RET(0u);
            return;
        }
    }
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) {
            live = true;
            // Only an authoritative array that actually covers stage 1 / index 0 replaces the
            // observed fragment handle.  An empty or non-overlapping array leaves it alone.
            if (stage == 1u && first_index == 0 && count > 0)
                cmd_sampler_bind_handle_locked(cb, handles[0]);
        }
        nvn_table_leave();
    }
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTextures(%08x): the command buffer changed/finalized; nothing "
                "stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindTextures(%08x, stage %u, first %d, count %d, handles %08x): protocol "
            "no-op\n", (unsigned)guest, (unsigned)stage, (int)first_index, (int)count,
            (unsigned)handles_guest);
    RET(0u);
}


// void nvnCommandBufferBindSeparateSamplers(...): the reference drops this call (cmdbuf.c no-op) and its
// argument ABI is not reviewed here.  A separate sampler binding could replace the fragment stage 1 / index 0
// slot, so the observation of that one slot is cleared conservatively.  This is not support for separate
// samplers: no handle is decoded, no other slot changes and the guest return/poison behavior is unchanged.
HLE_FUNC("nvnCommandBufferBindSeparateSamplers", nvn_command_buffer_bind_separate_samplers) {
    uint32_t guest = ARG(0), cmd_handle = 0u;

    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) {
            cb->frag_sampler_valid = 0u;
            cb->frag_sampler_handle = 0u;
            cb->samplerreg_index = 0u;
            cb->samplerreg_revision = 0u;
        }
        nvn_table_leave();
    }
    RET(0u);
}


// CallCommands and CopyCommands both take a count and a complete 8-byte guest command-handle array.  The array
// is validated as a readable span and the call returns; no list is decoded or executed in this build.  A
// nonempty call clears the recording's sampler observation because the called list can change its bindings.
static void nvn_command_buffer_call_common(Cpu *c, uint32_t guest, uint32_t count, uint32_t handles_guest) {
    uint32_t cmd_handle = 0u;

    (void)c;
    if (count != 0u) {
        uint32_t bytes = count * 8u;
        if (handles_guest == 0u || !guest_span(handles_guest, bytes, MHGU_AOT_PERM_R)) {
            // Even a refused nonempty Call/Copy is a later command that makes a prior RT
            // observation unsafe to reuse.  The existing sampler/poison behavior is unchanged.
            if (guest_u32(guest, &cmd_handle)) {
                nvn_table_enter();
                {
                    NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
                    nvn_title_gui_rt_clear_locked(cb);
                    nvn_title_gui_fixed_clear_locked(cb);
                }
                nvn_table_leave();
            }
            cmd_mark_failed_guest(guest);
            return;
        }
    }
    (void)guest_u32(guest, &cmd_handle);
    if (count != 0u) {
        // A nonempty Call/Copy can change the current recording's bindings, so no sampler
        // observation from before the call may be applied to a later draw.  An empty call
        // is explicitly not a reset.
        nvn_table_enter();
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) {
            cmd_sampler_clear_locked(cb);
            nvn_title_gui_rt_clear_locked(cb);
            nvn_title_gui_fixed_clear_locked(cb);
        }
        nvn_table_leave();
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferCall/CopyCommands(%08x, count %u, handles %08x): protocol no-op\n",
            (unsigned)guest, (unsigned)count, (unsigned)handles_guest);
}


HLE_FUNC("nvnCommandBufferCallCommands", nvn_command_buffer_call_commands) {
    tally(FAM_CMDBUF);
    nvn_command_buffer_call_common(c, ARG(0), ARG(1), ARG(2));
    RET(0u);
}

HLE_FUNC("nvnCommandBufferCopyCommands", nvn_command_buffer_copy_commands) {
    tally(FAM_CMDBUF);
    nvn_command_buffer_call_common(c, ARG(0), ARG(1), ARG(2));
    RET(0u);
}

// ---- draws ----------------------------------------------------------------------------------------------
// nvnCommandBufferDrawArrays/DrawElements are void in NVN and this build has no renderer: each entry reads its
// arguments, counts the call and returns.  Nothing is captured and no GPU work is described or submitted.
static void nvn_draw_note(const char *what, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    uint32_t n = tally(FAM_DRAW);
    if (MHGU_VERBOSE_PROBES && (n == 1u || (n % 1000u) == 0u))
        LOG("[nvn] draw %u %s(%08x, %u, %u, %u): protocol no-op; no GPU work is submitted\n", (unsigned)n, what,
            (unsigned)a0, (unsigned)a1, (unsigned)a2, (unsigned)a3);
}

// Field-by-field value copy.  The public typed struct deliberately mirrors the host value
// state, so the assignment direction is explicit rather than a host-pointer or handle copy.
static void title_gui_sampler_state_copy(TitleGuiSamplerState *dst, const NvnSamplerState *src) {
    dst->min_filter = src->min_filter;
    dst->mag_filter = src->mag_filter;
    dst->wrap[0] = src->wrap[0];
    dst->wrap[1] = src->wrap[1];
    dst->wrap[2] = src->wrap[2];
    dst->compare_mode = src->compare_mode;
    dst->compare_func = src->compare_func;
    dst->reduction = src->reduction;
    dst->lod_min = src->lod_min;
    dst->lod_max = src->lod_max;
    dst->lod_bias = src->lod_bias;
    dst->max_aniso = src->max_aniso;
    dst->border[0] = src->border[0];
    dst->border[1] = src->border[1];
    dst->border[2] = src->border[2];
    dst->border[3] = src->border[3];
}

// Value-only live command-buffer state for the exact title GUI consumer call.  The guest
// cmd-buffer handle and the command's stream-0 geometry chain are read before the lock; every
// NvnCmdBuf/NvnProgram/NvnBuffer/NvnSamplerPool/NvnSamplerRegistration table read and identity
// check happens under g_lock, and no guest memory is touched while the lock is held.  A
// missing/finalized buffer leaves state->valid 0 rather than suppressing the candidate
// observation.  No NvnCmdBuf/NvnBuffer address, table pointer, opaque handle or sampler host
// pointer is copied out.  The recording's RT/fixed receipts and the acquired-window candidate's
// live resolution share the same final g_lock section; all owner/slot/low/window guest reads are
// done beforehand in the value-only candidate helper, never while the lock is held.
static void nvn_title_gui_live_state(uint32_t guest, uint32_t command, TitleGuiLiveState *out,
                                     uint64_t *sampled) {
    if (sampled) *sampled = 0u;
    uint32_t cmd_handle = 0u, program_guest = 0u, program_handle = 0u;
    uint32_t geom = 0u, record = 0u, source = 0u, source_handle = 0u;
    NvnWindowReceiptCandidate window_cand;
    bool cmd_read, program_handle_read = false, source_handle_read = false;

    memset(out, 0, sizeof *out);
    cmd_read = guest_u32(guest, &cmd_handle);

    // command+0x10 -> geometry[0] -> bufferRecord+0x20 is the original stream-0 source
    // chain.  Only guest reads happen here; the NVNbuffer table lookup and .guest match are
    // done under g_lock below.
    if (command != 0u && guest_u32_add(command, 0x10u, &geom) && geom != 0u &&
        guest_u32_add(geom, 0u, &record) && record != 0u &&
        guest_u32_add(record, 0x20u, &source) && source != 0u)
        source_handle_read = guest_u32(source, &source_handle);

    // cb->program is the guest pointer BindProgram accepted (the original's wrapper+8), not
    // the opaque handle at that address.  Copy it under g_lock, read its handle outside the
    // lock, then re-identify the same cb/program pair under g_lock.  This is the exact
    // handle->prog_of path, not a table scan.
    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_read ? cmd_live_locked(cmd_handle, guest) : NULL;
        if (cb != NULL) program_guest = cb->program;
    }
    nvn_table_leave();
    if (program_guest != 0u) program_handle_read = guest_u32(program_guest, &program_handle);
    nvn_title_gui_window_candidate(guest, &window_cand);

    nvn_table_enter();
    {
        NvnCmdBuf *cb = cmd_read ? cmd_live_locked(cmd_handle, guest) : NULL;
        // The process-lifetime device modes are not command-buffer fields; report their raw values
        // and whether the original setter ever ran even when the command-buffer state is unavailable.
        out->window_origin_mode = g_window_origin_mode;
        out->window_origin_mode_set = g_window_origin_mode_set ? 1u : 0u;
        out->depth_mode = g_depth_mode;
        out->depth_mode_set = g_depth_mode_set ? 1u : 0u;
        if (cb != NULL) {
            uint32_t i;
            NvnProgram *p = NULL;

            out->valid = 1u;
            out->recording = cb->recording ? 1u : 0u;
            out->recording_failed = cb->recording_failed ? 1u : 0u;
            // Value-only fixed-function receipt from this same recording.  The whole struct is a
            // plain value copy; its per-feature valid flags stay independent and zero means the
            // original never bound that state in this recording, not an NVN default.
            out->fixed = cb->fixed;
            if (program_guest != 0u && program_handle_read && cb->program == program_guest) {
                p = prog_of(program_handle);
                if (p != NULL && p->used && p->guest == program_guest &&
                    p->source_metadata_accepted)
                    out->program = program_guest;
            }
            if (cb->attribs <= NVN_MAX_VSTREAMS) {
                out->attrib_count = cb->attribs;
                memcpy(out->attrib_words, cb->attrib_state, sizeof out->attrib_words);
            }
            if (cb->stream_count <= NVN_MAX_VSTREAMS) out->stream_count = cb->stream_count;
            for (i = 0u; i < TITLE_GUI_STREAM_COUNT; i++) {
                out->stream_stride[i] = cb->stream[i].stride;
                out->stream_divisor[i] = cb->stream[i].divisor;
                out->vb_address[i] = cb->vb[i].address;
                out->vb_size[i] = cb->vb[i].size;
                out->vb_resolved[i] = cb->vb[i].resolved;
            }
            // Record the exact stream-0 source chain and the checked NvnBuffer prefix.  The
            // geometry/record/source values stay guest pointers; no NvnBuffer host pointer or
            // opaque handle is copied.
            if (source_handle_read) {
                NvnBuffer *buf = buf_of(source_handle);
                if (buf != NULL && buf->used && buf->guest == source) {
                    out->vb_geometry = geom;
                    out->vb_record = record;
                    out->vb_source = source;
                    out->vb_base = buf->address;
                    out->vb_source_size = buf->size;
                }
            }
            // The optional sampler receipt is independent of geometry/program validity.  The
            // cached registration is only a hint: its key, revision, pool generation and
            // parent lifetime are all revalidated here.  Any doubt leaves valid=0; no table
            // scan and no guest/HLE/log call happens in this block.
            if (cb->sampler_pool_valid && cb->frag_sampler_valid && cb->samplerreg_index != 0u &&
                cb->frag_sampler_handle <= 0xFFFFFFFFull) {
                NvnSamplerPool *sp = samplerpool_of(cb->sampler_pool_handle);
                if (sp != NULL && sp->guest == cb->sampler_pool_guest &&
                    sp->generation == cb->sampler_pool_generation &&
                    sp->id == cb->sampler_pool_id && sampler_pool_parent_live_locked(sp)) {
                    uint32_t sid = (uint32_t)((cb->frag_sampler_handle >> 20) & 0xFFFu);
                    uint32_t idx = cb->samplerreg_index - 1u;
                    if (sid < sp->count && idx < NVN_MAX_SAMPLERREGS) {
                        NvnSamplerRegistration *reg = &g_samplerregs[idx];
                        if (reg->used && reg->pool_handle == sp->handle &&
                            reg->id == (int32_t)sid &&
                            reg->entry_revision == cb->samplerreg_revision &&
                            reg->sampler_guest != 0u) {
                            out->sampler.valid = 1u;
                            out->sampler.pool_guest = sp->guest;
                            out->sampler.pool_generation = sp->generation;
                            out->sampler.sampler_id = sid;
                            out->sampler.sampler_guest = reg->sampler_guest;
                            out->sampler.combined_handle = cb->frag_sampler_handle;
                            if (sampled && out->stream_stride[0] == 16u)
                                *sampled = title_source_get_locked(cb, cb->frag_sampler_handle & 0xfffffu);
                            title_gui_sampler_state_copy(&out->sampler.state, &reg->state);
                        }
                    }
                }
            }
            // The RT receipt is a separate value copy from the current recording.  It is not
            // gated by program/IA/sampler acceptance; a refused SetRenderTargets can still
            // leave its raw wire values here.
            nvn_title_gui_rt_copy_locked(&out->rt, &cb->rt);
        }
        // The window receipt is resolved against the same lock as the RT/recording copy.  Its
        // wire values remain independent of cb->recording/recording_failed; only the direct
        // match below additionally requires the candidate scope and the current recording.
        nvn_title_gui_window_receipt_locked(&window_cand, &out->window);
        if (out->window.low_texture != 0u && out->rt.first_color != 0u &&
            out->window.low_texture == out->rt.first_color)
            out->window.rt_binding_match = 1u;
        // direct_texture_match is deliberately narrow: the acquired-window candidate is in
        // scope, the command buffer is currently recording, there is one color target, the
        // exact wire receipt is valid, and the same live texture guest/lifetime exists at the
        // draw and in the acquired window slot.  It says nothing about view suitability, copy,
        // present or device acceptance.
        if (window_cand.valid && cb != NULL && cb->recording && out->rt.valid &&
            out->rt.n == 1u && out->window.valid && out->window.rt_binding_match &&
            out->rt.color.valid && out->window.texture.valid &&
            out->rt.first_color == out->window.texture.guest &&
            out->rt.color.guest == out->window.texture.guest &&
            out->rt.color.lifetime == out->window.texture.lifetime)
            out->rt.direct_texture_match = 1u;
    }
    nvn_table_leave();
}

HLE_FUNC("nvnCommandBufferDrawArrays", nvn_command_buffer_draw_arrays) {
    bool observe = c->r[14] == 0xDC0150u && title_gui_capture_installed();
    uint32_t command = observe ? title_gui_capture_take_draw_command(
        c->r[0], c->r[13], c->r[4], c->r[11]) : 0u;
    nvn_draw_note("DrawArrays", ARG(0), ARG(1), ARG(2), ARG(3));
    // Round-6: note every call's LR, not only the observed one, so a second draw call site cannot
    // hide.  Same register sources as the observer call below; pure insertion, RET unchanged.
    if (MHGU_VERBOSE_PROBES) nvn_draw_lr_note(c->r[14], c->r[0], c->r[1], c->r[2], c->r[3], command);
    /* The original consumer reaches this entry through 0xdc014c blx r7, so only that exact
     * return address is observed. The preceding bind distinguishes R11 from R4.
     * The observer is pure: it cannot change this entry's RET or its draw tally.  The live
     * state is copied under g_lock here and the observer is called only after unlocking. */
    if (observe) {
        TitleGuiLiveState state;
        uint64_t sampled = 0u;
        nvn_title_gui_live_state(c->r[0], command, &state, c->r[1] == 5u && c->r[3] == 4u ? &sampled : NULL);
        title_gui_capture_observe_draw_arrays(c->r[0], c->r[1], c->r[2], c->r[3], command, &state, sampled);
    }
    RET(0u);
}

// void nvnCommandBufferDrawElements(NVNcommandBuffer *, NVNdrawPrimitives, NVNindexType, int, NVNbufferAddress):
// the index buffer address is the 64-bit fifth argument, so it is the first stacked argument.
HLE_FUNC("nvnCommandBufferDrawElements", nvn_command_buffer_draw_elements) {
    uint32_t n = tally(FAM_DRAW);
    uint64_t index_buffer = ((uint64_t)STK(1) << 32) | STK(0);
    if (MHGU_VERBOSE_PROBES && (n == 1u || (n % 1000u) == 0u))
        LOG("[nvn] draw %u DrawElements(%08x, mode %u, index type %u, count %u, index buffer %016llx): protocol "
            "no-op; no GPU work is submitted\n", (unsigned)n, (unsigned)ARG(0), (unsigned)ARG(1),
            (unsigned)ARG(2), (unsigned)ARG(3), (unsigned long long)index_buffer);
    RET(0u);
}

// void nvnCommandBufferSetViewports/SetScissors(NVNcommandBuffer *, int first, size_t count, const void *):
// protocol no-ops.  The guest array is only probed for readability so a malformed argument is visible in the
// log; no byte is copied and no state is recorded.  The separate fixed receipt cannot decode those arrays:
// when the interval can cover index 0 it clears only that receipt slot rather than guessing values.  A
// singular SetDepthRange/SetDepthRanges is unhandled and does not overlap x/y/w/h, so it leaves them intact.
static bool nvn_title_gui_plural_covers_zero(uint32_t first, uint32_t count) {
    int64_t f = (int64_t)(int32_t)first;
    int64_t n = (int64_t)count;
    return n > 0 && f <= 0 && f + n > 0;
}

HLE_FUNC("nvnCommandBufferSetViewports", nvn_command_buffer_set_viewports) {
    uint32_t guest = ARG(0), first = ARG(1), count = ARG(2), array = ARG(3), cmd_handle = 0u;
    uint32_t bytes = (count > 64u) ? 0u : count * 16u;
    tally(FAM_CMDBUF);
    if (bytes != 0u && array != 0u && !guest_span(array, bytes, MHGU_AOT_PERM_R) && NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetViewports(%08x, first %u, count %u, array %08x): the array is not a "
            "readable guest span; still a protocol no-op\n", (unsigned)guest, (unsigned)first, (unsigned)count,
            (unsigned)array);
    else if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetViewports(%08x, first %u, count %u, array %08x): protocol no-op\n",
            (unsigned)guest, (unsigned)first, (unsigned)count, (unsigned)array);
    if (nvn_title_gui_plural_covers_zero(first, count) && guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.viewport_valid = 0u;
                cb->fixed.viewport_x = 0;
                cb->fixed.viewport_y = 0;
                cb->fixed.viewport_w = 0;
                cb->fixed.viewport_h = 0;
            }
        }
        nvn_table_leave();
    }
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetScissors", nvn_command_buffer_set_scissors) {
    uint32_t guest = ARG(0), first = ARG(1), count = ARG(2), array = ARG(3), cmd_handle = 0u;
    uint32_t bytes = (count > 64u) ? 0u : count * 16u;
    tally(FAM_CMDBUF);
    if (bytes != 0u && array != 0u && !guest_span(array, bytes, MHGU_AOT_PERM_R) && NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetScissors(%08x, first %u, count %u, array %08x): the array is not a "
            "readable guest span; still a protocol no-op\n", (unsigned)guest, (unsigned)first, (unsigned)count,
            (unsigned)array);
    else if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetScissors(%08x, first %u, count %u, array %08x): protocol no-op\n",
            (unsigned)guest, (unsigned)first, (unsigned)count, (unsigned)array);
    if (nvn_title_gui_plural_covers_zero(first, count) && guest_u32(guest, &cmd_handle)) {
        nvn_table_enter();
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) {
                cb->fixed.scissor_valid = 0u;
                cb->fixed.scissor_x = 0;
                cb->fixed.scissor_y = 0;
                cb->fixed.scissor_w = 0;
                cb->fixed.scissor_h = 0;
            }
        }
        nvn_table_leave();
    }
    RET(0u);
}

// ---- the reference's own no-op CommandBuffer entries (cmdbuf.c: every body below is NVN_NOOP there).
// Recorded nowhere in the reference either: not a stub's 0-with-a-name, but the reference's behaviour.
// One block per family, each line's reference neighbour named for audit.
#define NVN_CB_NOOP(fn, sym, argnote)                                                        \
    HLE_FUNC(sym, fn) {                                                                       \
        tally(FAM_CMDBUF);                                                                    \
        (void)ARG(0);                                                                         \
        RET(0u);                                                                              \
    }
// transform feedback (cmdbuf.c:313-316, 309-310)
NVN_CB_NOOP(nvn_command_buffer_begin_transform_feedback, "nvnCommandBufferBeginTransformFeedback", "")
NVN_CB_NOOP(nvn_command_buffer_end_transform_feedback, "nvnCommandBufferEndTransformFeedback", "")
NVN_CB_NOOP(nvn_command_buffer_pause_transform_feedback, "nvnCommandBufferPauseTransformFeedback", "")
NVN_CB_NOOP(nvn_command_buffer_resume_transform_feedback, "nvnCommandBufferResumeTransformFeedback", "")
NVN_CB_NOOP(nvn_command_buffer_bind_transform_feedback_buffers, "nvnCommandBufferBindTransformFeedbackBuffers", "")
NVN_CB_NOOP(nvn_command_buffer_draw_transform_feedback, "nvnCommandBufferDrawTransformFeedback", "")
// coverage modulation / bindless pairs (cmdbuf.c: no-op plurals)
NVN_CB_NOOP(nvn_command_buffer_bind_coverage_modulation_table, "nvnCommandBufferBindCoverageModulationTable", "")
// debug markers and groups (cmdbuf.c:384-391)
NVN_CB_NOOP(nvn_command_buffer_insert_debug_marker, "nvnCommandBufferInsertDebugMarker", "")
NVN_CB_NOOP(nvn_command_buffer_insert_debug_marker_dynamic, "nvnCommandBufferInsertDebugMarkerDynamic", "")
NVN_CB_NOOP(nvn_command_buffer_insert_debug_marker_static, "nvnCommandBufferInsertDebugMarkerStatic", "")
NVN_CB_NOOP(nvn_command_buffer_push_debug_group, "nvnCommandBufferPushDebugGroup", "")
NVN_CB_NOOP(nvn_command_buffer_push_debug_group_dynamic, "nvnCommandBufferPushDebugGroupDynamic", "")
NVN_CB_NOOP(nvn_command_buffer_push_debug_group_static, "nvnCommandBufferPushDebugGroupStatic", "")
NVN_CB_NOOP(nvn_command_buffer_pop_debug_group, "nvnCommandBufferPopDebugGroup", "")
NVN_CB_NOOP(nvn_command_buffer_pop_debug_group_id, "nvnCommandBufferPopDebugGroupId", "")
// raster / tessellation / tiled-cache knobs the reference drops (cmdbuf.c:231-242)
NVN_CB_NOOP(nvn_command_buffer_set_rasterizer_discard, "nvnCommandBufferSetRasterizerDiscard", "")
NVN_CB_NOOP(nvn_command_buffer_set_conservative_raster_enable, "nvnCommandBufferSetConservativeRasterEnable", "")
NVN_CB_NOOP(nvn_command_buffer_set_color_reduction_enable, "nvnCommandBufferSetColorReductionEnable", "")
NVN_CB_NOOP(nvn_command_buffer_set_color_reduction_thresholds, "nvnCommandBufferSetColorReductionThresholds", "")
NVN_CB_NOOP(nvn_command_buffer_set_inner_tessellation_levels, "nvnCommandBufferSetInnerTessellationLevels", "")
NVN_CB_NOOP(nvn_command_buffer_set_outer_tessellation_levels, "nvnCommandBufferSetOuterTessellationLevels", "")
NVN_CB_NOOP(nvn_command_buffer_set_patch_size, "nvnCommandBufferSetPatchSize", "")
NVN_CB_NOOP(nvn_command_buffer_set_program_subroutines, "nvnCommandBufferSetProgramSubroutines", "")
NVN_CB_NOOP(nvn_command_buffer_set_shader_scratch_memory, "nvnCommandBufferSetShaderScratchMemory", "")
NVN_CB_NOOP(nvn_command_buffer_set_stencil_cull_criteria, "nvnCommandBufferSetStencilCullCriteria", "")
NVN_CB_NOOP(nvn_command_buffer_set_subpixel_precision_bias, "nvnCommandBufferSetSubpixelPrecisionBias", "")
NVN_CB_NOOP(nvn_command_buffer_set_tiled_cache_action, "nvnCommandBufferSetTiledCacheAction", "")
NVN_CB_NOOP(nvn_command_buffer_set_tiled_cache_tile_size, "nvnCommandBufferSetTiledCacheTileSize", "")
NVN_CB_NOOP(nvn_command_buffer_set_viewport_swizzles, "nvnCommandBufferSetViewportSwizzles", "")
// copies/operations the reference drops (cmdbuf.c:291, 309-310, 365, and the downsample family)
NVN_CB_NOOP(nvn_command_buffer_discard_depth_stencil, "nvnCommandBufferDiscardDepthStencil", "")
NVN_CB_NOOP(nvn_command_buffer_draw_texture, "nvnCommandBufferDrawTexture", "")
NVN_CB_NOOP(nvn_command_buffer_resolve_depth_buffer, "nvnCommandBufferResolveDepthBuffer", "")
NVN_CB_NOOP(nvn_command_buffer_save_zcull_data, "nvnCommandBufferSaveZCullData", "")
NVN_CB_NOOP(nvn_command_buffer_restore_zcull_data, "nvnCommandBufferRestoreZCullData", "")
NVN_CB_NOOP(nvn_command_buffer_tiled_downsample, "nvnCommandBufferTiledDownsample", "")
NVN_CB_NOOP(nvn_command_buffer_tiled_downsample_texture_view, "nvnCommandBufferTiledDownsampleTextureView", "")
NVN_CB_NOOP(nvn_command_buffer_downsample, "nvnCommandBufferDownsample", "")
NVN_CB_NOOP(nvn_command_buffer_downsample_texture_view, "nvnCommandBufferDownsampleTextureView", "")
NVN_CB_NOOP(nvn_command_buffer_multi_draw_arrays_indirect_count, "nvnCommandBufferMultiDrawArraysIndirectCount", "")
NVN_CB_NOOP(nvn_command_buffer_multi_draw_elements_indirect_count, "nvnCommandBufferMultiDrawElementsIndirectCount", "")
// NVNboolean nvnCommandBufferReportValue(NVNcommandBuffer *, NVNperfLoadPlace, NVNgpuValue): the
// reference's own body is a NOOP returning nothing meaningful (cmdbuf.c:376, NVNS "iil").
NVN_CB_NOOP(nvn_command_buffer_report_value, "nvnCommandBufferReportValue", "iil")

// void nvnCommandBufferResetCounter(NVNcommandBuffer *, NVNperfLoadPlace): the reference logs the type
// once and does nothing (cmdbuf.c:377-381).  The same once-per-type line here.
HLE_FUNC("nvnCommandBufferResetCounter", nvn_command_buffer_reset_counter) {
    static uint32_t seen;
    uint32_t ty = ARG(1);
    tally(FAM_CMDBUF);
    if (ty < 32u && !(seen & (1u << ty))) {
        seen |= 1u << ty;
        LOG("[nvn] nvnCommandBufferResetCounter(type %u): once per type, as in the reference\n", (unsigned)ty);
    }
    RET(0u);
}

// ---- the reference's command-buffer entries this slice had not bound -------------------------------------
// The 36 entries below are exactly the nvnCommandBuffer* names the protocol-gap audit found unbound: each was
// absent from this file and from nvn_cb_source_noop_name(), so it landed on nvn_unimplemented(), whose
// command-buffer rule poisons the recording; EndRecording then answered 0 and every title GUI receipt was
// invalidated by recording_failed.  Each entry now validates its arguments like its existing neighbours,
// counts one call, logs once and returns as the void NVN entry it is.  No entry writes guest command memory,
// an NvnCmdBuf field, a queue/window/sync value or a receipt: this build has no NVN renderer, the visible
// picture comes only from the GXM path, so every accepted call is a protocol no-op.
//
// POLICY: because this build executes no NVN command, it never reads or interprets a payload.  An unreadable
// payload span is therefore only logged, never fatal: poisoning has no upside here (the payload is not
// consumed), and one false positive would fail the whole original frame (recording_failed -> EndRecording
// answers 0 -> every title GUI receipt is invalid).  Only two classes remain fatal, both source-backed:
//   (a) the command-buffer handle itself is unreadable or not live;
//   (b) a range leaves the reference's own tables or enums: stage < 6 and first+count inside the cited
//       table, storage-buffer index < 16 (exec.c:698 sbuf[6][16]), image index < 8 (exec.c:699 img[6][8]),
//       separate-texture index < 32 (exec.c:699 tex[6][32]), and a negative draw count/first/instanceCount.
// This does not conflict with nvn_cb_source_noop_name() (unchanged: those names have no implementation and
// the shared stub still answers 0 without poisoning them) nor with the existing DrawElements/BindTextures
// entries (not modified: they keep their own permissive payload handling).  Every entry below still
// validates its command buffer, counts the call, logs once and returns a protocol no-op.
//
// ABI source: the signature strings and argument order are the ones in
// references/MHGURecomp/runtime/nvn/cmdbuf.c (line named per entry).  Where that file uses NVN(...) with no
// signature string, every argument is 32-bit (nvn.h: NVN(name) is NVNS(name, NULL); nvn_args.c:8-11 loads
// every argument as one 32-bit word), so arguments after the fourth are stack words 0, 1, ... in order.  A
// 64-bit quantity after three packed 32-bit arguments is the first stack pair, read
// ((uint64_t)STK(1) << 32) | STK(0), exactly like nvn_command_buffer_bind_texture's "iiil"; in "iil" (two
// 32-bit arguments, then one 64-bit) it is the even/odd pair r2:r3, as nvnSyncWait reads its timeout.

// The new entries' one live-command-buffer check: guest +0 must name a used record with this same guest
// identity that is not pending Finalize.  cmd_mark_failed_guest() repeats that check itself.
static bool nvn_cb_live(uint32_t guest) {
    uint32_t handle = 0u;
    bool live = false;

    if (guest_u32(guest, &handle)) {
        nvn_table_enter();
        live = cmd_live_locked(handle, guest) != NULL;
        nvn_table_leave();
    }
    return live;
}

// Refuse a command whose command-buffer handle is not live or whose stage/slot range leaves the reference's
// own tables.  Those are the only two fatal classes for the new entries; a payload span miss goes through
// nvn_cb_span_note() instead.  cmd_mark_failed_guest() is itself a no-op for a non-live handle.
static void nvn_cb_refuse(uint32_t guest, const char *what) {
    cmd_mark_failed_guest(guest);
    if (spend(&g_bad_handle, 8u))
        LOG("[nvn] %s: refused; malformed command (a live recording is poisoned)\n", what);
}

// A payload span this build never reads: log it once per entry name and continue.  See the POLICY paragraph
// above; this is deliberately not a poisoning path.
static void nvn_cb_span_note(bool log_now, const char *what) {
    if (log_now)
        LOG("[nvn] %s: payload span not readable; ignored because this build executes no NVN command\n", what);
}

// Rate gate for the five new draw entries: the existing nvn_draw_note rate (first call and every 1000th).
static bool nvn_cb_draw_log(uint32_t n) { return MHGU_VERBOSE_PROBES && (n == 1u || (n % 1000u) == 0u); }

// ---- binds the reference records but this build had not implemented --------------------------------------
// Every bind below validates the stage/slot window the reference's own execution tables use (exec.c:698-699:
// sbuf[6][16], tex[6][32], img[6][8]); leaving those tables is fatal (class (b) above).  A handle-array
// payload is only probed for readability, and a miss is logged and ignored.  No handle is decoded and no
// binding is stored: the GXM path is the only renderer here, so an NVN image/storage/separate-texture
// binding changes nothing this build displays.

// nvnCommandBufferBindStorageBuffer(cmd, stage, index, address, size): NVNS "iiili" at cmdbuf.c:139.  Three
// packed arguments are r0..r2; the 64-bit address is the first stack pair and the 32-bit size is stack word
// 2, the same layout as the existing BindUniformBuffer.  The stage bound is the reference's six shader
// stages and the slot bound is exec.c:698's sbuf[6][16] (class (b): an out-of-table stage/index is fatal).
// A non-empty range is only probed for readability; a miss is logged and ignored because nothing is read,
// and no descriptor is stored.
HLE_FUNC("nvnCommandBufferBindStorageBuffer", nvn_command_buffer_bind_storage_buffer) {
    uint32_t guest = ARG(0), stage = ARG(1);
    int32_t index = (int32_t)ARG(2);
    uint64_t address = ((uint64_t)STK(1) << 32) | STK(0);
    uint64_t size = (uint64_t)STK(2);

    tally(FAM_CMDBUF);
    if (stage >= NVN_PROG_STAGES || index < 0 || index >= (int32_t)NVN_SBO_SLOTS) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindStorageBuffer: stage/index out of range");
        RET(0u);
        return;
    }
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindStorageBuffer: command buffer is not live");
        RET(0u);
        return;
    }
    if (size != 0u && !vertex_span_resolved(address, size))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferBindStorageBuffer(address/size)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindStorageBuffer(%08x, stage %u, index %d, address %016llx, size %llu): "
            "validated; protocol no-op; this build has no NVN renderer\n", (unsigned)guest, (unsigned)stage,
            (int)index, (unsigned long long)address, (unsigned long long)size);
    RET(0u);
}

// nvnCommandBufferBindStorageBuffers(cmd, stage, first, count, const NVNbufferRange *): NVN (no signature,
// all 32-bit) at cmdbuf.c:138; the reference copies count*16 bytes of {u64 address, u64 size} from A(4) =
// stack word 0.  The whole array is only probed; a miss is logged and ignored.  sbuf[6][16] (exec.c:698)
// bounds stage/first/count, and leaving that table is fatal (class (b)).
HLE_FUNC("nvnCommandBufferBindStorageBuffers", nvn_command_buffer_bind_storage_buffers) {
    uint32_t guest = ARG(0), stage = ARG(1), ranges = STK(0);
    int32_t first = (int32_t)ARG(2), count = (int32_t)ARG(3);

    tally(FAM_CMDBUF);
    if (stage >= NVN_PROG_STAGES || first < 0 || count < 0 ||
        (uint64_t)(uint32_t)first + (uint64_t)(uint32_t)count > (uint64_t)NVN_SBO_SLOTS) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindStorageBuffers: stage/first/count out of range");
        RET(0u);
        return;
    }
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindStorageBuffers: command buffer is not live");
        RET(0u);
        return;
    }
    if (count != 0 && (ranges == 0u || !guest_span(ranges, (uint32_t)count * 16u, MHGU_AOT_PERM_R)))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferBindStorageBuffers(range array)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindStorageBuffers(%08x, stage %u, first %d, count %d, ranges %08x): "
            "validated; protocol no-op; this build has no NVN renderer\n", (unsigned)guest, (unsigned)stage,
            (int)first, (int)count, (unsigned)ranges);
    RET(0u);
}

// nvnCommandBufferBindImage(cmd, stage, index, NVNimageHandle): NVNS "iiil" at cmdbuf.c:155 (bind_one at
// 148-153); the 64-bit handle is the first stack pair after the three packed arguments.  img[6][8]
// (exec.c:699) bounds stage/index.  The handle is opaque and is not decoded.
HLE_FUNC("nvnCommandBufferBindImage", nvn_command_buffer_bind_image) {
    uint32_t guest = ARG(0), stage = ARG(1);
    int32_t index = (int32_t)ARG(2);
    uint64_t handle = ((uint64_t)STK(1) << 32) | STK(0);

    tally(FAM_CMDBUF);
    if (stage >= NVN_PROG_STAGES || index < 0 || index >= (int32_t)NVN_IMG_SLOTS) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindImage: stage/index out of range");
        RET(0u);
        return;
    }
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindImage: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindImage(%08x, stage %u, index %d, handle %016llx): validated; protocol "
            "no-op; this build has no NVN renderer\n", (unsigned)guest, (unsigned)stage, (int)index,
            (unsigned long long)handle);
    RET(0u);
}

// nvnCommandBufferBindImages(cmd, stage, first, count, const NVNimageHandle *): NVN (all 32-bit) at
// cmdbuf.c:154; the reference copies count*8 handle bytes from A(4) = stack word 0.  img[6][8]
// (exec.c:699) bounds stage/first/count (leaving it is fatal, class (b)); the array itself is only probed.
HLE_FUNC("nvnCommandBufferBindImages", nvn_command_buffer_bind_images) {
    uint32_t guest = ARG(0), stage = ARG(1), handles_guest = STK(0);
    int32_t first = (int32_t)ARG(2), count = (int32_t)ARG(3);

    tally(FAM_CMDBUF);
    if (stage >= NVN_PROG_STAGES || first < 0 || count < 0 ||
        (uint64_t)(uint32_t)first + (uint64_t)(uint32_t)count > (uint64_t)NVN_IMG_SLOTS) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindImages: stage/first/count out of range");
        RET(0u);
        return;
    }
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindImages: command buffer is not live");
        RET(0u);
        return;
    }
    if (count != 0 &&
        (handles_guest == 0u || !guest_span(handles_guest, (uint32_t)count * 8u, MHGU_AOT_PERM_R)))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferBindImages(handle array)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindImages(%08x, stage %u, first %d, count %d, handles %08x): validated; "
            "protocol no-op; this build has no NVN renderer\n", (unsigned)guest, (unsigned)stage, (int)first,
            (int)count, (unsigned)handles_guest);
    RET(0u);
}

// nvnCommandBufferBindSeparateTexture(cmd, stage, index, NVNtextureHandle): NVNS "iiil" at cmdbuf.c:157
// (bind_one at 148-153); the 64-bit handle is the first stack pair.  The reference stores it in the same
// tex[6][32] table (exec.c:699), so NVN_TEX_SLOTS and the six stages bound it here.
HLE_FUNC("nvnCommandBufferBindSeparateTexture", nvn_command_buffer_bind_separate_texture) {
    uint32_t guest = ARG(0), stage = ARG(1);
    int32_t index = (int32_t)ARG(2);
    uint64_t handle = ((uint64_t)STK(1) << 32) | STK(0);

    tally(FAM_CMDBUF);
    if (stage >= NVN_PROG_STAGES || index < 0 || index >= (int32_t)NVN_TEX_SLOTS) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindSeparateTexture: stage/index out of range");
        RET(0u);
        return;
    }
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindSeparateTexture: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindSeparateTexture(%08x, stage %u, index %d, handle %016llx): validated; "
            "protocol no-op; this build has no NVN renderer\n", (unsigned)guest, (unsigned)stage, (int)index,
            (unsigned long long)handle);
    RET(0u);
}

// nvnCommandBufferBindSeparateTextures(cmd, stage, first, count, const NVNtextureHandle *): NVN (all
// 32-bit) at cmdbuf.c:156; count*8 handle bytes from A(4) = stack word 0, stored in tex[6][32]
// (exec.c:699; leaving that table is fatal, class (b)); the array itself is only probed.
HLE_FUNC("nvnCommandBufferBindSeparateTextures", nvn_command_buffer_bind_separate_textures) {
    uint32_t guest = ARG(0), stage = ARG(1), handles_guest = STK(0);
    int32_t first = (int32_t)ARG(2), count = (int32_t)ARG(3);

    tally(FAM_CMDBUF);
    if (stage >= NVN_PROG_STAGES || first < 0 || count < 0 ||
        (uint64_t)(uint32_t)first + (uint64_t)(uint32_t)count > (uint64_t)NVN_TEX_SLOTS) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindSeparateTextures: stage/first/count out of range");
        RET(0u);
        return;
    }
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferBindSeparateTextures: command buffer is not live");
        RET(0u);
        return;
    }
    if (count != 0 &&
        (handles_guest == 0u || !guest_span(handles_guest, (uint32_t)count * 8u, MHGU_AOT_PERM_R)))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferBindSeparateTextures(handle array)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindSeparateTextures(%08x, stage %u, first %d, count %d, handles %08x): "
            "validated; protocol no-op; this build has no NVN renderer\n", (unsigned)guest, (unsigned)stage,
            (int)first, (int)count, (unsigned)handles_guest);
    RET(0u);
}

// ---- fixed-function setters the reference records but this build does not consume -------------------------
// These are scalar protocol values.  Each one validates the live command buffer and logs the raw value once;
// none is stored, because no NVN renderer reads it and this round deliberately adds no receipt field.

// void nvnCommandBufferSetPrimitiveRestart(NVNcommandBuffer *, NVNboolean, uint32_t): PLAIN at cmdbuf.c:221,
// so both arguments are plain 32-bit words: enable r1, index r2.  The glyph path reaches this call together
// with DrawElementsBaseVertex and a 0xffff restart index, but no renderer consumes the setting today and no
// receipt field is added this round; a future glyph receipt may need this value.
HLE_FUNC("nvnCommandBufferSetPrimitiveRestart", nvn_command_buffer_set_primitive_restart) {
    uint32_t guest = ARG(0), enable = ARG(1), index = ARG(2);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSetPrimitiveRestart: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetPrimitiveRestart(%08x, enable %u, index %#x): validated; protocol "
            "no-op; this build has no NVN renderer (a future glyph receipt may need this value)\n",
            (unsigned)guest, (unsigned)enable, (unsigned)index);
    RET(0u);
}

// void nvnCommandBufferSetDepthBounds(NVNcommandBuffer *, NVNboolean, float, float): PLAINS "iiff" at
// cmdbuf.c:223; enable is r1 and the two floats are s0/s1 (ARGF 0/1).  The values are only validated and
// logged; nothing is stored or clamped.
HLE_FUNC("nvnCommandBufferSetDepthBounds", nvn_command_buffer_set_depth_bounds) {
    uint32_t guest = ARG(0), enable = ARG(1);
    float zmin = ARGF(0), zmax = ARGF(1);
    bool finite = nvn_float_finite(zmin) && nvn_float_finite(zmax);
    bool ordered = zmin <= zmax;

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSetDepthBounds: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetDepthBounds(%08x, enable %u, zmin %f, zmax %f): validated (finite %u, "
            "ordered %u); protocol no-op; this build has no NVN renderer\n", (unsigned)guest, (unsigned)enable,
            (double)zmin, (double)zmax, finite ? 1u : 0u, ordered ? 1u : 0u);
    RET(0u);
}

// void nvnCommandBufferSetPointSize(NVNcommandBuffer *, float): PLAINS "if" at cmdbuf.c:226; size is s0.
// Validated (finite, positive) and logged only.
HLE_FUNC("nvnCommandBufferSetPointSize", nvn_command_buffer_set_point_size) {
    uint32_t guest = ARG(0);
    float size = ARGF(0);
    bool valid = nvn_float_finite(size) && size > 0.0f;

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSetPointSize: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetPointSize(%08x, size %f): validated (finite+positive %u); protocol "
            "no-op; this build has no NVN renderer\n", (unsigned)guest, (double)size, valid ? 1u : 0u);
    RET(0u);
}

// void nvnCommandBufferSetLineWidth(NVNcommandBuffer *, float): PLAINS "if" at cmdbuf.c:225; width is s0.
// Validated (finite, positive) and logged only.
HLE_FUNC("nvnCommandBufferSetLineWidth", nvn_command_buffer_set_line_width) {
    uint32_t guest = ARG(0);
    float width = ARGF(0);
    bool valid = nvn_float_finite(width) && width > 0.0f;

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSetLineWidth: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetLineWidth(%08x, width %f): validated (finite+positive %u); protocol "
            "no-op; this build has no NVN renderer\n", (unsigned)guest, (double)width, valid ? 1u : 0u);
    RET(0u);
}

// void nvnCommandBufferSetSampleMask(NVNcommandBuffer *, uint32_t): PLAIN at cmdbuf.c:227; the mask is r1.
// Logged only; no sample state exists in this build.
HLE_FUNC("nvnCommandBufferSetSampleMask", nvn_command_buffer_set_sample_mask) {
    uint32_t guest = ARG(0), mask = ARG(1);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSetSampleMask: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetSampleMask(%08x, mask %#x): validated; protocol no-op; this build has "
            "no NVN renderer\n", (unsigned)guest, (unsigned)mask);
    RET(0u);
}

// void nvnCommandBufferSetRenderEnable(NVNcommandBuffer *, NVNboolean): PLAIN at cmdbuf.c:228; enable is r1.
// Logged only; the raw word is accepted unchanged, as the reference body records it.
HLE_FUNC("nvnCommandBufferSetRenderEnable", nvn_command_buffer_set_render_enable) {
    uint32_t guest = ARG(0), enable = ARG(1);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSetRenderEnable: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetRenderEnable(%08x, enable %u): validated; protocol no-op; this build "
            "has no NVN renderer\n", (unsigned)guest, (unsigned)enable);
    RET(0u);
}

// void nvnCommandBufferSetCopyRowStride(NVNcommandBuffer *, int): NVN (all 32-bit) at cmdbuf.c:250; stride
// is r1.  The reference keeps this in a static only so its own recorder can encode CMD_SET_COPY_STRIDES
// (lines 249-262); this build encodes no copy command, so the value is logged and not stored.
HLE_FUNC("nvnCommandBufferSetCopyRowStride", nvn_command_buffer_set_copy_row_stride) {
    uint32_t guest = ARG(0);
    int32_t stride = (int32_t)ARG(1);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSetCopyRowStride: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetCopyRowStride(%08x, stride %d): validated; protocol no-op; this build "
            "has no NVN renderer\n", (unsigned)guest, (int)stride);
    RET(0u);
}

// void nvnCommandBufferSetCopyImageStride(NVNcommandBuffer *, int): NVN (all 32-bit) at cmdbuf.c:255; stride
// is r1.  As above, the reference's static exists only for its recorder; nothing is stored here.
HLE_FUNC("nvnCommandBufferSetCopyImageStride", nvn_command_buffer_set_copy_image_stride) {
    uint32_t guest = ARG(0);
    int32_t stride = (int32_t)ARG(1);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSetCopyImageStride: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetCopyImageStride(%08x, stride %d): validated; protocol no-op; this "
            "build has no NVN renderer\n", (unsigned)guest, (int)stride);
    RET(0u);
}

// void nvnCommandBufferReportCounter(NVNcommandBuffer *, NVNcounterType, NVNbufferAddress): PLAINS "iil" at
// cmdbuf.c:375; type is r1 and the 64-bit address is the even/odd pair r2:r3.  The reference's executor
// writes a 16-byte {0, GPU ticks} pair at that address (exec.c:4926-4927); this build has no GPU counter, so
// it writes nothing and the counter semantics remain unimplemented.  A non-null address is only probed for
// readability; a miss is logged and ignored.  A future receipt may need this counter, but no receipt field
// is added now.
HLE_FUNC("nvnCommandBufferReportCounter", nvn_command_buffer_report_counter) {
    uint32_t guest = ARG(0), type = ARG(1);
    uint64_t address = ARG64(2);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferReportCounter: command buffer is not live");
        RET(0u);
        return;
    }
    if (address != 0u && !vertex_span_resolved(address, 16u))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferReportCounter(address)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferReportCounter(%08x, type %u, address %016llx): validated; protocol no-op; "
            "this build has no NVN renderer (counter semantics are not implemented)\n", (unsigned)guest,
            (unsigned)type, (unsigned long long)address);
    RET(0u);
}

// ---- copies, clears and uniform updates: discarded NVN-side data movement ---------------------------------
// The guest CPU memory these commands read or write is memory the original code already prepared; our GXM
// path is the only renderer in this build and it does not consume NVN command lists, so dropping the NVN-side
// copy, clear or upload cannot lose any content this build would display.  Each entry only probes its
// descriptors; a miss is logged once and ignored, because nothing is read, written or synchronized here.

// void nvnCommandBufferCopyBufferToTexture(NVNcommandBuffer *, NVNbufferAddress, NVNtexture *,
// const NVNtextureView *, const NVNcopyRegion *, NVNflags): NVNS "iliiii" at cmdbuf.c:324.  r0 is the command
// buffer; the 64-bit source address is r2:r3; the four 32-bit arguments are stack words 0..3 (destination
// texture, view, region, flags).  The texture's +0 word, the 0x28-byte view (nvn.h: NvnTextureView is 0x28
// bytes) and the 24-byte region (nvn.h: TexRef.region is int32_t[6]) are only probed when present; a miss is
// logged and ignored.  Because the transfer length depends on the texture format and copy strides, which
// this build does not decode, the source address is only probed as a 4-byte guest word.
HLE_FUNC("nvnCommandBufferCopyBufferToTexture", nvn_command_buffer_copy_buffer_to_texture) {
    uint32_t guest = ARG(0), dst = STK(0), dst_view = STK(1), dst_region = STK(2), flags = STK(3);
    uint32_t tex_handle = 0u;
    uint64_t src = ARG64(2);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferCopyBufferToTexture: command buffer is not live");
        RET(0u);
        return;
    }
    bool payload_ok = src != 0u && vertex_span_resolved(src, 4u) && dst != 0u &&
                      guest_u32(dst, &tex_handle) &&
                      (dst_view == 0u || guest_span(dst_view, NVN_TEXTUREVIEW_BYTES, MHGU_AOT_PERM_R)) &&
                      (dst_region == 0u || guest_span(dst_region, NVN_COPY_REGION_BYTES, MHGU_AOT_PERM_R));
    if (!payload_ok && NVN_ONCE())
        nvn_cb_span_note(true, "nvnCommandBufferCopyBufferToTexture(src/dst/view/region)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferCopyBufferToTexture(%08x, src %016llx, dst %08x, dstView %08x, "
            "dstRegion %08x, flags %#x): validated; protocol no-op; this build has no NVN renderer (discarding "
            "the NVN copy loses no displayed content)\n", (unsigned)guest, (unsigned long long)src,
            (unsigned)dst, (unsigned)dst_view, (unsigned)dst_region, (unsigned)flags);
    RET(0u);
}

// void nvnCommandBufferCopyTextureToBuffer(NVNcommandBuffer *, NVNtexture *, const NVNtextureView *,
// const NVNcopyRegion *, NVNbufferAddress, NVNflags): NVNS "iiiili" at cmdbuf.c:331.  r0/r1/r2/r3 are
// cmd/source texture/sourceView/sourceRegion; the 64-bit destination address is stack words 0:1 and flags
// is stack word 2.  The same view/region sizes as the previous entry are probed; the destination buffer is
// only probed as a 4-byte guest word because the transfer length needs the texture format.  A miss is logged
// and ignored.
HLE_FUNC("nvnCommandBufferCopyTextureToBuffer", nvn_command_buffer_copy_texture_to_buffer) {
    uint32_t guest = ARG(0), src = ARG(1), src_view = ARG(2), src_region = ARG(3), flags = STK(2);
    uint32_t tex_handle = 0u;
    uint64_t dst = ((uint64_t)STK(1) << 32) | STK(0);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferCopyTextureToBuffer: command buffer is not live");
        RET(0u);
        return;
    }
    bool payload_ok = src != 0u && guest_u32(src, &tex_handle) &&
                      (src_view == 0u || guest_span(src_view, NVN_TEXTUREVIEW_BYTES, MHGU_AOT_PERM_R)) &&
                      (src_region == 0u || guest_span(src_region, NVN_COPY_REGION_BYTES, MHGU_AOT_PERM_R)) &&
                      dst != 0u && vertex_span_resolved(dst, 4u);
    if (!payload_ok && NVN_ONCE())
        nvn_cb_span_note(true, "nvnCommandBufferCopyTextureToBuffer(src/view/region/dst)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferCopyTextureToBuffer(%08x, src %08x, srcView %08x, srcRegion %08x, dst "
            "%016llx, flags %#x): validated; protocol no-op; this build has no NVN renderer (discarding the "
            "NVN copy loses no displayed content)\n", (unsigned)guest, (unsigned)src, (unsigned)src_view,
            (unsigned)src_region, (unsigned long long)dst, (unsigned)flags);
    RET(0u);
}

// void nvnCommandBufferCopyTextureToTexture(NVNcommandBuffer *, NVNtexture *, const NVNtextureView *,
// const NVNcopyRegion *, NVNtexture *, const NVNtextureView *, const NVNcopyRegion *, NVNflags): NVN (all
// 32-bit) at cmdbuf.c:338; r0..r3 are cmd/source texture/sourceView/sourceRegion and stack words 0..3 are
// destination texture/destinationView/destinationRegion/flags.  Both texture +0 words and every present
// view/region are probed with the reference's sizes; any miss is logged and ignored.
HLE_FUNC("nvnCommandBufferCopyTextureToTexture", nvn_command_buffer_copy_texture_to_texture) {
    uint32_t guest = ARG(0), src = ARG(1), src_view = ARG(2), src_region = ARG(3);
    uint32_t dst = STK(0), dst_view = STK(1), dst_region = STK(2), flags = STK(3);
    uint32_t src_handle = 0u, dst_handle = 0u;

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferCopyTextureToTexture: command buffer is not live");
        RET(0u);
        return;
    }
    bool payload_ok = src != 0u && guest_u32(src, &src_handle) && dst != 0u &&
                      guest_u32(dst, &dst_handle) &&
                      (src_view == 0u || guest_span(src_view, NVN_TEXTUREVIEW_BYTES, MHGU_AOT_PERM_R)) &&
                      (src_region == 0u || guest_span(src_region, NVN_COPY_REGION_BYTES, MHGU_AOT_PERM_R)) &&
                      (dst_view == 0u || guest_span(dst_view, NVN_TEXTUREVIEW_BYTES, MHGU_AOT_PERM_R)) &&
                      (dst_region == 0u || guest_span(dst_region, NVN_COPY_REGION_BYTES, MHGU_AOT_PERM_R));
    if (!payload_ok && NVN_ONCE())
        nvn_cb_span_note(true, "nvnCommandBufferCopyTextureToTexture(src/dst/view/region)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferCopyTextureToTexture(%08x, src %08x, srcView %08x, srcRegion %08x, dst "
            "%08x, dstView %08x, dstRegion %08x, flags %#x): validated; protocol no-op; this build has no NVN "
            "renderer (discarding the NVN copy loses no displayed content)\n", (unsigned)guest, (unsigned)src,
            (unsigned)src_view, (unsigned)src_region, (unsigned)dst, (unsigned)dst_view, (unsigned)dst_region,
            (unsigned)flags);
    RET(0u);
}

// void nvnCommandBufferCopyBufferToBuffer(NVNcommandBuffer *, NVNbufferAddress, NVNbufferAddress, size_t,
// NVNflags): PLAINS "illii" at cmdbuf.c:346.  r0 is the command buffer; the source address is r2:r3; the
// destination address is stack words 0:1; size and flags are stack words 2 and 3.  Both size-byte ranges
// are probed as readable guest spans; a miss is logged and ignored, and nothing is copied.
HLE_FUNC("nvnCommandBufferCopyBufferToBuffer", nvn_command_buffer_copy_buffer_to_buffer) {
    uint32_t guest = ARG(0), size = STK(2), flags = STK(3);
    uint64_t src = ARG64(2);
    uint64_t dst = ((uint64_t)STK(1) << 32) | STK(0);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferCopyBufferToBuffer: command buffer is not live");
        RET(0u);
        return;
    }
    if (size != 0u &&
        (src == 0u || !vertex_span_resolved(src, size) || dst == 0u || !vertex_span_resolved(dst, size)) &&
        NVN_ONCE())
        nvn_cb_span_note(true, "nvnCommandBufferCopyBufferToBuffer(src/dst)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferCopyBufferToBuffer(%08x, src %016llx, dst %016llx, size %u, flags %#x): "
            "validated; protocol no-op; this build has no NVN renderer (discarding the NVN copy loses no "
            "displayed content)\n", (unsigned)guest, (unsigned long long)src, (unsigned long long)dst,
            (unsigned)size, (unsigned)flags);
    RET(0u);
}

// void nvnCommandBufferClearBuffer(NVNcommandBuffer *, NVNbufferAddress, size_t, uint32_t): PLAINS "ilii" at
// cmdbuf.c:282.  r0 is the command buffer; the address is r2:r3; size and value are stack words 0 and 1.
// The reference rounds the size down to a multiple of four and writes that many bytes (exec.c:4915); this
// build only probes that rounded range, logs a miss and writes nothing.
HLE_FUNC("nvnCommandBufferClearBuffer", nvn_command_buffer_clear_buffer) {
    uint32_t guest = ARG(0), size = STK(0), value = STK(1);
    uint64_t address = ARG64(2);
    uint64_t bytes = (uint64_t)(size & ~3u);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferClearBuffer: command buffer is not live");
        RET(0u);
        return;
    }
    if (bytes != 0u && (address == 0u || !vertex_span_resolved(address, bytes)) && NVN_ONCE())
        nvn_cb_span_note(true, "nvnCommandBufferClearBuffer(address/size)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferClearBuffer(%08x, address %016llx, size %u, value %#x): validated; protocol "
            "no-op; this build has no NVN renderer (nothing is cleared)\n", (unsigned)guest,
            (unsigned long long)address, (unsigned)size, (unsigned)value);
    RET(0u);
}

// The three ClearTexture forms are NVN(...) with no signature string at cmdbuf.c:279-281 (clear_texture at
// 269-278): (cmd, texture, view, region, color, mask) = r0..r3 and stack words 0 and 1.  The texture's +0
// word and any present view (0x28 bytes)/region (24 bytes)/color (16 bytes) are only probed; a miss is
// logged and ignored.  Nothing is cleared or written; kind is only the reference's float/int/uint selector.
static void nvn_cb_clear_texture(const char *sym, uint32_t guest, uint32_t texture, uint32_t view,
                                 uint32_t region, uint32_t color, uint32_t mask, uint32_t kind,
                                 bool first) {
    uint32_t tex_handle = 0u;

    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "ClearTexture: command buffer is not live");
        return;
    }
    bool payload_ok = texture != 0u && guest_u32(texture, &tex_handle) &&
                      (view == 0u || guest_span(view, NVN_TEXTUREVIEW_BYTES, MHGU_AOT_PERM_R)) &&
                      (region == 0u || guest_span(region, NVN_COPY_REGION_BYTES, MHGU_AOT_PERM_R)) &&
                      (color == 0u || guest_span(color, 16u, MHGU_AOT_PERM_R));
    if (!payload_ok) nvn_cb_span_note(first, "ClearTexture(texture/view/region/color)");
    if (first && payload_ok)
        LOG("[nvn] %s(%08x, texture %08x, view %08x, region %08x, color %08x, mask %#x, kind %u): validated; "
            "protocol no-op; this build has no NVN renderer (nothing is cleared)\n", sym, (unsigned)guest,
            (unsigned)texture, (unsigned)view, (unsigned)region, (unsigned)color, (unsigned)mask,
            (unsigned)kind);
}

HLE_FUNC("nvnCommandBufferClearTexture", nvn_command_buffer_clear_texture) {
    tally(FAM_CMDBUF);
    nvn_cb_clear_texture("nvnCommandBufferClearTexture", ARG(0), ARG(1), ARG(2), ARG(3), STK(0), STK(1), 0u,
                         NVN_ONCE());
    RET(0u);
}

HLE_FUNC("nvnCommandBufferClearTexturei", nvn_command_buffer_clear_texturei) {
    tally(FAM_CMDBUF);
    nvn_cb_clear_texture("nvnCommandBufferClearTexturei", ARG(0), ARG(1), ARG(2), ARG(3), STK(0), STK(1), 1u,
                         NVN_ONCE());
    RET(0u);
}

HLE_FUNC("nvnCommandBufferClearTextureui", nvn_command_buffer_clear_textureui) {
    tally(FAM_CMDBUF);
    nvn_cb_clear_texture("nvnCommandBufferClearTextureui", ARG(0), ARG(1), ARG(2), ARG(3), STK(0), STK(1), 2u,
                         NVN_ONCE());
    RET(0u);
}

// void nvnCommandBufferUpdateUniformBuffer(NVNcommandBuffer *, NVNbufferAddress, size_t, size_t, size_t,
// const void *): NVNS "iliiii" at cmdbuf.c:367, whose comment at 366 names (cmd, buffer address, buffer size,
// update offset, update size, data).  r0 is the command buffer; the 64-bit address is r2:r3; stack words 0..3
// are buffer size, offset, update size and data pointer.  These checks are advisory only: an out-of-range
// update and any unreadable data/destination span are logged and ignored, because nothing is copied (the
// data is already in guest CPU memory, and the GXM path is the only renderer).
HLE_FUNC("nvnCommandBufferUpdateUniformBuffer", nvn_command_buffer_update_uniform_buffer) {
    uint32_t guest = ARG(0);
    uint64_t address = ARG64(2);
    uint32_t buffer_size = STK(0);
    uint64_t offset = (uint64_t)STK(1);
    uint64_t update_size = (uint64_t)STK(2);
    uint32_t data = STK(3);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferUpdateUniformBuffer: command buffer is not live");
        RET(0u);
        return;
    }
    bool range_ok = offset + update_size <= (uint64_t)buffer_size;
    bool payload_ok = update_size == 0u ||
                      ((data != 0u && vertex_span_resolved(data, update_size)) &&
                       address <= (uint64_t)UINT32_MAX && offset <= (uint64_t)UINT32_MAX &&
                       address + offset <= (uint64_t)UINT32_MAX &&
                       vertex_span_resolved(address + offset, update_size));

    if (!range_ok && NVN_ONCE())
        LOG("[nvn] nvnCommandBufferUpdateUniformBuffer(range outside declared buffer): ignored because this "
            "build executes no NVN command\n");
    if (!payload_ok && NVN_ONCE())
        nvn_cb_span_note(true, "nvnCommandBufferUpdateUniformBuffer(data/buffer span)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferUpdateUniformBuffer(%08x, address %016llx, buffer size %u, offset %llu, "
            "update size %llu, data %08x): validated; protocol no-op; this build has no NVN renderer (nothing "
            "is uploaded)\n", (unsigned)guest, (unsigned long long)address, (unsigned)buffer_size,
            (unsigned long long)offset, (unsigned long long)update_size, (unsigned)data);
    RET(0u);
}

// ---- draws and dispatches: counted, never submitted ------------------------------------------------------
// The five draw forms count in FAM_DRAW at nvn_draw_note's rate (first call and every 1000th).  The indexed
// forms use the reference's own size rule (exec.c:4285: type 0 -> 1 byte, type 1 -> 2 bytes, anything else
// -> 4 bytes) to probe the index-buffer span; a miss is logged and ignored.  The indirect forms and the two
// dispatches have no executor in the reference at all (exec.c has no CMD_DRAW_*_INDIRECT or
// CMD_DISPATCH_INDIRECT case), so only a conservative leading prefix of the block is probed and nothing is
// decoded: 16 bytes for an indirect draw (the first four u32 fields common to both NVN indirect blocks) and
// 12 bytes for a compute dispatch indirect (its three group counts).  Only a negative count/first/
// instanceCount is fatal (class (b): NVN's int draw inputs cannot represent it; cmdbuf.c:295/300/304).

// void nvnCommandBufferDrawElementsBaseVertex(NVNcommandBuffer *, NVNdrawPrimitives, NVNindexType, int,
// NVNbufferAddress, int): NVNS "iiiili" at cmdbuf.c:300.  r0..r3 are cmd/mode/type/count; the 64-bit index
// buffer address is stack words 0:1; baseVertex is stack word 2.  The reference's draw reads
// st.x[0]=mode, x[1]=type, x[2]=count, x[3]=index buffer, x[4]=baseVertex (exec.c:4276-4290).  A negative
// count is fatal; an unreadable index-buffer span is only logged and ignored.
HLE_FUNC("nvnCommandBufferDrawElementsBaseVertex", nvn_command_buffer_draw_elements_base_vertex) {
    uint32_t guest = ARG(0), mode = ARG(1), type = ARG(2);
    int32_t count = (int32_t)ARG(3);
    uint64_t index_buffer = ((uint64_t)STK(1) << 32) | STK(0);
    int32_t base_vertex = (int32_t)STK(2);
    uint32_t isz = type == 0u ? 1u : type == 1u ? 2u : 4u;  // reference exec.c:4285
    uint32_t n = tally(FAM_DRAW);
    bool index_ok;

    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferDrawElementsBaseVertex: command buffer is not live");
        RET(0u);
        return;
    }
    if (count < 0) {
        nvn_cb_refuse(guest, "nvnCommandBufferDrawElementsBaseVertex: count is negative");
        RET(0u);
        return;
    }
    {
        index_ok = count == 0 ||
                        (index_buffer != 0u &&
                         vertex_span_resolved(index_buffer, (uint64_t)(uint32_t)count * isz));
        if (!index_ok)
            nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferDrawElementsBaseVertex(index buffer)");
        if (index_ok && nvn_cb_draw_log(n))
            LOG("[nvn] draw %u DrawElementsBaseVertex(%08x, mode %u, type %u, count %d, index buffer "
                "%016llx, base vertex %d): protocol no-op; this build has no NVN renderer\n", (unsigned)n,
                (unsigned)guest, (unsigned)mode, (unsigned)type, (int)count,
                (unsigned long long)index_buffer, (int)base_vertex);
    }
    /* Glyph observation at the two exact consumer LRs only (0xdbf734 blx r6 and 0xdc039c blx r7).
     * The command-body register is proven from the disassembly, and it differs per LR, so it is
     * selected by the LR instead of guessed:
     *   0xdbf738 -> r11: the block 0xdbf6dc..0xdbf734 reads [r11+0xc] (mode descriptor),
     *     [r11+0x10] (vertex/index map), [r11+0x18] (first index) and [r11+0x1c] (baseVertex) and
     *     writes no r11; r11 is callee-saved across the 0xdbf704 blx inside that block.
     *   0xdc03a0 -> r6: 0xdc02b4 reads [r6+0xc] for the mode and 0xdc0344/0xdc0354/0xdc0368/
     *     0xdc0370 read [r6+0x18], [r6+0x10], [r6+0x1c] and [r6+0x18]; r6 is callee-saved across
     *     the 0xdc0360 blx.  r11 is wrong there: 0xdc0294 ldr r11,[r5,#4] already reloaded it
     *     with the next record that broke the merge, so it names a different batch.
     * The observer is pure: it cannot change this entry's RET, draw tally or span note.  The live
     * state is copied under g_lock here and observed only after unlocking, exactly as the reviewed
     * 0xdc0150 DrawArrays seam does, and the 2D acceptance path is untouched. */
    if ((c->r[14] == TITLE_GLYPH_LR_FLUSH || c->r[14] == TITLE_GLYPH_LR_MERGED) &&
        title_glyph_capture_installed()) {
        TitleGuiLiveState state;
        uint32_t body = (c->r[14] == TITLE_GLYPH_LR_FLUSH) ? c->r[11] : c->r[6];
        nvn_title_gui_live_state(c->r[0], body, &state, NULL);
        if (index_ok && mode == 5u && type == 1u && count > 0 && base_vertex >= 0 &&
            state.stream_stride[0] == 24u && state.attrib_words[0] == 0x22u) {
            title_gui_capture_indexed_strip(guest, body, (uint32_t)count, index_buffer,
                                            (uint32_t)base_vertex, &state);
        } else if (index_ok && mode == 5u && type == 1u && count > 0 && base_vertex == 0 &&
                   state.valid && state.recording && !state.recording_failed &&
                   state.attrib_words[0] == 0x2bu && state.vb_resolved[0] &&
                   state.vb_size[0] >= 16u && state.vb_address[0] <= UINT32_MAX &&
                   index_buffer <= UINT32_MAX) {
            title_player_capture(body, (uint32_t)state.vb_address[0], state.stream_stride[0],
                                 (uint32_t)count, (uint32_t)index_buffer);
        } else title_glyph_capture_observe_draw_elements(c->r[0], mode, type, count, index_buffer,
                                                 base_vertex, c->r[14], &state);
    }
    RET(0u);
}

// void nvnCommandBufferDrawArraysInstanced(NVNcommandBuffer *, NVNdrawPrimitives, int, int, int, int): NVN
// (all 32-bit) at cmdbuf.c:295; r0..r3 are cmd/mode/first/count and stack words 0 and 1 are baseInstance and
// instanceCount (the reference comment there names mode, first, count, baseInst, n).  Negative first, count
// or instanceCount is fatal (class (b)); there is no payload span in this form.
HLE_FUNC("nvnCommandBufferDrawArraysInstanced", nvn_command_buffer_draw_arrays_instanced) {
    uint32_t guest = ARG(0), mode = ARG(1);
    int32_t first = (int32_t)ARG(2), count = (int32_t)ARG(3), base_instance = (int32_t)STK(0);
    int32_t instance_count = (int32_t)STK(1);
    uint32_t n = tally(FAM_DRAW);

    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferDrawArraysInstanced: command buffer is not live");
        RET(0u);
        return;
    }
    if (first < 0 || count < 0 || instance_count < 0) {
        nvn_cb_refuse(guest, "nvnCommandBufferDrawArraysInstanced: first/count/instance count is negative");
        RET(0u);
        return;
    }
    if (nvn_cb_draw_log(n))
        LOG("[nvn] draw %u DrawArraysInstanced(%08x, mode %u, first %d, count %d, base instance %d, "
            "instances %d): protocol no-op; this build has no NVN renderer\n", (unsigned)n, (unsigned)guest,
            (unsigned)mode, (int)first, (int)count, (int)base_instance, (int)instance_count);
    RET(0u);
}

// void nvnCommandBufferDrawElementsInstanced(NVNcommandBuffer *, NVNdrawPrimitives, NVNindexType, int,
// NVNbufferAddress, int, int, int): PLAINS "iiiiliii" at cmdbuf.c:304.  r0..r3 are cmd/mode/type/count; the
// index buffer is stack words 0:1; baseVertex, baseInstance and instanceCount are stack words 2, 3 and 4.
HLE_FUNC("nvnCommandBufferDrawElementsInstanced", nvn_command_buffer_draw_elements_instanced) {
    uint32_t guest = ARG(0), mode = ARG(1), type = ARG(2);
    int32_t count = (int32_t)ARG(3);
    uint64_t index_buffer = ((uint64_t)STK(1) << 32) | STK(0);
    int32_t base_vertex = (int32_t)STK(2), base_instance = (int32_t)STK(3);
    int32_t instance_count = (int32_t)STK(4);
    uint32_t isz = type == 0u ? 1u : type == 1u ? 2u : 4u;  // reference exec.c:4285
    uint32_t n = tally(FAM_DRAW);

    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferDrawElementsInstanced: command buffer is not live");
        RET(0u);
        return;
    }
    if (count < 0 || instance_count < 0) {
        nvn_cb_refuse(guest, "nvnCommandBufferDrawElementsInstanced: count/instance count is negative");
        RET(0u);
        return;
    }
    {
        bool index_ok = count == 0 ||
                        (index_buffer != 0u &&
                         vertex_span_resolved(index_buffer, (uint64_t)(uint32_t)count * isz));
        if (!index_ok)
            nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferDrawElementsInstanced(index buffer)");
        if (index_ok && nvn_cb_draw_log(n))
            LOG("[nvn] draw %u DrawElementsInstanced(%08x, mode %u, type %u, count %d, index buffer "
                "%016llx, base vertex %d, base instance %d, instances %d): protocol no-op; this build has "
                "no NVN renderer\n", (unsigned)n, (unsigned)guest, (unsigned)mode, (unsigned)type, (int)count,
                (unsigned long long)index_buffer, (int)base_vertex, (int)base_instance, (int)instance_count);
    }
    RET(0u);
}

// void nvnCommandBufferDrawArraysIndirect(NVNcommandBuffer *, NVNdrawPrimitives, const void *): PLAINS "iil"
// at cmdbuf.c:305; r0/r1 are cmd/mode and the 64-bit indirect address is r2:r3.  No executor case exists in
// the reference, so the 16-byte four-u32 prefix is only probed; a miss is logged and ignored.
HLE_FUNC("nvnCommandBufferDrawArraysIndirect", nvn_command_buffer_draw_arrays_indirect) {
    uint32_t guest = ARG(0), mode = ARG(1);
    uint64_t indirect = ARG64(2);
    uint32_t n = tally(FAM_DRAW);

    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferDrawArraysIndirect: command buffer is not live");
        RET(0u);
        return;
    }
    bool indirect_ok = indirect != 0u && vertex_span_resolved(indirect, 16u);

    if (!indirect_ok) nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferDrawArraysIndirect(indirect block)");
    if (indirect_ok && nvn_cb_draw_log(n))
        LOG("[nvn] draw %u DrawArraysIndirect(%08x, mode %u, indirect %016llx): protocol no-op; this build has "
            "no NVN renderer\n", (unsigned)n, (unsigned)guest, (unsigned)mode,
            (unsigned long long)indirect);
    RET(0u);
}

// void nvnCommandBufferDrawElementsIndirect(NVNcommandBuffer *, NVNdrawPrimitives, NVNindexType,
// NVNbufferAddress, const void *): PLAINS "iiill" at cmdbuf.c:306.  r0..r2 are cmd/mode/type; the 64-bit
// index buffer is stack words 0:1 and the 64-bit indirect address is stack words 2:3.  The index count lives
// in the undecoded indirect block, so the index buffer is only probed as a 4-byte word, and the indirect
// block is only probed for its 16-byte four-u32 prefix (no executor case in the reference); a miss is
// logged and ignored.
HLE_FUNC("nvnCommandBufferDrawElementsIndirect", nvn_command_buffer_draw_elements_indirect) {
    uint32_t guest = ARG(0), mode = ARG(1), type = ARG(2);
    uint64_t index_buffer = ((uint64_t)STK(1) << 32) | STK(0);
    uint64_t indirect = ((uint64_t)STK(3) << 32) | STK(2);
    uint32_t n = tally(FAM_DRAW);

    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferDrawElementsIndirect: command buffer is not live");
        RET(0u);
        return;
    }
    bool pointers_ok = index_buffer != 0u && vertex_span_resolved(index_buffer, 4u) &&
                       indirect != 0u && vertex_span_resolved(indirect, 16u);

    if (!pointers_ok)
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferDrawElementsIndirect(index/indirect)");
    if (pointers_ok && nvn_cb_draw_log(n))
        LOG("[nvn] draw %u DrawElementsIndirect(%08x, mode %u, type %u, index buffer %016llx, indirect "
            "%016llx): protocol no-op; this build has no NVN renderer\n", (unsigned)n, (unsigned)guest,
            (unsigned)mode, (unsigned)type, (unsigned long long)index_buffer,
            (unsigned long long)indirect);
    RET(0u);
}

// void nvnCommandBufferDispatchCompute(NVNcommandBuffer *, int, int, int): PLAIN at cmdbuf.c:311; r0..r3
// are cmd and the three group counts.  There is no compute hardware path in this build, so the counts are
// validated as plain words and counted in FAM_CMDBUF (a dispatch is a command-buffer command, not a draw;
// counting it in FAM_DRAW would inflate nvn_report's "draw(s) seen" line).
HLE_FUNC("nvnCommandBufferDispatchCompute", nvn_command_buffer_dispatch_compute) {
    uint32_t guest = ARG(0), groups_x = ARG(1), groups_y = ARG(2), groups_z = ARG(3);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferDispatchCompute: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferDispatchCompute(%08x, groups %u x %u x %u): validated; protocol no-op; "
            "this build has no NVN renderer\n", (unsigned)guest, (unsigned)groups_x, (unsigned)groups_y,
            (unsigned)groups_z);
    RET(0u);
}

// void nvnCommandBufferDispatchComputeIndirect(NVNcommandBuffer *, const void *): PLAINS "il" at
// cmdbuf.c:312; r0 is cmd and the 64-bit indirect address is r2:r3.  No executor case exists in the
// reference; only the 12-byte three-group-count block is probed; a miss is logged and ignored.
HLE_FUNC("nvnCommandBufferDispatchComputeIndirect", nvn_command_buffer_dispatch_compute_indirect) {
    uint32_t guest = ARG(0);
    uint64_t indirect = ARG64(2);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferDispatchComputeIndirect: command buffer is not live");
        RET(0u);
        return;
    }
    if (indirect == 0u || !vertex_span_resolved(indirect, 12u))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferDispatchComputeIndirect(indirect block)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferDispatchComputeIndirect(%08x, indirect %016llx): validated; protocol "
            "no-op; this build has no NVN renderer\n", (unsigned)guest, (unsigned long long)indirect);
    RET(0u);
}

// ---- synchronization commands: protocol no-ops that do not fake GPU completion ----------------------------
// None of these touches the SceEventFlag-backed state of NvnSync, its signal_revision/proof fields, or the
// queue/window bookkeeping: nvnSyncWait's live event-flag proof and nvnWindowAcquireTexture's existing
// validation path are exactly as before.  A command-buffer fence/event is a GPU-list operation, this build
// records no list and has no GPU fence, so marking a sync signalled here (or writing a made-up value into a
// guest event) would claim completion that never happened.

// void nvnCommandBufferFenceSync(NVNcommandBuffer *, NVNsync *, NVNsyncCondition, int): NVN (all 32-bit) at
// cmdbuf.c:370; sync/condition/fence value are r1/r2/r3.  The reference's executor gives the sync its
// sequence once the list has run (exec.c:4921-4923, nvn_sync_set_seq); no fence exists here, so this entry
// writes no seq, no signal_revision and no guest word -- a made-up handle or value would falsely claim GPU
// completion.  A non-null sync object is only probed for a readable +0 word; a miss is logged and ignored.
HLE_FUNC("nvnCommandBufferFenceSync", nvn_command_buffer_fence_sync) {
    uint32_t guest = ARG(0), sync = ARG(1), condition = ARG(2), value = ARG(3), sync_handle = 0u;

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferFenceSync: command buffer is not live");
        RET(0u);
        return;
    }
    if (sync != 0u && !guest_u32(sync, &sync_handle))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferFenceSync(sync)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferFenceSync(%08x, sync %08x, condition %u, value %d): validated; protocol "
            "no-op; this build has no NVN renderer (no fence is marked satisfied)\n", (unsigned)guest,
            (unsigned)sync, (unsigned)condition, (int)value);
    RET(0u);
}

// void nvnCommandBufferWaitSync(NVNcommandBuffer *, NVNsync *): PLAIN at cmdbuf.c:371; sync is r1.  The
// reference records the call but the executor does not wait on a CPU event; this entry likewise does not
// poll or set any SceEventFlag and leaves NvnSync's own event-flag semantics untouched.  The sync object is
// only probed; a miss is logged and ignored.
HLE_FUNC("nvnCommandBufferWaitSync", nvn_command_buffer_wait_sync) {
    uint32_t guest = ARG(0), sync = ARG(1), sync_handle = 0u;

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferWaitSync: command buffer is not live");
        RET(0u);
        return;
    }
    if (sync != 0u && !guest_u32(sync, &sync_handle))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferWaitSync(sync)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferWaitSync(%08x, sync %08x): validated; protocol no-op; this build has no "
            "NVN renderer\n", (unsigned)guest, (unsigned)sync);
    RET(0u);
}

// void nvnCommandBufferBarrier(NVNcommandBuffer *, ...): PLAIN at cmdbuf.c:372, which records the raw
// argument words and names none of them; this entry reads only the command buffer and executes no memory or
// cache barrier.
HLE_FUNC("nvnCommandBufferBarrier", nvn_command_buffer_barrier) {
    uint32_t guest = ARG(0);

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferBarrier: command buffer is not live");
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBarrier(%08x): validated; protocol no-op; this build has no NVN renderer\n",
            (unsigned)guest);
    RET(0u);
}

// void nvnCommandBufferSignalEvent(NVNcommandBuffer *, NVNevent *, NVNeventSignalMode, uint32_t): PLAIN at
// cmdbuf.c:373; event/mode/value are r1/r2/r3.  NVNevent itself has no implementation in this build (its
// Initialize is still one of the unbound non-command-buffer names), so nothing is written to a guest event
// and no SceEventFlag or NvnSync state is touched.  A non-null event object is only probed; a miss is logged
// and ignored.
HLE_FUNC("nvnCommandBufferSignalEvent", nvn_command_buffer_signal_event) {
    uint32_t guest = ARG(0), event = ARG(1), mode = ARG(2), value = ARG(3), event_handle = 0u;

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferSignalEvent: command buffer is not live");
        RET(0u);
        return;
    }
    if (event != 0u && !guest_u32(event, &event_handle))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferSignalEvent(event)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSignalEvent(%08x, event %08x, mode %u, value %u): validated; protocol "
            "no-op; this build has no NVN renderer (no event is signalled)\n", (unsigned)guest,
            (unsigned)event, (unsigned)mode, (unsigned)value);
    RET(0u);
}

// void nvnCommandBufferWaitEvent(NVNcommandBuffer *, NVNevent *, NVNeventWaitMode, uint32_t): PLAIN at
// cmdbuf.c:374; event/mode/value are r1/r2/r3.  As with SignalEvent, no guest event and no SceEventFlag is
// read or waited on; NvnSync's own event-flag semantics and the window acquire path are unaffected.  The
// event object is only probed; a miss is logged and ignored.
HLE_FUNC("nvnCommandBufferWaitEvent", nvn_command_buffer_wait_event) {
    uint32_t guest = ARG(0), event = ARG(1), mode = ARG(2), value = ARG(3), event_handle = 0u;

    tally(FAM_CMDBUF);
    if (!nvn_cb_live(guest)) {
        nvn_cb_refuse(guest, "nvnCommandBufferWaitEvent: command buffer is not live");
        RET(0u);
        return;
    }
    if (event != 0u && !guest_u32(event, &event_handle))
        nvn_cb_span_note(NVN_ONCE(), "nvnCommandBufferWaitEvent(event)");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferWaitEvent(%08x, event %08x, mode %u, value %u): validated; protocol "
            "no-op; this build has no NVN renderer (nothing is waited on)\n", (unsigned)guest,
            (unsigned)event, (unsigned)mode, (unsigned)value);
    RET(0u);
}

// ---- the report -----------------------------------------------------------------------------------------
// Exported and called from nowhere in this slice, on purpose: the task forbids changing another file to call it.
// It prints what was bound, how many calls each family took (most calls first), and how many calls landed on the
// shared unimplemented stub.
void nvn_report(void) {
    uint32_t bound = 0, unbound = 0, i, j;
    uint32_t counts[FAM_COUNT];
    int order[FAM_COUNT];

    nvn_table_enter();
    for (i = 0; i < g_procs_n; i++) {
        if (g_procs[i].bound) bound++;
        else unbound++;
    }
    for (i = 0; i < FAM_COUNT; i++) counts[i] = __atomic_load_n(&g_family_calls[i], __ATOMIC_RELAXED);
    nvn_table_leave();
    for (i = 0; i < FAM_COUNT; i++) order[i] = (int)i;
    for (i = 1; i < FAM_COUNT; i++) {  // insertion sort, most calls first; eight families, no qsort needed
        int key = order[i];
        for (j = i; j > 0 && counts[order[j - 1u]] < counts[key]; j--) order[j] = order[j - 1u];
        order[j] = key;
    }
    LOG("[nvn] report: %u distinct proc name(s) asked for, %u bound to an implementation in this file, %u went to "
        "the shared unimplemented stub (%u name(s) past the %u-entry table)\n", (unsigned)g_procs_n, (unsigned)bound,
        (unsigned)unbound, (unsigned)g_proc_overflow, (unsigned)NVN_PROC_MAX);
    LOG("[nvn] report: %u call(s) reached the stub, %u handle(s) did not validate, %u call(s) recorded in the log "
        "only (no field to store them)\n", (unsigned)g_unimpl_calls, (unsigned)g_bad_handle, (unsigned)g_log_only);
    LOG("[nvn] report: calls by family, most calls first:\n");
    for (i = 0; i < FAM_COUNT; i++)
        LOG("[nvn]   %-14s %u\n", g_family_name[order[i]], (unsigned)counts[order[i]]);
    LOG("[nvn] report: %u draw(s) seen; draws are protocol no-ops in this build\n", (unsigned)counts[FAM_DRAW]);
    // Round-6 backup of the DrawArrays LR histogram.  This build has no caller for nvn_report, so
    // the bounded lines inside nvn_draw_lr_note() are the reliable source; this only helps a clean
    // exit.  g_draw_lr_slots is <= NVN_DRAW_LR_SLOTS by construction, so the scan stays in bounds.
    LOG("[nvn] report: DrawArrays total %u; %u distinct return address(es) tracked; lr-table "
        "overflow %u\n", (unsigned)g_draw_lr_total, (unsigned)g_draw_lr_slots,
        (unsigned)g_draw_lr_overflow);
    for (i = 0u; i < g_draw_lr_slots; i++)
        LOG("[nvn]   DrawArrays lr %08x %u\n", (unsigned)g_draw_lr_hist[i].lr,
            (unsigned)g_draw_lr_hist[i].count);
}
