// NVN entry points for the AOT slice: the names the game asks for through nvnBootstrapLoader or
// nvnDeviceGetProcAddress, bound to host functions that keep a real object graph and record what the game
// asked the GPU to do.
//
// WHAT THIS IS.  A device, memory pools, buffers, textures, a window, syncs and command buffers, each with a
// real lifetime: created by its Initialize, identified inside the guest by a handle, released by its Finalize.
// Every call is counted, and the first call of each name is logged with its arguments, so the log states what
// the game asked for rather than what this slice wishes it asked for.
//
// WHAT THIS IS NOT.  There is no general NVN renderer here.  The command-buffer HLE records the reference's
// CmdRec stream into the game's own command memory; the queue HLE below binds only a clear-only decoded
// submission to the native NGR GXM consumer.  No Draw, fence or present is claimed.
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
//     device 1, memory pool 64, buffer 256, texture 1024, texture pool 16 with 2048 registrations, window 4,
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
// Logging policy: one line per entry point name (the first call, with its arguments), plus the first draw in
// full detail and then every 1000th -- never every one, because a frame of this game is thousands of draws and
// a per-draw line would make the log useless.  nvn_report() at the end of the file prints the counters; nothing
// in this slice calls it, and nothing else may be changed to call it.
#include <pthread.h>
#include <string.h>

#include <psp2/display.h>
#include <psp2/kernel/threadmgr/eventflag.h>

#include "../../platform/vita/ngr_renderer.h"
#include "../../runtime/sha256.h"
#include "hle.h"
#include "nvn_scene.h"

typedef mhgu_nvn_scene_sampler_state NvnSamplerState;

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
#define NVN_MAX_TEXREGS 2048u  // the whole registration table; a full table is a failure, never a fake binding
#define NVN_MAX_PROGRAMS 8192u  // local preload policy, not an SDK limit; fixed BSS, never malloc'd per program
#define NVN_MAX_VSTREAMS 16u  // NVN's vertex stream bound; a bind past it is refused and logged
#define NVN_MAX_WINDOW_TEX 8u
#define NVN_TEX_STAGES 6u  // reference exec.c:695 tex[6][32]; this is the array's first index, not a stage mask
#define NVN_TEX_SLOTS 32u
#define NVN_TEX_BINDINGS (NVN_TEX_STAGES * NVN_TEX_SLOTS)  // all 192 (stage, slot) bindings, never 16/32-truncated
#define NVN_DRAW_RING 64u  // the last draws kept for the record; the log prints 1 and every 1000th instead
#define NVN_PROG_STAGES MHGU_NVN_SCENE_PIPELINE_STAGES  // per-stage program refs; a mask is 1u << stage
#define NVN_PROGRAM_HEADER_BYTES 0x80u  // 0x30 marker + 0x50 SPH, the only source header bytes read here
#define NVN_UBO_STAGES MHGU_NVN_SCENE_UNIFORM_STAGES    // reference exec.c:694 ubuf[6][18]
#define NVN_UBO_SLOTS MHGU_NVN_SCENE_UNIFORM_SLOTS      // slot 0..17, not a program stage mask
#define NVN_RT_COLORS MHGU_NVN_SCENE_RT_COLORS
#define NVN_RT_TARGETS (NVN_RT_COLORS + 1u)             // colours plus the depth target
#define NVN_ACTION_DRAW MHGU_NVN_SCENE_ACTION_DRAW
#define NVN_ACTION_CLEAR_COLOR MHGU_NVN_SCENE_ACTION_CLEAR_COLOR
#define NVN_ACTION_CLEAR_DEPTH_STENCIL MHGU_NVN_SCENE_ACTION_CLEAR_DEPTH_STENCIL
#define NVN_RT_REC_MAGIC 0x52543031u  // "RT01": this port's guest-only render-target record

// ---- recorded command stream (references/MHGURecomp/runtime/nvn/nvn.h CmdRec, cmdbuf.c) ------------------
// The guest's command memory holds these records exactly as the reference encodes them: an 80-byte header
// followed by at most `size - 80` copied argument bytes, size rounded up to 8.  Opcode values are the
// reference's enum, not a private numbering.  Every byte is touched through the memory bridge.
#define NVN_CMD_HEADER 80u
#define NVN_CMD_JUMP_RESERVE (NVN_CMD_HEADER + 8u)
#define NVN_CMD_MAX_EXTRA (1024u * 1024u)  // local bound on one record's copied arguments
typedef struct {
    uint32_t op, size;
    uint64_t x[7];
    float f[4];
} NvnCmdRec;
typedef char nvn_cmd_rec_size_matches[(sizeof(NvnCmdRec) == NVN_CMD_HEADER) ? 1 : -1];
typedef char nvn_cmd_rec_align_matches[(sizeof(NvnCmdRec) % 8u) == 0u ? 1 : -1];

// CMD_SET_RENDER_TARGETS payload written by this port.  The reference's RtRec holds host pointers and host
// NvnTextureView objects; that layout must never enter guest memory here.  This record is 32-bit guest texture
// identities only, plus zero reserved words, and is exactly 72 bytes (an 8-aligned extra).
typedef struct {
    uint32_t magic, n;
    uint32_t color[NVN_RT_COLORS];
    uint32_t depth;
    uint32_t reserved[7];
} NvnRtRec;
typedef char nvn_rt_rec_size_matches[(sizeof(NvnRtRec) == 72u) ? 1 : -1];

enum {
    CMD_END = 0, CMD_JUMP, CMD_CALL,
    CMD_BIND_PROGRAM, CMD_BIND_BLEND, CMD_BIND_CHANNEL_MASK, CMD_BIND_COLOR, CMD_BIND_DEPTH_STENCIL,
    CMD_BIND_MULTISAMPLE, CMD_BIND_POLYGON, CMD_BIND_VERTEX_ATTRIB, CMD_BIND_VERTEX_STREAM,
    CMD_BIND_VERTEX_BUFFERS, CMD_BIND_UNIFORM_BUFFERS, CMD_BIND_STORAGE_BUFFERS, CMD_BIND_TEXTURES,
    CMD_BIND_IMAGES, CMD_SET_TEXTURE_POOL, CMD_SET_SAMPLER_POOL, CMD_SET_RENDER_TARGETS,
    CMD_SET_VIEWPORTS, CMD_SET_SCISSORS, CMD_SET_DEPTH_RANGES, CMD_SET_BLEND_COLOR, CMD_SET_STENCIL,
    CMD_SET_PRIMITIVE_RESTART, CMD_SET_ALPHA_REF, CMD_SET_DEPTH_BOUNDS, CMD_SET_POLYGON_OFFSET,
    CMD_SET_LINE_WIDTH, CMD_SET_POINT_SIZE, CMD_SET_SAMPLE_MASK, CMD_SET_RENDER_ENABLE, CMD_SET_DEPTH_CLAMP,
    CMD_CLEAR_COLOR, CMD_CLEAR_DEPTH_STENCIL, CMD_CLEAR_TEXTURE, CMD_CLEAR_BUFFER,
    CMD_DRAW_ARRAYS, CMD_DRAW_ELEMENTS, CMD_DRAW_ARRAYS_INDIRECT, CMD_DRAW_ELEMENTS_INDIRECT,
    CMD_DISPATCH, CMD_DISPATCH_INDIRECT,
    CMD_COPY_BUFFER_TO_BUFFER, CMD_COPY_BUFFER_TO_TEXTURE, CMD_COPY_TEXTURE_TO_BUFFER,
    CMD_COPY_TEXTURE_TO_TEXTURE, CMD_DOWNSAMPLE, CMD_UPDATE_UNIFORM_BUFFER, CMD_FENCE_SYNC, CMD_WAIT_SYNC,
    CMD_BARRIER, CMD_SIGNAL_EVENT, CMD_WAIT_EVENT, CMD_REPORT_COUNTER, CMD_DISCARD_COLOR,
    CMD_DISCARD_DEPTH_STENCIL, CMD_SET_COPY_STRIDES, CMD_DRAW_TEXTURE, CMD_RESOLVE_DEPTH,
    CMD_COUNT
};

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
    // Owned linear source copy: transport only, not a CPU colour conversion or a soft-draw surface.  The
    // pointer/bytes pair is the allocation ownership; payload_valid is false while a write is staging and
    // after a failed write, even when the old allocation is retained.  Every field is guarded by g_lock.
    uint8_t *payload;
    uint64_t payload_bytes;      // exact malloc size and the charge against the global payload budget
    uint32_t payload_rowstride;  // width * bytes/block of the captured linear source
    bool payload_valid;
    bool payload_write_active;
    bool cpu_touched;            // sticky for this id: set once WriteTexels finds this live target, even if it fails
    uint64_t upload_revision;    // 0 while invalid; assigned from a monotonic counter at each publish
} NvnTexture;

// A texture pool is descriptor identity only.  The parent memory pool, offset and count are kept so a later
// texture registration can be range-checked and a BindTexture can prove it still belongs to a live object;
// descriptor_va is the parent storage + offset and is NEVER read (no 32-byte entry layout is assumed here).
typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t parent_memory_pool_handle;
    uint32_t parent_memory_pool_guest;
    uint64_t parent_memory_pool_id;
    uint32_t offset, count;
    uint64_t descriptor_va;
} NvnTexPool;

// One (pool handle, descriptor id) registration.  texture_guest and view_guest are identities, not pointers
// this file dereferences: they make a reused host slot distinguishable from the object originally registered.
typedef struct {
    bool used;
    uint32_t pool_handle;
    int32_t id;
    uint32_t texture_handle;
    uint32_t texture_guest;
    bool view_present;
    uint32_t view_guest;
} NvnTexRegistration;

// A sampler object holds only the 64-byte value state; the guest object's +0 word is its opaque handle.
typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    NvnSamplerState state;
} NvnSampler;

// A sampler pool is descriptor identity only.  Its parent/offset/count and descriptor_va are checked and kept
// for lifetime; no 32-byte guest compiled entry is read or written.  generation changes on Initialize/Finalize/
// reinit (not on a registration), so a SetSamplerPool record from an older pool lifetime cannot be replayed.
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
// blob.  completed_seq is immutable evidence of the last submission this queue actually completed on NGR.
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
    bool ngr_joined;
    bool have_submission;
    bool last_submit_ok;
    bool last_submit_empty;
    bool completed_valid;
    uint64_t last_submitted_seq;
    uint64_t completed_seq;
    uint32_t submit_count, completed_count;
    uint32_t last_ngr_status, last_ngr_step;
    int last_ngr_raw;
} NvnQueue;

// One source-stage record in a host NvnProgram.  code_addr is the complete 64-bit address from NVNshaderData;
// control_va is the complete 32-bit guest VA.  header_sha256 covers exactly NVN_PROGRAM_HEADER_BYTES bytes and
// is an identity hint only, never a claim about the remaining shader code.  constant_span_valid records only
// whether the raw constant range was readable at SetShaders; no constant byte is copied here.
// known_xyuv_profile is private and starts false: it becomes true only when the opaque bytes at
// code_addr+0x30 over the one fixed 248-byte VS or 184-byte FS extent hash to the known handwritten-math
// source profile.  It is not a GPU compile/register/Draw-ready result and is copied atomically with stages.
typedef struct {
    uint64_t code_addr;
    uint32_t control_va;
    uint32_t const_offset, const_size;
    uint32_t stage;
    uint32_t header_bytes;
    uint32_t constant_span_valid;
    bool known_xyuv_profile;
    uint8_t header_sha256[GR_SHA256_BYTES];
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

// One slot of the reference's tex[6][32].  `handle` is the complete opaque 64-bit NVNtextureHandle exactly as
// bound; 0 means only this slot is unbound.  The fields below it are derived from the CURRENT texture pool and
// are cleared whenever any object they name changes; texture_va is 0 whenever resolved is false.  A stage is the
// array's first index (not a shader-stage bitmask).
typedef struct {
    uint64_t handle;
    uint32_t texture_tex;      // host texture handle the registration proved
    uint32_t texture_guest;    // that texture's guest object identity at resolve time
    uint32_t texture_live_id;  // descriptor id from the handle's low 20 bits
    uint32_t view_guest;       // view pointer the registration recorded, as an identity only
    uint64_t texture_va;       // parent storage + offset; 0 unless resolved
    bool resolved;
    bool view_unapplied;
} NvnTextureBinding;

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint64_t mem;       // current command-memory chunk (guest address)
    uint64_t mem_size;  // chunk size in bytes
    uint64_t mem_used;  // bytes actually written in this chunk
    uint64_t start;     // first record of the recording; EndRecording returns it as the command handle
    uint64_t ctrl_mem;
    uint32_t ctrl_mem_size;
    uint32_t callback, callback_data;  // out-of-memory callback, called outside g_lock with a full Cpu save
    bool recording;
    bool recording_failed;  // an unsupported/malformed/write-failed command poisoned this recording
    bool finalize_pending;  // Finalize asked while a memory callback pinned this record
    uint32_t pins;          // callback pins; a pinned record is never cleared or reused
    uint32_t program;           // last bound program, as a handle
    // Texture bindings: one authoritative record per (stage, slot), replacing the single last-bound texture.
    // Each record keeps the complete opaque handle plus only the identity its registration could prove.  A zero
    // handle unbinds that slot alone; switching the current pool clears every binding's derived fields but keeps
    // the opaque handles so the full 6x32 state stays independent and inspectable.
    uint32_t texture_pool, texture_pool_guest;  // current pool handle and the guest object it named
    uint64_t texture_pool_id;                   // that pool's host lifetime id when selected
    NvnTextureBinding bindings[NVN_TEX_STAGES][NVN_TEX_SLOTS];
    // Authoritative vertex state.  BindVertexAttribState and BindVertexStreamState replace the whole
    // [0,count) range and clear the historical slots above count; BindVertexBuffer(s) keep the complete
    // 64-bit address and size per stream.  The raw words are never decoded into a guessed layout.
    uint32_t attribs;                         // active count from the last BindVertexAttribState, 0..16
    uint32_t attrib_state[NVN_MAX_VSTREAMS];  // raw packed NVNvertexAttribState words
    uint32_t stream_count;                    // active count from the last BindVertexStreamState, 0..16
    mhgu_nvn_scene_vertex_stream stream[NVN_MAX_VSTREAMS];  // raw stride/divisor
    mhgu_nvn_scene_vertex_buffer vb[NVN_MAX_VSTREAMS];      // complete 64-bit address/size
    uint32_t streams;  // high-water mark of vertex stream slots this buffer has bound
    uint32_t ib_addr, ib_format;
    uint64_t ib_addr64;    // full BindElementBuffer address; recorded only, no consumer in this build
    uint32_t ib_resolved;  // whether that recorded address is a readable 32-bit guest span
    int32_t viewport[4], scissor[4];
    bool viewport_set, scissor_set;
} NvnCmdBuf;

// The renderer-facing draw summary and texture identity are declared once in nvn_scene.h and aliased here, so
// the HLE producer and the native consumer cannot drift into two different layouts.  sizeof(NvnTexSnapshot)
// is 56 bytes on the 32-bit target, and the 64 * 192 * 56 = 688,128-byte ring budget is unchanged.
typedef mhgu_nvn_scene_draw NvnDraw;
typedef mhgu_nvn_scene_texture NvnTexSnapshot;
typedef mhgu_nvn_scene_vertex_state NvnVertexState;

typedef char nvn_scene_draw_ring_matches[(MHGU_NVN_SCENE_DRAW_RING == NVN_DRAW_RING) ? 1 : -1];
typedef char nvn_scene_texture_capacity_matches[(MHGU_NVN_SCENE_TEXTURES_PER_DRAW == NVN_TEX_BINDINGS) ? 1 : -1];
typedef char nvn_scene_texture_size_matches[(sizeof(mhgu_nvn_scene_texture) == 56u) ? 1 : -1];
typedef char nvn_scene_sampler_state_size[(sizeof(mhgu_nvn_scene_sampler_state) == 64u) ? 1 : -1];
typedef char nvn_scene_sampler_profile_size[(sizeof(mhgu_nvn_scene_sampler_profile) == 104u) ? 1 : -1];
typedef char nvn_scene_texture_layout_size[(sizeof(mhgu_nvn_scene_texture_layout) == 8u) ? 1 : -1];
typedef char nvn_scene_vertex_capacity_matches[(16u == NVN_MAX_VSTREAMS) ? 1 : -1];
typedef char nvn_scene_vertex_buffer_size_matches[(sizeof(mhgu_nvn_scene_vertex_buffer) == 24u) ? 1 : -1];
typedef char nvn_scene_vertex_stream_size_matches[(sizeof(mhgu_nvn_scene_vertex_stream) == 8u) ? 1 : -1];
typedef char nvn_scene_vertex_size_matches[(sizeof(mhgu_nvn_scene_vertex_state) == 632u) ? 1 : -1];

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_next_id = 1;  // the monotonically increasing debug id every record gets (1-based)

// Process-lifetime raw source device modes, guarded by g_lock.  references/MHGURecomp/runtime/nvn/objects.c:57-63
// has two plain static uint32_t values: C initializes both to 0, Set stores the raw r1 word, Get returns it, and
// device Initialize/Finalize do not reset it.  The reference has no per-device copy, so neither does this port.
static uint32_t g_window_origin_mode;
static uint32_t g_depth_mode;

// Local capture policy, not an SDK limit: one texture may own at most 16 MiB of linear payload, and all live
// payloads plus writers' staging copies may own at most 64 MiB.  The budget is reserved under g_lock before a
// malloc and released exactly when the allocation is freed, so concurrent writers cannot overshoot the cap.
#define NVN_TEX_PAYLOAD_MAX_BYTES (16u * 1024u * 1024u)
#define NVN_TEX_PAYLOAD_TOTAL_MAX_BYTES (64u * 1024u * 1024u)
static uint64_t g_tex_payload_reserved;  // bytes actually malloc'd and still owned, guarded by g_lock
static uint64_t g_next_upload_revision = 1;  // 1-based; 0 is the invalid/no-payload revision
static uint32_t g_tex_write_refused;  // capped WriteTexels refusal lines

// Release one payload owned by a texture record.  Called only with g_lock held.  Every reader and writer copies
// under that same lock, so nobody can be holding this pointer while it is freed; the writer's staging buffer is
// not in the record until commit, so Finalize never frees a buffer still being read from guest.
static void texture_payload_budget_release_locked(uint64_t bytes) {
    if (bytes == 0u) return;
    if (g_tex_payload_reserved >= bytes)
        g_tex_payload_reserved -= bytes;
    else
        g_tex_payload_reserved = 0u;  // an impossible underflow is fail-closed, never wrapped
}

static void texture_payload_free_locked(NvnTexture *t) {
    if (t->payload != NULL) free(t->payload);
    t->payload = NULL;
    texture_payload_budget_release_locked(t->payload_bytes);
    t->payload_bytes = 0u;
    t->payload_rowstride = 0u;
    t->payload_valid = false;
    t->payload_write_active = false;
    t->upload_revision = 0u;
}

static bool texture_payload_budget_reserve_locked(uint64_t bytes) {
    if (bytes == 0u || bytes > NVN_TEX_PAYLOAD_MAX_BYTES) return false;
    if (g_tex_payload_reserved > (uint64_t)NVN_TEX_PAYLOAD_TOTAL_MAX_BYTES - bytes) return false;
    g_tex_payload_reserved += bytes;
    return true;
}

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
        pthread_mutex_lock(&g_lock);                                                           \
        for (uint32_t i = 0; i < (N); i++)                                                     \
            if (!g_##NAME[i].used) { r = &g_##NAME[i]; break; }                                \
        if (r != NULL) {                                                                       \
            memset(r, 0, sizeof *r);                                                            \
            r->used = true;                                                                    \
            r->handle = NVN_HANDLE((KIND), (uint32_t)(r - g_##NAME));                          \
            r->guest = guest;                                                                  \
            r->id = g_next_id++;                                                               \
        }                                                                                      \
        pthread_mutex_unlock(&g_lock);                                                         \
        return r;                                                                              \
    }

NVN_TABLE(NvnDevice, devices, NVN_MAX_DEVICES, NVN_KIND_DEVICE, dev_of, dev_new)
NVN_TABLE(NvnPool, pools, NVN_MAX_POOLS, NVN_KIND_POOL, pool_of, pool_new)
NVN_TABLE(NvnBuffer, buffers, NVN_MAX_BUFFERS, NVN_KIND_BUFFER, buf_of, buf_new)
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
// not leave the old registrations under a second handle.  The lookup below never locks; every caller holds
// g_lock, and so every read and write of this new state is under that one lock.
static NvnTexPool g_texpools[NVN_MAX_TEXPOOLS];
static NvnTexRegistration g_texregs[NVN_MAX_TEXREGS];
static uint32_t g_texreg_refused;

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

static NvnTexRegistration *texreg_find_locked(uint32_t pool_handle, int32_t id) {
    for (uint32_t i = 0; i < NVN_MAX_TEXREGS; i++)
        if (g_texregs[i].used && g_texregs[i].pool_handle == pool_handle && g_texregs[i].id == id)
            return &g_texregs[i];
    return NULL;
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

static NvnSamplerRegistration *samplerreg_find_locked(uint32_t pool_handle, int32_t id) {
    for (uint32_t i = 0; i < NVN_MAX_SAMPLERREGS; i++)
        if (g_samplerregs[i].used && g_samplerregs[i].pool_handle == pool_handle && g_samplerregs[i].id == id)
            return &g_samplerregs[i];
    return NULL;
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

// One (pool handle, descriptor id) key.  Replacing an existing key is the reference's RegisterTexture
// semantics; a new key takes a free slot, and a full table returns NULL so the caller can refuse it instead
// of overwriting another pool's registration.
static NvnTexRegistration *texreg_claim_locked(uint32_t pool_handle, int32_t id) {
    NvnTexRegistration *free_slot = NULL;
    for (uint32_t i = 0; i < NVN_MAX_TEXREGS; i++) {
        NvnTexRegistration *r = &g_texregs[i];
        if (r->used) {
            if (r->pool_handle == pool_handle && r->id == id) return r;
        } else if (free_slot == NULL) {
            free_slot = r;
        }
    }
    if (free_slot == NULL) return NULL;
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->used = true;
    free_slot->pool_handle = pool_handle;
    free_slot->id = id;
    return free_slot;
}

static void texreg_clear_pool_locked(uint32_t pool_handle) {
    for (uint32_t i = 0; i < NVN_MAX_TEXREGS; i++)
        if (g_texregs[i].used && g_texregs[i].pool_handle == pool_handle)
            memset(&g_texregs[i], 0, sizeof g_texregs[i]);
}

static void texreg_clear_texture_locked(uint32_t texture_handle) {
    for (uint32_t i = 0; i < NVN_MAX_TEXREGS; i++)
        if (g_texregs[i].used && g_texregs[i].texture_handle == texture_handle)
            memset(&g_texregs[i], 0, sizeof g_texregs[i]);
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

// The resolved part of one binding is derived state.  Every object finalize, pool switch and registration
// replacement clears it, so a data address can never outlive the pool/texture it came from.  The opaque handle
// is deliberately left untouched by a clear.
static void binding_clear_resolution_locked(NvnTextureBinding *b) {
    b->texture_tex = 0u;
    b->texture_guest = 0u;
    b->texture_live_id = 0u;
    b->view_guest = 0u;
    b->texture_va = 0u;
    b->resolved = false;
    b->view_unapplied = false;
}

static void cmdbuf_clear_texture_resolution_locked(NvnCmdBuf *cb) {
    for (uint32_t stage = 0; stage < NVN_TEX_STAGES; stage++)
        for (uint32_t slot = 0; slot < NVN_TEX_SLOTS; slot++)
            binding_clear_resolution_locked(&cb->bindings[stage][slot]);
}

// Recompute one slot from the current pool and that slot's opaque handle.  A zero handle never names descriptor
// id 0.  A stale pool/registration/texture/parent (guest or host lifetime mismatch) leaves the opaque handle
// untouched but clears every resolved field and leaves VA 0: there is no fallback to a previously bound texture.
// Called only with g_lock held; no guest access is made.
// Resolve one opaque texture handle against a pool identity.  Both the recording-period draw capture and the
// submission decoder use this one helper, so a packet and the diagnostic ring cannot drift into two rules.
static void tex_binding_resolve_locked(uint32_t pool_handle, uint32_t pool_guest, uint64_t pool_id,
                                       uint64_t handle, NvnTextureBinding *b) {
    uint32_t id;
    NvnTexPool *pool;
    NvnTexRegistration *reg;
    NvnTexture *texture;
    NvnPool *descriptor_parent;
    uint64_t start = 0u;

    binding_clear_resolution_locked(b);
    if (handle == 0u) return;
    id = (uint32_t)handle & NVN_TEX_ID_MASK;
    pool = pool_handle ? texpool_of(pool_handle) : NULL;
    if (pool == NULL || pool_guest == 0u || pool->guest != pool_guest || pool->id != pool_id) return;
    descriptor_parent =
        pool->parent_memory_pool_handle ? pool_of(pool->parent_memory_pool_handle) : NULL;
    if (descriptor_parent == NULL || descriptor_parent->guest != pool->parent_memory_pool_guest ||
        descriptor_parent->id != pool->parent_memory_pool_id)
        return;
    reg = texreg_find_locked(pool->handle, (int32_t)id);
    if (reg == NULL || reg->texture_guest == 0u) return;
    texture = tex_of(reg->texture_handle);
    if (texture == NULL || texture->guest != reg->texture_guest) return;
    if (!texture_parent_live_locked(texture, &start)) return;
    b->handle = handle;
    b->texture_tex = texture->handle;
    b->texture_guest = reg->texture_guest;
    b->texture_live_id = id;
    b->view_guest = reg->view_guest;
    b->texture_va = start;
    b->resolved = true;
    b->view_unapplied = reg->view_present;
}

static void cmdbuf_resolve_binding_locked(NvnCmdBuf *cb, NvnTextureBinding *b) {
    tex_binding_resolve_locked(cb->texture_pool, cb->texture_pool_guest, cb->texture_pool_id, b->handle, b);
}

static void cmdbufs_clear_texture_pool_locked(uint32_t pool_handle) {
    for (uint32_t i = 0; i < NVN_MAX_CMDBUFS; i++)
        if (g_cmdbufs[i].used && g_cmdbufs[i].texture_pool == pool_handle)
            cmdbuf_clear_texture_resolution_locked(&g_cmdbufs[i]);
}

static void cmdbufs_clear_texture_locked(uint32_t texture_handle) {
    for (uint32_t i = 0; i < NVN_MAX_CMDBUFS; i++) {
        NvnCmdBuf *cb = &g_cmdbufs[i];
        if (!cb->used) continue;
        for (uint32_t stage = 0; stage < NVN_TEX_STAGES; stage++)
            for (uint32_t slot = 0; slot < NVN_TEX_SLOTS; slot++) {
                NvnTextureBinding *b = &cb->bindings[stage][slot];
                if (b->texture_tex == texture_handle) binding_clear_resolution_locked(b);
            }
    }
}

static void cmdbufs_clear_all_texture_locked(void) {
    for (uint32_t i = 0; i < NVN_MAX_CMDBUFS; i++)
        if (g_cmdbufs[i].used) cmdbuf_clear_texture_resolution_locked(&g_cmdbufs[i]);
}

static void cmdbufs_clear_texture_slot_locked(uint32_t pool_handle, uint32_t id) {
    for (uint32_t i = 0; i < NVN_MAX_CMDBUFS; i++) {
        NvnCmdBuf *cb = &g_cmdbufs[i];
        if (!cb->used || cb->texture_pool != pool_handle) continue;
        for (uint32_t stage = 0; stage < NVN_TEX_STAGES; stage++)
            for (uint32_t slot = 0; slot < NVN_TEX_SLOTS; slot++) {
                NvnTextureBinding *b = &cb->bindings[stage][slot];
                if (b->handle != 0u && ((uint32_t)b->handle & NVN_TEX_ID_MASK) == id)
                    binding_clear_resolution_locked(b);
            }
    }
}

static void cmdbufs_clear_all_buffer_refs_locked(void) {
    for (uint32_t i = 0; i < NVN_MAX_CMDBUFS; i++) {
        NvnCmdBuf *cb = &g_cmdbufs[i];
        if (!cb->used) continue;
        for (uint32_t j = 0; j < NVN_MAX_VSTREAMS; j++) {
            cb->vb[j].address = 0u;
            cb->vb[j].size = 0u;
            cb->vb[j].resolved = 0u;
            cb->vb[j].reserved = 0u;
        }
        cb->streams = 0u;
        cb->ib_addr = 0u;
        cb->ib_addr64 = 0u;
        cb->ib_resolved = 0u;
    }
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

// Counted under the one lock this file has (the same lock the tables use): a counter is only ever read by
// nvn_report, but a torn increment would still be a wrong number in a report that claims to be honest, and the
// critical section is one increment long.  Callers never hold g_lock when they call this.
static uint32_t tally(NvnFamily f) {
    uint32_t n;
    pthread_mutex_lock(&g_lock);
    n = ++g_family_calls[f];
    pthread_mutex_unlock(&g_lock);
    return n;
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
static bool guest_span(uint32_t guest, uint32_t size, uint32_t perm) {
    uint64_t need = (uint64_t)guest + (uint64_t)size;
    uint64_t cur = guest;
    if (guest == 0u || size == 0u || need > MHGU_AOT_GUEST_LIMIT) return false;
    while (cur < need) {
        mhgu_aot_region_info info;
        if (mhgu_aot_query((uint32_t)cur, &info).status != MHGU_AOT_OK) return false;
        if ((info.perm & perm) != perm) return false;
        if ((uint64_t)info.guest + (uint64_t)info.size <= cur) return false;  // no progress: refuse
        cur = (uint64_t)info.guest + (uint64_t)info.size;
    }
    return true;
}

static bool guest_u32(uint32_t guest, uint32_t *out) {
    if (!guest_span(guest, 4u, MHGU_AOT_PERM_R)) return false;
    *out = LD32(guest);
    return true;
}

// ---- queue records, opaque handles and the one serialized native NGR consumer ------------------------------
// Queue callers are serialized by g_queue_submit_mutex across Initialize/Finalize/decode/NGR/query.  g_lock only
// protects the short table accesses; no native SDK call, GPU wait or decoder call is made while it is held.
#define NVN_QUEUE_PHASE_RESERVED 1u
#define NVN_QUEUE_PHASE_LIVE 2u
#define NVN_QUEUE_PHASE_PUBLISH_PENDING 3u
#define NVN_QUEUE_PHASE_FINALIZING 4u
#define NVN_QUEUE_PHASE_RELEASED_PENDING_CLEAR 5u

static NvnQueue g_queues[NVN_MAX_QUEUES];
static uint32_t g_queue_generation = 1u;
static uint32_t g_queue_owners;       // live records that joined NGR; guarded by g_lock
static bool g_ngr_queue_active;       // some queue has joined NGR; guarded by g_lock
static bool g_ngr_queue_owned;        // this queue path started NGR, not an external ALREADY owner; g_lock
static pthread_mutex_t g_queue_submit_mutex = PTHREAD_MUTEX_INITIALIZER;

static void nvn_queue_lock_submit(void) {
    int rc = pthread_mutex_lock(&g_queue_submit_mutex);
    if (rc != 0) FATAL("nvn queue submit mutex lock failed (%d)\n", rc);
}

static void nvn_queue_unlock_submit(void) {
    int rc = pthread_mutex_unlock(&g_queue_submit_mutex);
    if (rc != 0) FATAL("nvn queue submit mutex unlock failed (%d)\n", rc);
}

static void nvn_queue_lock_table(void) {
    int rc = pthread_mutex_lock(&g_lock);
    if (rc != 0) FATAL("nvn queue table mutex lock failed (%d)\n", rc);
}

static void nvn_queue_unlock_table(void) {
    int rc = pthread_mutex_unlock(&g_lock);
    if (rc != 0) FATAL("nvn queue table mutex unlock failed (%d)\n", rc);
}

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

// The resident display callback consumes GXM's own copy of a native SceDisplayFrameBuf.  This slice never
// enqueues a display entry, so it is not invoked; the code is complete for a future real present and never falls
// back to an empty callback.  It takes no g_lock, touches no guest memory and points at no stack object.
static void nvn_queue_display_callback(const void *data) {
    const SceDisplayFrameBuf *fb = (const SceDisplayFrameBuf *)data;
    int rc;

    if (fb == NULL || fb->size != (SceSize)sizeof(SceDisplayFrameBuf) || fb->base == NULL ||
        fb->width == 0u || fb->height == 0u || fb->width > 4096u || fb->height > 4096u ||
        fb->pitch < fb->width || fb->pitch > 4096u ||
        fb->pixelformat != SCE_DISPLAY_PIXELFORMAT_A8B8G8R8) {
        LOG("[nvn] queue display callback: invalid native SceDisplayFrameBuf data=%p\n", data);
        FATAL("nvn queue display callback: invalid SceDisplayFrameBuf\n");
    }
    rc = sceDisplaySetFrameBuf(fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (rc != 0) {
        LOG("[nvn] queue display callback: SetFrameBuf rc=0x%x base=%p %ux%u pitch=%u\n", (unsigned)rc,
            fb->base, (unsigned)fb->width, (unsigned)fb->height, (unsigned)fb->pitch);
        FATAL("nvn queue display callback: sceDisplaySetFrameBuf failed\n");
    }
    rc = sceDisplayWaitSetFrameBuf();
    if (rc != 0) {
        LOG("[nvn] queue display callback: WaitSetFrameBuf rc=0x%x\n", (unsigned)rc);
        FATAL("nvn queue display callback: sceDisplayWaitSetFrameBuf failed\n");
    }
}

// Numeric values are the project-proven gxm_menu/provider configuration, not invented SDK values.  When the
// provider already owns a context, NGR borrows it and this config is not used to initialize it again.
static void nvn_queue_fill_ngx_config(NgxConfig *cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->init.flags = (unsigned int)SCE_GXM_INITIALIZE_FLAG_DEFAULT;
    cfg->init.displayQueueMaxPendingCount = 2u;
    cfg->init.displayQueueCallback = nvn_queue_display_callback;
    cfg->init.displayQueueCallbackDataSize = (unsigned int)sizeof(SceDisplayFrameBuf);
    cfg->init.parameterBufferSize = 0x100000u;
    cfg->blocks[NGX_BLOCK_HOST].bytes = 0x1000u;
    cfg->blocks[NGX_BLOCK_HOST].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg->blocks[NGX_BLOCK_VDM].bytes = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    cfg->blocks[NGX_BLOCK_VDM].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg->blocks[NGX_BLOCK_VERTEX].bytes = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    cfg->blocks[NGX_BLOCK_VERTEX].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg->blocks[NGX_BLOCK_FRAGMENT].bytes = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    cfg->blocks[NGX_BLOCK_FRAGMENT].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg->blocks[NGX_BLOCK_USSE].bytes = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    cfg->blocks[NGX_BLOCK_USSE].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg->attrs[0] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg->attrs[1] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg->attrs[2] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
}

static bool nvn_queue_ngr_ready(void) {
    NgrInfo info;
    NgrStatus st;

    memset(&info, 0, sizeof info);
    st = ngr_query(&info);
    return st == NGR_OK && info.snapshot_valid &&
           (info.phase == NGR_PHASE_STARTED || info.phase == NGR_PHASE_READY);
}

static bool nvn_queue_builder_span(uint32_t b, uint32_t off, uint32_t bytes, uint32_t perm) {
    if (b == 0u || off > 0x30u || bytes > 0x30u - off || b > UINT32_MAX - off) return false;
    return guest_span(b + off, bytes, perm);
}

// A call this file could only record in words (the log), never in a field.  Counted under the lock so the report's
// figure is exact.
static void note_log_only(void) {
    pthread_mutex_lock(&g_lock);
    g_log_only++;
    pthread_mutex_unlock(&g_lock);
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
static bool vertex_index_span_resolved(uint64_t address, uint32_t type, uint32_t count) {
    uint64_t element;
    if (count == 0u) return false;
    if (type == 0u) element = 1u;
    else if (type == 1u) element = 2u;
    else if (type == 2u) element = 4u;
    else return false;
    return vertex_span_resolved(address, (uint64_t)count * element);
}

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

// The supported source formats are the uncompressed 8-bit-per-channel ids from formats.c whose blocks are 1x1:
// R8 0x01..0x04, RG8 0x0D..0x10, RGBA8 0x25..0x28 and 0x38 (RGBA8 sRGB), BGRA8 0x99/0x9B.  The id is stored
// unchanged in the payload metadata; no UINT/SNORM/SRGB value is rewritten to UNORM, and no channel order is
// swapped.
static bool texel_write_format_supported(uint32_t format) {
    return (format >= 0x01u && format <= 0x04u) || (format >= 0x0Du && format <= 0x10u) ||
           (format >= 0x25u && format <= 0x28u) || format == 0x38u || format == 0x99u || format == 0x9Bu;
}

// ---- texel-transfer views --------------------------------------------------------------------------------
// The reference's WriteTexels ignores the view argument completely: it swizzles into level 0 of the
// texture's own layout (objects.c:410-418).  This port transports the linear source instead, so a view is
// accepted exactly when it names the surface that transport can represent -- level 0 alone, layer 0 alone,
// the texture's own format and target.  Swizzle and depth-stencil mode are sampling-time state and do not
// change a single transported byte, so they are accepted as the reference accepts them.  Anything wider is
// refused by name rather than silently written into the wrong surface.  (The ObserveQ run refused every UI
// upload with "non-NULL view": the game always passes a view built by SetDefaults/SetLayers/SetLevels.)
static const char *tex_view_level0_reason(uint32_t view, uint32_t format, uint32_t target) {
    uint32_t mask;
    if (view == 0u) return NULL;  // no view at all: the whole texture, as before
    if (!guest_span(view, 0x1Cu, MHGU_AOT_PERM_R)) return "view is not a readable 0x1C-byte guest span";
    mask = LD32(view);
    if (NVN_ONCE())
        LOG("[nvn] texel-transfer view %08x: setmask %#x levels %u..%u layers %u..%u format %#x target %u "
            "(texture format %#x target %u)\n", (unsigned)view, (unsigned)mask,
            (unsigned)LD16(view + 4u), (unsigned)LD16(view + 6u), (unsigned)LD16(view + 8u),
            (unsigned)LD16(view + 10u), (unsigned)LD32(view + 0xCu), (unsigned)LD32(view + 0x18u),
            (unsigned)format, (unsigned)target);
    if ((mask & 1u) != 0u && (LD16(view + 4u) != 0u || LD16(view + 6u) != 0u))
        return "view selects a level range other than level 0 alone";
    if ((mask & 2u) != 0u && (LD16(view + 8u) != 0u || LD16(view + 10u) != 0u))
        return "view selects a layer range other than layer 0 alone";
    if ((mask & 4u) != 0u && LD32(view + 0xCu) != format) return "view format differs from the texture's";
    if ((mask & 32u) != 0u && LD32(view + 0x18u) != target) return "view target differs from the texture's";
    return NULL;
}

// ---- Tegra X1 block-linear storage arithmetic -------------------------------------------------------------
// Ported as pure math from the reference (runtime/nvn/tegra.c, with builder_layout from objects.c): a GOB is
// 64 bytes by 8 rows, blocks stack GOBs vertically (block height) and in depth, and every mip level shrinks
// its block height with the level.  No swizzle is performed here -- this port transports linear payloads --
// but the SIZE must be the real one: answering 0 told the game its block-linear textures need no storage,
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
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_of(handle);
        if (cb != NULL && cb->used && cb->guest == guest) cb->recording_failed = true;
    }
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < g_procs_n; i++)
        if (!g_procs[i].bound && g_procs[i].addr == c->pc) {
            copy_name(name, sizeof name, g_procs[i].name);
            log_now = !g_procs[i].logged;
            g_procs[i].logged = true;
            known = true;
            break;
        }
    g_unimpl_calls++;
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    {
        NvnDevice *old = dev_of(LD32(guest));
        fresh = old == NULL;
        if (old != NULL && old->guest != guest) {  // the one slot is taken by another blob: a real failure
            pthread_mutex_unlock(&g_lock);
            if (NVN_ONCE())
                LOG("[nvn] nvnDeviceInitialize(%08x): device %08x already exists and NVN has exactly one; "
                    "answering false\n", (unsigned)guest, (unsigned)old->guest);
            RET(0u);
            return;
        }
        d = old;
    }
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    d->used = false;
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    g_window_origin_mode = mode;
    pthread_mutex_unlock(&g_lock);
    if (NVN_ONCE()) LOG("[nvn] window origin mode %u (raw, process lifetime)\n", (unsigned)mode);
    RET(0u);  // void in NVN; r0 would still hold the device argument, so it is cleared
}

HLE_FUNC("nvnDeviceGetWindowOriginMode", nvn_device_get_window_origin_mode) {
    uint32_t mode;
    tally(FAM_DEVICE);
    pthread_mutex_lock(&g_lock);
    mode = g_window_origin_mode;
    pthread_mutex_unlock(&g_lock);
    RET(mode);
}

// void nvnDeviceSetDepthMode(NVNdevice *, NVNdepthMode): same two-static reference shape as the window origin.
HLE_FUNC("nvnDeviceSetDepthMode", nvn_device_set_depth_mode) {
    uint32_t mode = ARG(1);
    tally(FAM_DEVICE);
    pthread_mutex_lock(&g_lock);
    g_depth_mode = mode;
    pthread_mutex_unlock(&g_lock);
    if (NVN_ONCE()) LOG("[nvn] depth mode %u (raw, process lifetime)\n", (unsigned)mode);
    RET(0u);  // void in NVN
}

HLE_FUNC("nvnDeviceGetDepthMode", nvn_device_get_depth_mode) {
    uint32_t mode;
    tally(FAM_DEVICE);
    pthread_mutex_lock(&g_lock);
    mode = g_depth_mode;
    pthread_mutex_unlock(&g_lock);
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
// every CPU write to a pool's storage went through the bridge's checked copy into native memory, and the
// native GPU consumers (the GXM scene and the captured texture payloads) read that same native memory --
// there is no CP15 cache line in between that this call could maintain.  So the honest port is the accepted
// no-op the reference's null backend itself uses (backend_null.c:16), stated once per pool.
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
    pthread_mutex_lock(&g_lock);
    p = pool_of(handle);
    if (p == NULL) {
        pthread_mutex_unlock(&g_lock);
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
        // The parent storage is gone: no reader may resurrect this payload from the old VA.  The payload API
        // still rechecks the live parent, and freeing under g_lock cannot race a copy or a writer's staging.
        texture_payload_free_locked(t);
        t->pool = 0u;
        t->pool_guest = 0u;
        t->pool_id = 0u;
        t->address = 0u;
        texreg_clear_texture_locked(t->handle);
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
        texreg_clear_pool_locked(tp->handle);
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
    cmdbufs_clear_all_texture_locked();
    cmdbufs_clear_all_buffer_refs_locked();
    pthread_mutex_unlock(&g_lock);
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
            "pool(s) and %u sampler pool(s) invalidated; every resolved cmdbuffer texture address cleared\n",
            (unsigned)guest, (unsigned)pool_handle, (unsigned long long)pool_id, (unsigned)child_n,
            (unsigned)sampler_child_n);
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
    pthread_mutex_lock(&g_lock);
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
                    texreg_clear_pool_locked(handle);
                    cmdbufs_clear_texture_pool_locked(handle);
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
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    tp = texpool_of(handle);
    if (tp == NULL) {
        pthread_mutex_unlock(&g_lock);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTexturePoolFinalize(%08x): no live texture-pool handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    pool_handle = tp->handle;
    pool_id = tp->id;
    tp->used = false;
    texreg_clear_pool_locked(pool_handle);
    cmdbufs_clear_texture_pool_locked(pool_handle);
    pthread_mutex_unlock(&g_lock);
    ST32(guest, 0u);
    if (first)
        LOG("[nvn] nvnTexturePoolFinalize(%08x): texture pool %u (debug id %llu) released; its registrations "
            "and resolved cmdbuffer texture addresses were cleared\n", (unsigned)guest, (unsigned)pool_handle,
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
        pthread_mutex_lock(&g_lock);
        NvnTexPool *tp = texpool_of(handle);
        if (tp != NULL) {
            answer = tp->parent_memory_pool_guest;
            found = true;
        }
        pthread_mutex_unlock(&g_lock);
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
        pthread_mutex_lock(&g_lock);
        NvnTexPool *tp = texpool_of(handle);
        if (tp != NULL) {
            answer = tp->offset;
            found = true;
        }
        pthread_mutex_unlock(&g_lock);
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
        pthread_mutex_lock(&g_lock);
        NvnTexPool *tp = texpool_of(handle);
        if (tp != NULL) {
            answer = tp->count;
            found = true;
        }
        pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    s = sampler_of(handle);
    if (s != NULL && s->guest == guest) {
        *st = s->state;
        ok = true;
    }
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    s = sampler_claim_locked(guest);
    if (s != NULL) {
        s->state = st;
        handle = s->handle;
    }
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    s = sampler_of(handle);
    if (s != NULL && s->guest == guest) {
        s->used = false;
        live = true;
    }
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    sp = samplerpool_of(handle);
    if (sp != NULL && sp->guest == guest) {
        sp->used = false;
        samplerreg_clear_pool_locked(sp->handle);
        sp->generation = sampler_new_generation_locked();
        live = true;
    }
    pthread_mutex_unlock(&g_lock);
    if (live) ST32(guest, 0u);
    RET(0u);
}

HLE_FUNC("nvnSamplerPoolSetDebugLabel", nvn_sampler_pool_set_debug_label) { RET(0u); }

HLE_FUNC("nvnSamplerPoolGetMemoryPool", nvn_sampler_pool_get_memory_pool) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    if (guest_u32(guest, &handle)) {
        pthread_mutex_lock(&g_lock);
        NvnSamplerPool *sp = samplerpool_of(handle);
        if (sp != NULL && sp->guest == guest) answer = sp->parent_memory_pool_guest;
        pthread_mutex_unlock(&g_lock);
    }
    RET(answer);
}

HLE_FUNC("nvnSamplerPoolGetMemoryOffset", nvn_sampler_pool_get_memory_offset) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    if (guest_u32(guest, &handle)) {
        pthread_mutex_lock(&g_lock);
        NvnSamplerPool *sp = samplerpool_of(handle);
        if (sp != NULL && sp->guest == guest) answer = sp->offset;
        pthread_mutex_unlock(&g_lock);
    }
    RET(answer);
}

HLE_FUNC("nvnSamplerPoolGetSize", nvn_sampler_pool_get_size) {
    uint32_t guest = ARG(0), handle = 0u, answer = 0u;
    if (guest_u32(guest, &handle)) {
        pthread_mutex_lock(&g_lock);
        NvnSamplerPool *sp = samplerpool_of(handle);
        if (sp != NULL && sp->guest == guest) answer = sp->count;
        pthread_mutex_unlock(&g_lock);
    }
    RET(answer);
}

HLE_FUNC("nvnSamplerPoolRegisterSampler", nvn_sampler_pool_register_sampler) {
    uint32_t pool_guest = ARG(0), sampler_guest = ARG(2), pool_handle = 0u, sampler_handle = 0u;
    int32_t id = (int32_t)ARG(1);
    bool ok = false;
    tally(FAM_TEXTURE);
    if (guest_u32(pool_guest, &pool_handle) && guest_u32(sampler_guest, &sampler_handle)) {
        pthread_mutex_lock(&g_lock);
        NvnSamplerPool *sp = samplerpool_of(pool_handle);
        NvnSampler *s = sampler_of(sampler_handle);
        if (sp != NULL && sp->guest == pool_guest && s != NULL && s->guest == sampler_guest)
            ok = samplerreg_set_locked(sp, id, &s->state, sampler_handle, sampler_guest);
        pthread_mutex_unlock(&g_lock);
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
        pthread_mutex_lock(&g_lock);
        NvnSamplerPool *sp = samplerpool_of(pool_handle);
        if (sp != NULL && sp->guest == pool_guest)
            ok = samplerreg_set_locked(sp, id, &st, 0u, builder);
        pthread_mutex_unlock(&g_lock);
    }
    if (!ok && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnSamplerPoolRegisterSamplerBuilder(%08x, id %d, %08x): builder/pool invalid or id "
            "outside 0..%u; no entry changed\n", (unsigned)pool_guest, (int)id, (unsigned)builder,
            (unsigned)NVN_SAMPLERPOOL_MAX_COUNT);
    RET(0u);
}

// ---- programs -------------------------------------------------------------------------------------------
// The host program is a fixed BSS record; the guest NVNprogram holds only its opaque handle at +0.  The id is a
// lifetime identity, while source_epoch advances only when SetShaders replaces the source array.  A command
// record stores handle+id, so a later reinit cannot revive an old binding; it stores no source_epoch, because
// the execution-time decoder must freeze the source content current when the draw is submitted.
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
    for (uint32_t i = 0; i < NVN_MAX_PROGRAMS; i++) {
        if (g_programs[i].used && g_programs[i].guest == guest) {
            p = &g_programs[i];
            break;
        }
        if (p == NULL && !g_programs[i].used) p = &g_programs[i];
    }
    if (p == NULL) return NULL;
    memset(p, 0, sizeof *p);
    p->used = true;
    p->handle = NVN_HANDLE(NVN_KIND_PROGRAM, (uint32_t)(p - g_programs));
    p->guest = guest;
    p->id = g_next_id++;
    return p;
}

// The one known source-content profile pair.  Only the SHA-256 digest and fixed extent are constants here;
// no source-code bytes or GPU payload are embedded.  The runtime path below reads opaque guest bytes and
// compares a checksum: it never decodes an opcode, scans for BRA/EXIT, infers a length, translates
// Maxwell/SASS, or executes anything.
#define NVN_XYUV_SOURCE_OFFSET 0x30u
#define NVN_XYUV_VS_SOURCE_BYTES 248u
#define NVN_XYUV_FS_SOURCE_BYTES 184u

static const uint8_t nvn_xyuv_vs_sha256[GR_SHA256_BYTES] = {
    0x99, 0x32, 0x93, 0x8d, 0x13, 0x1d, 0x1b, 0x24, 0xd6, 0x18, 0x5f, 0xee, 0xa2, 0x8b, 0x95, 0xff,
    0x86, 0xc7, 0xe1, 0x4c, 0x4a, 0xef, 0x9d, 0x65, 0x3c, 0x3d, 0xc0, 0xf1, 0x7a, 0x03, 0x13, 0x53,
};

static const uint8_t nvn_xyuv_fs_sha256[GR_SHA256_BYTES] = {
    0x37, 0xd0, 0x21, 0x06, 0x45, 0x8b, 0x40, 0xcd, 0x14, 0xec, 0x30, 0x98, 0xa8, 0x79, 0x88, 0xda,
    0x1a, 0xb3, 0x66, 0x12, 0x75, 0x6c, 0x86, 0x5d, 0x08, 0x7d, 0xaa, 0x56, 0xb6, 0x1d, 0x1c, 0xb0,
};

// True only for an exact full-content match of NVN stage 0 (VS, 248 bytes) or stage 1 (FS, 184 bytes).  A
// failed read or mismatch returns false without rejecting the generalized source metadata already accepted.
static bool program_read_xyuv_profile(const NvnProgramStage *st) {
    uint8_t src[NVN_XYUV_VS_SOURCE_BYTES];  // max extent, small stack only; no block or malloc
    uint8_t got[GR_SHA256_BYTES];
    const uint8_t *want;
    gr_sha256_ctx sha;
    mhgu_aot_result rr;
    uint32_t start, len;

    if (st->stage == 0u) {
        len = NVN_XYUV_VS_SOURCE_BYTES;
        want = nvn_xyuv_vs_sha256;
    } else if (st->stage == 1u) {
        len = NVN_XYUV_FS_SOURCE_BYTES;
        want = nvn_xyuv_fs_sha256;
    } else {
        return false;  // only the proven NVN VS/FS pair; PMF stage 0/4 is a different namespace
    }
    if (st->code_addr > (uint64_t)UINT32_MAX - NVN_XYUV_SOURCE_OFFSET) return false;
    start = (uint32_t)st->code_addr + NVN_XYUV_SOURCE_OFFSET;
    if ((uint64_t)start + (uint64_t)len > (uint64_t)UINT32_MAX + 1u) return false;
    if (!guest_span(start, len, MHGU_AOT_PERM_R)) return false;
    rr = mhgu_aot_read(start, len, src);
    if (rr.status != MHGU_AOT_OK) return false;
    gr_sha256_init(&sha);
    gr_sha256_update(&sha, src, len);
    gr_sha256_final(&sha, got);
    return memcmp(got, want, sizeof got) == 0;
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
    {
        gr_sha256_ctx sha;
        gr_sha256_init(&sha);
        gr_sha256_update(&sha, header, sizeof header);
        gr_sha256_final(&sha, st.header_sha256);
    }
    st.known_xyuv_profile = program_read_xyuv_profile(&st);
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
    pthread_mutex_lock(&g_lock);
    p = prog_of(handle);
    if (p == NULL || !p->used || p->guest != guest) {
        pthread_mutex_unlock(&g_lock);
        goto done;
    }
    program_id = p->id;
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    p = prog_of(handle);
    if (p == NULL || !p->used || p->guest != guest || p->id != program_id ||
        p->source_epoch == UINT64_MAX) {
        pthread_mutex_unlock(&g_lock);
        goto done;
    }
    p->source_epoch++;
    memcpy(p->stages, tmp, sizeof tmp);
    p->stage_mask = seen;
    p->stage_count = stage_count;
    p->source_metadata_accepted = 1u;
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    p = program_claim_locked(guest);
    if (p != NULL) {
        handle = p->handle;
        id = p->id;
        publish(guest, handle);
    }
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    if (guest_u32(guest, &handle)) {
        p = prog_of(handle);
        if (p != NULL && p->used && p->guest == guest) {
            old_handle = p->handle;
            old_id = p->id;
            memset(p, 0, sizeof *p);
        }
    }
    ST32(guest, 0u);
    pthread_mutex_unlock(&g_lock);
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

// RegisterTexture and RegisterImage are the same reference path (both call register_texture), so both are
// implemented from one helper.  The id is int32 and must be in [0, count); the texture object pointer must be
// a readable 4-byte guest span and its +0 word must name a live texture.  A non-NULL view is recorded only as
// an identity plus the "unapplied" flag: its size/layout is not read and no shader use is claimed.
static void texture_pool_register_common(Cpu *c, bool image, bool first) {
    uint32_t pool_guest = ARG(0), id_raw = ARG(1), texture_guest = ARG(2), view = ARG(3);
    int32_t id = (int32_t)id_raw;
    uint32_t pool_handle = 0u, texture_handle = 0u, refused = 0u;
    bool ok = false;

    if (pool_guest != 0u && texture_guest != 0u && guest_u32(pool_guest, &pool_handle) &&
        guest_u32(texture_guest, &texture_handle)) {
        pthread_mutex_lock(&g_lock);
        NvnTexPool *pool = texpool_of(pool_handle);
        NvnTexture *texture = tex_of(texture_handle);
        NvnPool *pool_mem = NULL;
        if (pool != NULL && pool->guest == pool_guest)
            pool_mem = pool->parent_memory_pool_handle ? pool_of(pool->parent_memory_pool_handle) : NULL;
        if (pool != NULL && texture != NULL && id >= 0 && (uint32_t)id < pool->count &&
            pool_mem != NULL && pool_mem->guest == pool->parent_memory_pool_guest &&
            pool_mem->id == pool->parent_memory_pool_id && texture->guest == texture_guest &&
            texture_parent_live_locked(texture, NULL)) {
            NvnTexRegistration *r = texreg_claim_locked(pool_handle, id);
            if (r != NULL) {
                r->texture_handle = texture_handle;
                r->texture_guest = texture_guest;
                r->view_present = view != 0u;
                r->view_guest = view;
                cmdbufs_clear_texture_slot_locked(pool_handle, (uint32_t)id);
                ok = true;
            }
        }
        if (!ok) g_texreg_refused++;
        refused = g_texreg_refused;
        pthread_mutex_unlock(&g_lock);
    } else {
        pthread_mutex_lock(&g_lock);
        g_texreg_refused++;
        refused = g_texreg_refused;
        pthread_mutex_unlock(&g_lock);
    }
    if (first) {
        LOG("[nvn] nvnTexturePoolRegister%s(%08x, id %d, texture %08x, view %08x): %s; %s\n",
            image ? "Image" : "Texture", (unsigned)pool_guest, (int)id, (unsigned)texture_guest, (unsigned)view,
            ok ? "registered under this (pool, id)" : "REFUSED (key/span/range/lifetime invalid or table full)",
            view != 0u ? "view pointer recorded as an unapplied identity, not read" : "no view");
    } else if (!ok && refused <= 8u) {
        LOG("[nvn] nvnTexturePoolRegister%s: refused key (pool %08x, id %d); %u registration(s) refused so "
            "far\n", image ? "Image" : "Texture", (unsigned)pool_handle, (int)id, (unsigned)refused);
    }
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
    buf = buf_new(guest);
    if (buf == NULL) {
        if (first) LOG("[nvn] nvnBufferInitialize(%08x): all %u buffer records are in use; answering false\n",
                       (unsigned)guest, (unsigned)NVN_MAX_BUFFERS);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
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
        buf->used = false;
        pthread_mutex_unlock(&g_lock);
        if (first)
            LOG("[nvn] nvnBufferInitialize(%08x): memory-pool object %08x is not live/matching or the "
                "offset/size is outside its storage; answering false, no buffer published\n", (unsigned)guest,
                (unsigned)pool_guest);
        RET(0u);
        return;
    }
    {
        bool reinit = false;
        for (uint32_t i = 0; i < NVN_MAX_BUFFERS; i++) {
            if (!g_buffers[i].used || g_buffers[i].guest != guest || &g_buffers[i] == buf) continue;
            memset(&g_buffers[i], 0, sizeof g_buffers[i]);
            reinit = true;
        }
        if (reinit) cmdbufs_clear_all_buffer_refs_locked();
    }
    buf->pool = pool_handle;
    buf->pool_guest = pool_guest;
    buf->pool_id = pool_id;
    buf->offset = offset;
    buf->size = size;
    buf->address = address;
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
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
    if (size != 0u && !guest_span((uint32_t)address, size, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W)) {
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
    pthread_mutex_lock(&g_lock);
    if (buf != NULL && buf->used && buf->guest == guest) v = buf->id;
    pthread_mutex_unlock(&g_lock);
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
    NvnBuffer *buf = guest ? buf_of(LD32(guest)) : NULL;

    tally(FAM_BUFFER);
    if (buf == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnBufferFinalize(%08x): no live buffer handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    buf->used = false;
    cmdbufs_clear_all_buffer_refs_locked();
    pthread_mutex_unlock(&g_lock);
    ST32(guest, 0u);
    if (NVN_ONCE())
        LOG("[nvn] nvnBufferFinalize(%08x): buffer %u (debug id %llu) released\n", (unsigned)guest,
            (unsigned)buf->handle, (unsigned long long)buf->id);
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
// otherwise), and the GL name at +0x58.  A packaged texture is a resource path this port does not
// consume (the texel capture path is WriteTexels), but the builder's guest state is still kept whole,
// so a later Get* answers exactly what the game stored.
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
    pthread_mutex_lock(&g_lock);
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
        pthread_mutex_unlock(&g_lock);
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
        texture_payload_free_locked(old);  // same guest reinitialized: release the old owned linear copy
        texreg_clear_texture_locked(old->handle);
        cmdbufs_clear_texture_locked(old->handle);
        memset(old, 0, sizeof *old);
    }
    texreg_clear_texture_locked(t->handle);
    cmdbufs_clear_texture_locked(t->handle);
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
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    t = tex_of(handle);
    if (t != NULL && t->used && t->guest == guest) {
        sw[0] = t->swizzle[0];
        sw[1] = t->swizzle[1];
        sw[2] = t->swizzle[2];
        sw[3] = t->swizzle[3];
        found = true;
    }
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    t = tex_of(handle);
    if (t != NULL && t->used && t->guest == guest) {
        mode = t->depth_stencil_mode;
        found = true;
    }
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    t = tex_of(handle);
    if (t == NULL) {
        pthread_mutex_unlock(&g_lock);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureFinalize(%08x): no live texture handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    texture_handle = t->handle;
    texture_id = t->id;
    texture_payload_free_locked(t);
    t->used = false;
    texreg_clear_texture_locked(texture_handle);
    cmdbufs_clear_texture_locked(texture_handle);
    pthread_mutex_unlock(&g_lock);
    ST32(guest, 0u);
    if (first)
        LOG("[nvn] nvnTextureFinalize(%08x): texture %u (debug id %llu) released; its texture-pool "
            "registrations and resolved cmdbuffer texture addresses were cleared and its owned linear payload "
            "(if any) was freed; no GPU resource exists to destroy\n", (unsigned)guest, (unsigned)texture_handle,
            (unsigned long long)texture_id);
    RET(0u);
}

// void nvnTextureWriteTexels(NVNtexture *, const NVNtextureView *, const NVNtextureRegion *, const void *):
// The original entry point is (texture, view, region, data), region an int32[6] {x,y,z,w,h,d}, data a linear
// source.  This port does not write the guest's block-linear texture and does not swizzle: it captures the
// source bytes as an owned linear payload for a later native GXM scene consumer.  The accepted subset is the
// one this file can prove: NULL view, one level, samples 0 or 1 (both non-MSAA; the reference's builder default
// is 0), target 2D (the reference's SetDefaults writes 1 and comments "2D"), depth 1, a full level-0 region at
// origin 0,0,0 with width==t.width and height==t.height and d==1, a 1x1-block R8/RG8/RGBA8/BGRA8 format, and a
// source row stride of width*bytes/block.  UINT/SNORM/SRGB ids keep their original format id; there is no
// channel swap or colour conversion.  Anything else is refused and invalidates the texture's payload rather
// than publishing a partial or guessed image.
HLE_FUNC("nvnTextureWriteTexels", nvn_texture_write_texels) {
    uint32_t texture_guest = ARG(0), view_guest = ARG(1), region_guest = ARG(2), data_guest = ARG(3);
    uint32_t texture_handle = 0u, width = 0u, height = 0u, format = 0u, target = 0u;
    uint32_t depth = 0u, levels = 0u, samples = 0u, published_handle = 0u;
    uint64_t texture_id = 0u, row_bytes = 0u, total_bytes = 0u, published_revision = 0u;
    const NvnFmt *f = NULL;
    int32_t region[6];
    uint8_t *staging = NULL;
    const char *why = NULL;
    bool first = NVN_ONCE();
    bool reserved = false, ok = false;
    NvnTexture *t;

    tally(FAM_TEXTURE);
    memset(region, 0, sizeof region);
    if (texture_guest == 0u || !guest_u32(texture_guest, &texture_handle)) {
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureWriteTexels(%08x): the object's +0 word is not a readable guest 4-byte span; no "
                "texture touched\n", (unsigned)texture_guest);
        RET(0u);
        return;
    }
    // Take the queue-submit serialization before g_lock: Present checks the same sticky flag under this pair,
    // so a CPU payload cannot change between its check and the GPU copy.  Never wait for submit under g_lock.
    nvn_queue_lock_submit();
    pthread_mutex_lock(&g_lock);
    t = tex_of(texture_handle);
    if (t == NULL || !t->used || t->guest != texture_guest) {
        pthread_mutex_unlock(&g_lock);
        nvn_queue_unlock_submit();
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureWriteTexels(%08x): no live texture handle there; no texture touched\n",
                (unsigned)texture_guest);
        RET(0u);
        return;
    }
    t->cpu_touched = true;  // sticky for this id: set before invalidation/param reads; a later failure keeps it
    if (t->payload_write_active) {
        pthread_mutex_unlock(&g_lock);
        nvn_queue_unlock_submit();
        if (first || spend(&g_tex_write_refused, 8u))
            LOG("[nvn] nvnTextureWriteTexels(%08x): another write is still staging for texture %u (debug id "
                "%llu); refusing this one, payload stays invalid\n", (unsigned)texture_guest, (unsigned)t->handle,
                (unsigned long long)t->id);
        RET(0u);
        return;
    }
    texture_id = t->id;
    width = t->width;
    height = t->height;
    format = t->format;
    target = t->target;
    depth = t->depth;
    levels = t->levels;
    samples = t->samples;
    // Invalidate before any guest read: from here until a successful publish, a Draw snapshot must not name the
    // old bytes as this write's result.  The old allocation is retained (still budget-accounted) until a later
    // successful write, reinitialization or Finalize frees it.
    t->payload_valid = false;
    t->upload_revision = 0u;
    t->payload_write_active = true;
    pthread_mutex_unlock(&g_lock);

    why = tex_view_level0_reason(view_guest, format, target);
    if (why != NULL) goto fail;
    if (target != 1u) {
        why = "target is not the reference's 2D value 1";
        goto fail;
    }
    if (depth != 1u || levels != 1u || samples > 1u) {
        why = "depth/levels not 1 or samples > 1 (MSAA)";
        goto fail;
    }
    if (width == 0u || height == 0u) {
        why = "zero-width/height texture";
        goto fail;
    }
    f = fmt_of(format);
    if (f == NULL || f->bw != 1u || f->bh != 1u || !texel_write_format_supported(format)) {
        why = "format is not one of the supported linear R8/RG8/RGBA8/BGRA8 ids";
        goto fail;
    }
    if (!guest_span(region_guest, 24u, MHGU_AOT_PERM_R) ||
        mhgu_aot_read(region_guest, 24u, region).status != MHGU_AOT_OK) {
        why = "region is not a readable 24-byte guest span";
        goto fail;
    }
    if (region[0] != 0 || region[1] != 0 || region[2] != 0 || region[5] != 1 || region[3] < 0 ||
        region[4] < 0 || (uint32_t)region[3] != width || (uint32_t)region[4] != height) {
        why = "region is not the full level 0 (origin 0,0,0, width x height x 1)";
        goto fail;
    }
    row_bytes = (uint64_t)width * (uint64_t)f->bytes;
    if (row_bytes == 0u || row_bytes > UINT64_MAX / (uint64_t)height) {
        why = "width * bytes/block * height overflows uint64";
        goto fail;
    }
    total_bytes = row_bytes * (uint64_t)height;
    if (total_bytes == 0u || total_bytes > NVN_TEX_PAYLOAD_MAX_BYTES) {
        why = "payload is empty or larger than the 16 MiB per-texture cap";
        goto fail;
    }
    if (data_guest == 0u || !guest_span(data_guest, (uint32_t)total_bytes, MHGU_AOT_PERM_R)) {
        why = "source is not a readable width*bytes*height guest span";
        goto fail;
    }
    pthread_mutex_lock(&g_lock);
    reserved = texture_payload_budget_reserve_locked(total_bytes);
    pthread_mutex_unlock(&g_lock);
    if (!reserved) {
        why = "global 64 MiB payload budget would be exceeded";
        goto fail;
    }
    staging = malloc((size_t)total_bytes);
    if (staging == NULL) {
        why = "staging malloc failed";
        goto fail;
    }
    if (mhgu_aot_read(data_guest, (uint32_t)total_bytes, staging).status != MHGU_AOT_OK) {
        why = "source guest read failed";
        goto fail;
    }
    pthread_mutex_lock(&g_lock);
    t = tex_of(texture_handle);
    if (t != NULL && t->used && t->guest == texture_guest && t->id == texture_id &&
        t->target == target && t->width == width && t->height == height && t->depth == depth &&
        t->levels == levels && t->samples == samples && t->format == format &&
        texture_parent_live_locked(t, NULL)) {
        if (g_next_upload_revision == UINT64_MAX) {
            why = "upload revision counter exhausted";
        } else {
            texture_payload_free_locked(t);  // frees the retained old allocation under the same lock
            t->payload = staging;
            t->payload_bytes = total_bytes;
            t->payload_rowstride = (uint32_t)row_bytes;
            t->payload_valid = true;
            t->payload_write_active = false;
            t->upload_revision = g_next_upload_revision++;
            published_handle = t->handle;
            published_revision = t->upload_revision;
            staging = NULL;    // ownership moved into the record
            reserved = false;  // its reservation is now a live-payload charge
            ok = true;
        }
    } else {
        why = "texture or parent changed while staging";
    }
    if (!ok && t != NULL && t->used && t->guest == texture_guest && t->id == texture_id) {
        t->payload_valid = false;
        t->upload_revision = 0u;
        t->payload_write_active = false;
    }
    pthread_mutex_unlock(&g_lock);
    if (!ok) goto fail;
    nvn_queue_unlock_submit();
    if (first)
        LOG("[nvn] nvnTextureWriteTexels(%08x, view NULL, region %08x, data %08x): captured texture %u (debug "
            "id %llu) fmt %#x %ux%u linear, row stride %llu, %llu bytes, upload revision %llu; transport copy "
            "only, no guest block-linear write and no CPU colour conversion\n", (unsigned)texture_guest,
            (unsigned)region_guest, (unsigned)data_guest, (unsigned)published_handle,
            (unsigned long long)texture_id, (unsigned)format, (unsigned)width, (unsigned)height,
            (unsigned long long)row_bytes, (unsigned long long)total_bytes,
            (unsigned long long)published_revision);
    RET(0u);
    return;

fail:
    pthread_mutex_lock(&g_lock);
    t = tex_of(texture_handle);
    if (t != NULL && t->used && t->guest == texture_guest && t->id == texture_id) {
        t->payload_valid = false;
        t->upload_revision = 0u;
        t->payload_write_active = false;
    }
    pthread_mutex_unlock(&g_lock);
    if (staging != NULL) free(staging);
    if (reserved) {
        pthread_mutex_lock(&g_lock);
        texture_payload_budget_release_locked(total_bytes);
        pthread_mutex_unlock(&g_lock);
    }
    nvn_queue_unlock_submit();
    if (first || spend(&g_tex_write_refused, 8u))
        LOG("[nvn] nvnTextureWriteTexels(%08x, view %08x, region %08x, data %08x): refused (%s); texture %u "
            "(debug id %llu) payload is invalid until a supported write succeeds\n", (unsigned)texture_guest,
            (unsigned)view_guest, (unsigned)region_guest, (unsigned)data_guest, why != NULL ? why : "unknown",
            (unsigned)texture_handle, (unsigned long long)texture_id);
    RET(0u);
}

// void nvnTextureWriteTexelsStrided(NVNtexture *, const NVNtextureView *, const NVNtextureRegion *,
// const void *, ptrdiff_t rowStride): the reference logs 'not implemented' and returns (objects.c:419);
// this port can do the honest thing instead, because its WriteTexels already captures the linear source
// row by row -- the strided variant is the same validation with the source row pitch taken from the
// argument instead of width*bytes.  Rows are copied one at a time (each row a checked read), so a stride
// that walks outside mapped memory is refused without a partial publish.
HLE_FUNC("nvnTextureWriteTexelsStrided", nvn_texture_write_texels_strided) {
    uint32_t texture_guest = ARG(0), view_guest = ARG(1), region_guest = ARG(2), data_guest = ARG(3);
    uint32_t row_stride = ARG(4);
    uint32_t texture_handle = 0u, width = 0u, height = 0u, format = 0u, target = 0u;
    uint32_t depth = 0u, levels = 0u, samples = 0u, published_handle = 0u;
    uint64_t texture_id = 0u, row_bytes = 0u, total_bytes = 0u, published_revision = 0u;
    const NvnFmt *f = NULL;
    int32_t region[6];
    uint8_t *staging = NULL;
    const char *why = NULL;
    bool first = NVN_ONCE();
    bool reserved = false, ok = false;
    NvnTexture *t;

    tally(FAM_TEXTURE);
    memset(region, 0, sizeof region);
    if (texture_guest == 0u || !guest_u32(texture_guest, &texture_handle)) {
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureWriteTexelsStrided(%08x): the object's +0 word is not a readable guest "
                "4-byte span; no texture touched\n", (unsigned)texture_guest);
        RET(0u);
        return;
    }
    nvn_queue_lock_submit();
    pthread_mutex_lock(&g_lock);
    t = tex_of(texture_handle);
    if (t == NULL || !t->used || t->guest != texture_guest) {
        pthread_mutex_unlock(&g_lock);
        nvn_queue_unlock_submit();
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureWriteTexelsStrided(%08x): no live texture handle there; no texture touched\n",
                (unsigned)texture_guest);
        RET(0u);
        return;
    }
    t->cpu_touched = true;
    if (t->payload_write_active) {
        pthread_mutex_unlock(&g_lock);
        nvn_queue_unlock_submit();
        if (first || spend(&g_tex_write_refused, 8u))
            LOG("[nvn] nvnTextureWriteTexelsStrided(%08x): another write is still staging for texture %u; "
                "refusing this one, payload stays invalid\n", (unsigned)texture_guest,
                (unsigned)t->handle);
        RET(0u);
        return;
    }
    texture_id = t->id;
    width = t->width;
    height = t->height;
    format = t->format;
    target = t->target;
    depth = t->depth;
    levels = t->levels;
    samples = t->samples;
    t->payload_valid = false;
    t->upload_revision = 0u;
    t->payload_write_active = true;
    pthread_mutex_unlock(&g_lock);

    why = tex_view_level0_reason(view_guest, format, target);
    if (why != NULL) goto fail2;
    if (target != 1u) { why = "target is not the reference's 2D value 1"; goto fail2; }
    if (depth != 1u || levels != 1u || samples > 1u) {
        why = "depth/levels not 1 or samples > 1 (MSAA)";
        goto fail2;
    }
    if (width == 0u || height == 0u) { why = "zero-width/height texture"; goto fail2; }
    f = fmt_of(format);
    if (f == NULL || f->bw != 1u || f->bh != 1u || !texel_write_format_supported(format)) {
        why = "format is not one of the supported linear R8/RG8/RGBA8/BGRA8 ids";
        goto fail2;
    }
    if (!guest_span(region_guest, 24u, MHGU_AOT_PERM_R) ||
        mhgu_aot_read(region_guest, 24u, region).status != MHGU_AOT_OK) {
        why = "region is not a readable 24-byte guest span";
        goto fail2;
    }
    if (region[0] != 0 || region[1] != 0 || region[2] != 0 || region[5] != 1 || region[3] < 0 ||
        region[4] < 0 || (uint32_t)region[3] != width || (uint32_t)region[4] != height) {
        why = "region is not the full level 0 (origin 0,0,0, width x height x 1)";
        goto fail2;
    }
    row_bytes = (uint64_t)width * (uint64_t)f->bytes;
    if (row_stride == 0u || row_stride < row_bytes) {
        why = "row stride is zero or narrower than a full row";
        goto fail2;
    }
    if (row_stride != 0u && (uint64_t)row_stride * (uint64_t)height > MHGU_AOT_GUEST_LIMIT) {
        why = "row stride * height leaves the guest space";
        goto fail2;
    }
    total_bytes = row_bytes * (uint64_t)height;
    if (total_bytes == 0u || total_bytes > NVN_TEX_PAYLOAD_MAX_BYTES) {
        why = "payload is empty or larger than the 16 MiB per-texture cap";
        goto fail2;
    }
    if (data_guest == 0u) { why = "null source"; goto fail2; }
    {
        uint64_t src_end = (uint64_t)data_guest + (uint64_t)row_stride * (uint64_t)height;
        if (src_end > MHGU_AOT_GUEST_LIMIT || src_end > (uint64_t)UINT32_MAX + 1u) {
            why = "source rows walk outside the guest space";
            goto fail2;
        }
    }
    pthread_mutex_lock(&g_lock);
    reserved = texture_payload_budget_reserve_locked(total_bytes);
    pthread_mutex_unlock(&g_lock);
    if (!reserved) { why = "global 64 MiB payload budget would be exceeded"; goto fail2; }
    staging = malloc((size_t)total_bytes);
    if (staging == NULL) { why = "staging malloc failed"; goto fail2; }
    {
        uint32_t y;
        for (y = 0u; y < height; y++) {
            uint32_t src = data_guest + y * row_stride;
            if (mhgu_aot_read(src, (uint32_t)row_bytes, staging + (size_t)(y * row_bytes)).status !=
                MHGU_AOT_OK) {
                why = "a source row read failed";
                goto fail2;
            }
        }
    }
    pthread_mutex_lock(&g_lock);
    t = tex_of(texture_handle);
    if (t != NULL && t->used && t->guest == texture_guest && t->id == texture_id &&
        t->target == target && t->width == width && t->height == height && t->depth == depth &&
        t->levels == levels && t->samples == samples && t->format == format &&
        texture_parent_live_locked(t, NULL)) {
        if (g_next_upload_revision == UINT64_MAX) {
            why = "upload revision counter exhausted";
        } else {
            texture_payload_free_locked(t);
            t->payload = staging;
            t->payload_bytes = total_bytes;
            t->payload_rowstride = (uint32_t)row_bytes;
            t->payload_valid = true;
            t->payload_write_active = false;
            t->upload_revision = g_next_upload_revision++;
            published_handle = t->handle;
            published_revision = t->upload_revision;
            staging = NULL;
            reserved = false;
            ok = true;
        }
    } else {
        why = "texture or parent changed while staging";
    }
    if (!ok && t != NULL && t->used && t->guest == texture_guest && t->id == texture_id) {
        t->payload_valid = false;
        t->upload_revision = 0u;
        t->payload_write_active = false;
    }
    pthread_mutex_unlock(&g_lock);
    if (!ok) goto fail2;
    nvn_queue_unlock_submit();
    if (first)
        LOG("[nvn] nvnTextureWriteTexelsStrided(%08x, region %08x, data %08x, stride %u): captured texture %u "
            "(debug id %llu) fmt %#x %ux%u, %llu bytes, upload revision %llu (row-by-row capture; the "
            "reference refuses this call, this port can honour it)\n", (unsigned)texture_guest,
            (unsigned)region_guest, (unsigned)data_guest, (unsigned)row_stride, (unsigned)published_handle,
            (unsigned long long)texture_id, (unsigned)format, (unsigned)width, (unsigned)height,
            (unsigned long long)total_bytes, (unsigned long long)published_revision);
    RET(0u);
    return;

fail2:
    pthread_mutex_lock(&g_lock);
    t = tex_of(texture_handle);
    if (t != NULL && t->used && t->guest == texture_guest && t->id == texture_id) {
        t->payload_valid = false;
        t->upload_revision = 0u;
        t->payload_write_active = false;
    }
    pthread_mutex_unlock(&g_lock);
    if (staging != NULL) free(staging);
    if (reserved) {
        pthread_mutex_lock(&g_lock);
        texture_payload_budget_release_locked(total_bytes);
        pthread_mutex_unlock(&g_lock);
    }
    nvn_queue_unlock_submit();
    if (first || spend(&g_tex_write_refused, 8u))
        LOG("[nvn] nvnTextureWriteTexelsStrided(%08x, region %08x, data %08x, stride %u): refused (%s); "
            "texture %u payload is invalid until a supported write succeeds\n", (unsigned)texture_guest,
            (unsigned)region_guest, (unsigned)data_guest, (unsigned)row_stride,
            why != NULL ? why : "unknown", (unsigned)texture_handle);
    RET(0u);
}

// void nvnTextureReadTexels / nvnTextureReadTexelsStrided(const NVNtexture *, const NVNtextureView *,
// const NVNtextureRegion *, void *[, ptrdiff_t]): the reference copies out of the guest storage it
// swizzled into (objects.c:426 read_texels).  This port never wrote the guest block-linear storage, so
// the provable equivalent is the captured payload: a read-back of exactly the bytes a WriteTexels here
// accepted, honoured for the full level-0 region.  A texture with no valid payload is refused and
// logged rather than answering bytes this port cannot vouch for (reading the pool's guest words would
// be fabricated pixels: their block-linear layout was never built here).
HLE_FUNC("nvnTextureReadTexels", nvn_texture_read_texels) {
    uint32_t texture_guest = ARG(0), view_guest = ARG(1), region_guest = ARG(2), data_guest = ARG(3);
    uint64_t id = 0u;
    uint32_t handle = 0u, width = 0u, height = 0u, format = 0u, target = 0u;
    const uint8_t *payload = NULL;
    uint64_t bytes = 0u;
    int32_t region[6];
    const char *why;
    bool first = NVN_ONCE();

    tally(FAM_TEXTURE);
    memset(region, 0, sizeof region);
    if (!guest_u32(texture_guest, &handle)) {
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureReadTexels(%08x): the object's +0 word is not a readable guest 4-byte span\n",
                (unsigned)texture_guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnTexture *t = tex_of(handle);
        if (t != NULL && t->used && t->guest == texture_guest) {
            id = t->id;
            width = t->width;
            height = t->height;
            format = t->format;
            target = t->target;
            if (t->payload_valid) {
                payload = t->payload;
                bytes = t->payload_bytes;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (payload == NULL) {
        if (first || spend(&g_tex_write_refused, 8u))
            LOG("[nvn] nvnTextureReadTexels(%08x): no captured payload to read back (this port never wrote "
                "the guest block-linear storage); refused\n", (unsigned)texture_guest);
        RET(0u);
        return;
    }
    why = tex_view_level0_reason(view_guest, format, target);
    if (why != NULL || !guest_span(region_guest, 24u, MHGU_AOT_PERM_R) ||
        mhgu_aot_read(region_guest, 24u, region).status != MHGU_AOT_OK ||
        region[0] != 0 || region[1] != 0 || region[2] != 0 || region[5] != 1 ||
        (uint32_t)region[3] != width || (uint32_t)region[4] != height) {
        if (first || spend(&g_tex_write_refused, 8u))
            LOG("[nvn] nvnTextureReadTexels(%08x): refused (%s); only a full level-0 region is supported\n",
                (unsigned)texture_guest, why != NULL ? why : "region is not the full level 0");
        RET(0u);
        return;
    }
    if (data_guest != 0u && guest_span(data_guest, (uint32_t)bytes, MHGU_AOT_PERM_W) &&
        mhgu_aot_write(data_guest, (uint32_t)bytes, (void *)payload).status == MHGU_AOT_OK) {
        if (first)
            LOG("[nvn] nvnTextureReadTexels(%08x, data %08x): read back %llu captured bytes of texture %u "
                "(debug id %llu)\n", (unsigned)texture_guest, (unsigned)data_guest,
                (unsigned long long)bytes, (unsigned)handle, (unsigned long long)id);
    }
    RET(0u);
}

HLE_FUNC("nvnTextureReadTexelsStrided", nvn_texture_read_texels_strided) {
    uint32_t texture_guest = ARG(0), view_guest = ARG(1), region_guest = ARG(2), data_guest = ARG(3);
    uint32_t out_stride = ARG(4);
    uint64_t id = 0u;
    uint32_t handle = 0u, width = 0u, height = 0u, format = 0u, target = 0u;
    const uint8_t *payload = NULL;
    uint64_t bytes = 0u;
    uint32_t row_bytes = 0u;
    int32_t region[6];
    const char *why;
    bool first = NVN_ONCE();

    tally(FAM_TEXTURE);
    memset(region, 0, sizeof region);
    if (!guest_u32(texture_guest, &handle)) {
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureReadTexelsStrided(%08x): the object's +0 word is not a readable guest 4-byte "
                "span\n", (unsigned)texture_guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnTexture *t = tex_of(handle);
        if (t != NULL && t->used && t->guest == texture_guest) {
            id = t->id;
            width = t->width;
            height = t->height;
            format = t->format;
            target = t->target;
            row_bytes = t->payload_rowstride;
            if (t->payload_valid) {
                payload = t->payload;
                bytes = t->payload_bytes;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (payload == NULL) {
        if (first || spend(&g_tex_write_refused, 8u))
            LOG("[nvn] nvnTextureReadTexelsStrided(%08x): no captured payload to read back; refused\n",
                (unsigned)texture_guest);
        RET(0u);
        return;
    }
    why = tex_view_level0_reason(view_guest, format, target);
    if (why != NULL || !guest_span(region_guest, 24u, MHGU_AOT_PERM_R) ||
        mhgu_aot_read(region_guest, 24u, region).status != MHGU_AOT_OK ||
        region[0] != 0 || region[1] != 0 || region[2] != 0 || region[5] != 1 ||
        (uint32_t)region[3] != width || (uint32_t)region[4] != height) {
        if (first || spend(&g_tex_write_refused, 8u))
            LOG("[nvn] nvnTextureReadTexelsStrided(%08x): refused (%s); only a full level-0 region is "
                "supported\n", (unsigned)texture_guest, why != NULL ? why : "region is not the full level 0");
        RET(0u);
        return;
    }
    if (out_stride == 0u || out_stride < row_bytes) {
        if (first)
            LOG("[nvn] nvnTextureReadTexelsStrided(%08x): output stride %u is narrower than a row (%u)\n",
                (unsigned)texture_guest, (unsigned)out_stride, (unsigned)row_bytes);
        RET(0u);
        return;
    }
    {
        uint64_t dst_end = (uint64_t)data_guest + (uint64_t)out_stride * (uint64_t)height;
        if (data_guest == 0u || dst_end > MHGU_AOT_GUEST_LIMIT || dst_end > (uint64_t)UINT32_MAX + 1u) {
            RET(0u);
            return;
        }
    }
    {
        uint32_t y;
        bool all = true;
        for (y = 0u; y < height; y++) {
            uint32_t dst = data_guest + y * out_stride;
            if (mhgu_aot_write(dst, row_bytes,
                               (const void *)(payload + (size_t)(y * row_bytes))).status != MHGU_AOT_OK) {
                all = false;
                break;
            }
        }
        if (first)
            LOG("[nvn] nvnTextureReadTexelsStrided(%08x, data %08x, stride %u): read back %u rows of texture "
                "%u (debug id %llu)%s\n", (unsigned)texture_guest, (unsigned)data_guest,
                (unsigned)out_stride, (unsigned)height, (unsigned)handle, (unsigned long long)id,
                all ? "" : " (a row write failed)");
    }
    (void)bytes;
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
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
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
// Initialize) and texture views (the reference's 0x1C-byte guest struct: setmask@0, levels@4/@6 (u16 pair),
// layers@8/@10, format@12, swizzle@16..19, depth-stencil mode@20, target@24).  The reference's own answers
// are followed verbatim, including its zeros: nvnTextureGetMemoryPool answers 0 (objects.c:371) and
// GetViewOffset/GetStorageClass/GetRawStorageClass/GetSparseTileLayout/GetZCullStorageSize answer 0
// (objects.c:372-379), so those zeros are the reference's behaviour, not a stub's.
HLE_FUNC("nvnTextureGetFlags", nvn_texture_get_flags) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->flags;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

HLE_FUNC("nvnTextureGetTarget", nvn_texture_get_target) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->target;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

HLE_FUNC("nvnTextureGetWidth", nvn_texture_get_width) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->width;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

HLE_FUNC("nvnTextureGetHeight", nvn_texture_get_height) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->height;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

HLE_FUNC("nvnTextureGetDepth", nvn_texture_get_depth) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->depth;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

HLE_FUNC("nvnTextureGetLevels", nvn_texture_get_levels) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->levels;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

HLE_FUNC("nvnTextureGetFormat", nvn_texture_get_format) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->format;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

HLE_FUNC("nvnTextureGetSamples", nvn_texture_get_samples) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->samples;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

HLE_FUNC("nvnTextureGetStride", nvn_texture_get_stride) {
    uint32_t guest = ARG(0), v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->stride;
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->address;
    pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->offset;
    pthread_mutex_unlock(&g_lock);
    RET(v);
}

// uint64_t nvnTextureGetDebugID(const NVNtexture *): the record's lifetime id, as the reference answers its
// debug_id (objects.c:374).
HLE_FUNC("nvnTextureGetDebugID", nvn_texture_get_debug_id) {
    uint32_t guest = ARG(0);
    uint64_t v = 0u;
    NvnTexture *t = guest ? tex_of(LD32(guest)) : NULL;
    tally(FAM_TEXTURE);
    pthread_mutex_lock(&g_lock);
    if (t != NULL && t->used && t->guest == guest) v = t->id;
    pthread_mutex_unlock(&g_lock);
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

// SetLevels/SetLayers each OR a bit into setmask@0 and write the u16 min/max pair (objects.c:388-389).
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
    pthread_mutex_lock(&g_lock);
    if (g_next_id == UINT64_MAX) ok = false;
    for (i = 0u; ok && i < num; i++) {
        if (!guest_u32(arr + 4u * i, &tg[i]) ||
            !nvn_window_texture_locked(tg[i], &th[i], &ti[i], &tf[i], &tw[i], &thh[i], &td[i], &tl[i], &ts[i]))
            ok = false;
    }
    for (i = 0u; ok && i < NVN_MAX_WINDOWS; i++)
        if (g_windows[i].used && g_windows[i].guest == guest) ok = false;
    pthread_mutex_unlock(&g_lock);
    if (!ok) { nvn_queue_unlock_submit(); RET(0u); return; }

    w = win_new(guest);
    if (w == NULL) { nvn_queue_unlock_submit(); RET(0u); return; }

    pthread_mutex_lock(&g_lock);
    for (i = 0u; ok && i < num; i++) {
        NvnTexture *t = tex_of(th[i]);
        if (t == NULL || !t->used || t->guest != tg[i] || t->handle != th[i] || t->id != ti[i] ||
            !texture_parent_live_locked(t, NULL)) ok = false;
    }
    for (i = 0u; ok && i < NVN_MAX_WINDOWS; i++)
        if (&g_windows[i] != w && g_windows[i].used && g_windows[i].guest == guest) ok = false;
    if (!ok) {
        memset(w, 0, sizeof *w);
        pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);

    pub = nvn_window_guest_word(guest, handle);
    if (pub.status != MHGU_AOT_OK || pub.bytes_completed != 4u) {
        mhgu_aot_result clear = nvn_window_guest_word(guest, 0u);
        bool cleared = clear.status == MHGU_AOT_OK && clear.bytes_completed == 4u;

        pthread_mutex_lock(&g_lock);
        if (!w->used || w->handle != handle || w->guest != guest) {
            pthread_mutex_unlock(&g_lock);
            nvn_queue_unlock_submit();
            FATAL("nvnWindowInitialize: window record changed during publish");
            RET(0u); return;
        }
        if (cleared)
            memset(w, 0, sizeof *w);
        else
            w->pending_clear = true;
        pthread_mutex_unlock(&g_lock);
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
    bool signal = false;
    int rc = 0;

    tally(FAM_WINDOW);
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
    if (q == NULL || q->guest != queue || q->phase != NVN_QUEUE_PHASE_LIVE || !q->ngr_joined ||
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

// Reference nvnQueuePresentTexture is void: exact source RT -> exact NGR copy -> native SetFrameBuf/Wait.  Any
// unsupported/error path is a real log plus FATAL; the slot stays COPY_PENDING, never a fake FREE/RET0.
HLE_FUNC("nvnQueuePresentTexture", nvn_queue_present_texture) {
    uint32_t queue = ARG(0), window = ARG(1), index = ARG(2);
    NvnQueue *q;
    NvnWindow *w;
    NvnTexture *t;
    mhgu_nvn_scene_render_target key;
    NgrPresentInfo info;
    NgrStatus st;
    uint32_t th, cw, ch;
    bool full;
    int64_t c0, c1, c2, c3;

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
    if (q == NULL || q->guest != queue || q->phase != NVN_QUEUE_PHASE_LIVE || !q->ngr_joined ||
        w == NULL || !w->used || w->guest != window || w->pending_clear || index >= w->active ||
        index >= w->num || w->slot_state[index] != NVN_WINDOW_SLOT_ACQUIRED || w->interval != 1u) goto fail;
    cw = w->tex_width[index]; ch = w->tex_height[index];
    full = (w->crop[0] == 0 && w->crop[1] == 0 && w->crop[2] == 0 && w->crop[3] == 0);
    if (!full) {
        c0 = w->crop[0]; c1 = w->crop[1]; c2 = w->crop[2]; c3 = w->crop[3];
        full = (c0 == 0 && c1 == 0 &&
                ((c2 == (int64_t)cw && c3 == (int64_t)ch) ||
                 (c2 == (int64_t)cw - 1 && c3 == (int64_t)ch - 1)));
    }
    if (!full) goto fail;  // port policy: zero/full-source crop only; no rotation/second crop
    if (!guest_u32(w->textures[index], &th)) goto fail;
    t = tex_of(th);
    if (t == NULL || !t->used || t->guest != w->textures[index] || t->handle != w->tex_handle[index] ||
        t->id != w->tex_id[index] || !texture_parent_live_locked(t, NULL)) goto fail;
    if (t->format != w->tex_format[index] || t->width != cw || t->height != ch ||
        t->depth != w->tex_depth[index] || t->levels != w->tex_levels[index] ||
        t->samples != w->tex_samples[index]) goto fail;
    memset(&key, 0, sizeof key);
    key.index = 0u; key.guest = w->textures[index]; key.texture = t->handle;
    key.format = t->format; key.width = t->width; key.height = t->height;
    key.depth = t->depth; key.levels = t->levels; key.samples = t->samples;
    key.texture_epoch = t->id; key.resolved = 1u;
    if (t->cpu_touched) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueuePresentTexture(%08x,%08x,%u): GPU-only present subset does not synchronize CPU-touched "
            "render target (texture %u debug id %llu); no CPU readback/copy and no fake GPU upload; FATAL\n",
            (unsigned)queue, (unsigned)window, (unsigned)index, (unsigned)key.texture,
            (unsigned long long)key.texture_epoch);
        FATAL("nvnQueuePresentTexture: GPU-only present subset does not synchronize CPU-touched render target");
        return;
    }
    w->slot_state[index] = NVN_WINDOW_SLOT_COPY_PENDING;
    nvn_queue_unlock_table();
    memset(&info, 0, sizeof info);
    st = ngr_present_copy_exact(&key, &info);
    nvn_queue_lock_table();
    if (!w->used || w->handle == 0u || w->guest != window || w->pending_clear ||
        w->slot_state[index] != NVN_WINDOW_SLOT_COPY_PENDING ||
        st != NGR_OK || !info.copy_finished || !info.latched || info.copy_seq == 0u || info.display_uncertain) {
        nvn_queue_unlock_table(); nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueuePresentTexture(%08x,%08x,%u): st=%d copy=%u latched=%u seq=%llu front=%u; source "
            "slot remains COPY_PENDING\n", (unsigned)queue, (unsigned)window, (unsigned)index, (int)st,
            info.copy_finished ? 1u : 0u, info.latched ? 1u : 0u, (unsigned long long)info.copy_seq,
            info.display_front_held ? 1u : 0u);
        FATAL("nvnQueuePresentTexture: exact source copy/latch failed");
    }
    w->slot_state[index] = NVN_WINDOW_SLOT_FREE;
    w->ever_copy[index] = true;
    w->last_copy_seq[index] = info.copy_seq;
    w->last_source_write_queue[index] = info.source_writer_queue;
    w->last_source_write_seq[index] = info.source_write_seq;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueuePresentTexture(%08x,%08x,%u): exact RT copied+finished+latch, copySeq=%llu source "
        "write queue=%08x seq=%llu\n", (unsigned)queue, (unsigned)window, (unsigned)index,
        (unsigned long long)info.copy_seq, (unsigned)info.source_writer_queue,
        (unsigned long long)info.source_write_seq);
    return;

fail:
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueuePresentTexture(%08x,%08x,%u): invalid queue/window/slot/identity/crop/interval; "
        "unsupported FATAL\n", (unsigned)queue, (unsigned)window, (unsigned)index);
    FATAL("nvnQueuePresentTexture: invalid exact source present");
}

// Non-reference alias: keeping it fail-closed is safer than inventing a second source entry point.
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
    RET(0x10000u);  // the reference's required-queue-memory constant; not an NGR budget or a guest allocation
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

// NVNboolean nvnQueueInitialize(NVNqueue *, const NVNqueueBuilder *).  A successful Initialize means the NGR
// provider was actually started or borrowed and the opaque handle was written; a borrowed context is success even
// before any surface has been cleared.  If NGR started but the guest word cannot be written, the host record and
// owner count are retained in PUBLISH_PENDING (never a fake handle result) for explicit retry/Finalize cleanup.
HLE_FUNC("nvnQueueInitialize", nvn_queue_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1);
    uint32_t device_guest, flags, cmd_size, compute_size, control_size;
    uint64_t queue_mem, queue_mem_size;
    uint32_t flush_threshold, priority;
    NvnQueue *q;
    NgxConfig cfg;
    NgrStatus nst;
    NgrInfo info;
    uint64_t device_id = 0u;
    bool active, owned, builder_matches;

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
                LOG("[nvn] nvnQueueInitialize(%08x): retained unpublished queue handle %u was published; no "
                    "second NGR start was made\n", (unsigned)guest, (unsigned)handle);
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
    nvn_queue_unlock_table();

    nvn_queue_lock_table();
    active = g_ngr_queue_active;
    owned = g_ngr_queue_owned;
    nvn_queue_unlock_table();
    if (!active) {
        nvn_queue_fill_ngx_config(&cfg);
        nst = ngr_start(&cfg);
        if (nst == NGR_OK) {
            active = true;
            owned = true;
        } else if (nst == NGR_ALREADY) {
            if (!nvn_queue_ngr_ready()) {
                nvn_queue_lock_table();
                memset(q, 0, sizeof *q);
                nvn_queue_unlock_table();
                nvn_queue_unlock_submit();
                LOG("[nvn] nvnQueueInitialize(%08x): NGR reported ALREADY but no STARTED/READY snapshot; not "
                    "claiming that external owner; answering false\n", (unsigned)guest);
                RET(0u);
                return;
            }
            active = true;
            owned = false;
        } else {
            bool keep = false;

            memset(&info, 0, sizeof info);
            if (nst != NGR_BUSY) {
                if (ngr_query(&info) != NGR_OK || !info.snapshot_valid) {
                    keep = true;  // query uncertainty is never evidence that this attempt left no root
                } else {
                    bool maybe_roots = info.provider_owned_by_us || info.borrowed || info.uncertain ||
                                       info.phase == NGR_PHASE_FAILED ||
                                       info.phase == NGR_PHASE_RELEASE_PARTIAL;

                    if (maybe_roots && ngr_release() != NGR_OK) keep = true;
                }
            }
            if (keep) {
                nvn_queue_lock_table();
                q->ngr_joined = true;
                q->published = false;
                q->phase = NVN_QUEUE_PHASE_FINALIZING;
                g_queue_owners++;
                g_ngr_queue_active = true;
                if (info.provider_owned_by_us) g_ngr_queue_owned = true;
                nvn_queue_unlock_table();
                nvn_queue_unlock_submit();
                LOG("[nvn] nvnQueueInitialize(%08x): ngr_start status=%d left a retained/uncertain NGR root; "
                    "record kept unpublished FINALIZING for same-guest Finalize cleanup\n", (unsigned)guest,
                    (int)nst);
                RET(0u);
                return;
            }
            nvn_queue_lock_table();
            memset(q, 0, sizeof *q);
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueInitialize(%08x): ngr_start status=%d; no retained root, reservation cleared, "
                "answering false\n", (unsigned)guest, (int)nst);
            RET(0u);
            return;
        }
    } else if (!nvn_queue_ngr_ready()) {
        nvn_queue_lock_table();
        memset(q, 0, sizeof *q);
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueInitialize(%08x): NGR is active but not STARTED/READY; answering false\n",
            (unsigned)guest);
        RET(0u);
        return;
    }
    nvn_queue_lock_table();
    q->ngr_joined = true;
    q->phase = NVN_QUEUE_PHASE_PUBLISH_PENDING;
    g_queue_owners++;
    g_ngr_queue_active = true;
    if (owned) g_ngr_queue_owned = true;
    nvn_queue_unlock_table();

    if (!queue_publish(guest, q->handle)) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueInitialize(%08x): NGR started but guest handle write failed; retained host owner "
            "phase=%u handle=%u for explicit Finalize retry\n", (unsigned)guest,
            (unsigned)NVN_QUEUE_PHASE_PUBLISH_PENDING, (unsigned)q->handle);
        RET(0u);
        return;
    }
    nvn_queue_lock_table();
    q->phase = NVN_QUEUE_PHASE_LIVE;
    q->published = true;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueueInitialize(%08x): queue %u (debug id %llu) live; device=%08x flags=%#x cmd=%u "
        "compute=%u control=%u mem=%08x size=%u flush=%u priority=%u; no Draw/Present claimed\n",
        (unsigned)guest, (unsigned)q->handle, (unsigned long long)q->id, (unsigned)device_guest, (unsigned)flags,
        (unsigned)cmd_size, (unsigned)compute_size, (unsigned)control_size, (unsigned)queue_mem,
        (unsigned)queue_mem_size, (unsigned)flush_threshold, (unsigned)priority);
    RET(1u);
}

// void nvnQueueSubmitCommands(NVNqueue *, int, const NVNcommandHandle *): the whole 32-bit count and the whole
// 8-byte handle array are validated before the decoder runs.  A zero count is a genuine no-op; malformed input
// does no native work.  decode success is not GPU completion: only NGR_OK plus an exact query match records a
// completed sequence for this queue.
HLE_FUNC("nvnQueueSubmitCommands", nvn_queue_submit_commands) {
    uint32_t guest = ARG(0), handles_guest = ARG(2);
    int32_t count = (int32_t)ARG(1);
    NvnQueue *q;
    uint64_t seq = 0u, bytes;
    uint32_t action_count = 0u;
    mhgu_nvn_scene_status sst;
    NgrStatus nst;
    NgrInfo info;

    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueSubmitCommands(%08x): no readable queue object; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueSubmitCommands: invalid queue object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(guest));
    if (q == NULL || q->guest != guest || q->phase != NVN_QUEUE_PHASE_LIVE || !q->ngr_joined) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): no live NGR-backed queue; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueSubmitCommands: queue is not live\n");
    }
    q->submit_count++;
    nvn_queue_unlock_table();

    if (count < 0) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): negative count %d; no decoder or native work; FATAL\n",
            (unsigned)guest, (int)count);
        FATAL("nvnQueueSubmitCommands: negative command count\n");
    }
    if (count == 0) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): zero commands, no new sequence or completion\n",
            (unsigned)guest);
        RET(0u);
        return;
    }
    bytes = (uint64_t)(uint32_t)count * 8u;
    if (handles_guest == 0u || bytes > (uint64_t)MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES ||
        !guest_span(handles_guest, (uint32_t)bytes, MHGU_AOT_PERM_R)) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): count %d and handle array %08x/%llu are not a readable full "
            "submission; no native work; FATAL\n", (unsigned)guest, (int)count, (unsigned)handles_guest,
            (unsigned long long)bytes);
        FATAL("nvnQueueSubmitCommands: malformed handle array\n");
    }
    sst = mhgu_nvn_scene_decode_submission(guest, (uint32_t)count, handles_guest, &seq);
    if (sst != MHGU_NVN_SCENE_OK || seq == 0u) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): decode status=%d seq=%llu; no NGR submit; FATAL\n",
            (unsigned)guest, (int)sst, (unsigned long long)seq);
        FATAL("nvnQueueSubmitCommands: decode failed\n");
    }
    sst = mhgu_nvn_scene_read_submission_action_count(seq, &action_count);
    if (sst != MHGU_NVN_SCENE_OK) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): decoded seq=%llu action-count read status=%d; FATAL\n",
            (unsigned)guest, (unsigned long long)seq, (int)sst);
        FATAL("nvnQueueSubmitCommands: decoded action count unreadable\n");
    }
    if (action_count == 0u) {
        nvn_queue_lock_table();
        q->have_submission = true;
        q->last_submit_empty = true;
        q->last_submit_ok = false;
        q->last_submitted_seq = seq;
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): decoded seq=%llu has no actions; no GPU work or completion\n",
            (unsigned)guest, (unsigned long long)seq);
        RET(0u);
        return;
    }
    nst = ngr_submit(guest, seq);
    if (nst != NGR_OK) {
        memset(&info, 0, sizeof info);
        (void)ngr_query(&info);
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): NGR seq=%llu status=%d step=%d raw=0x%x; refusing to return "
            "a fake completion; FATAL\n", (unsigned)guest, (unsigned long long)seq, (int)nst,
            (int)info.last_step, (unsigned)info.last_raw);
        FATAL("nvnQueueSubmitCommands: NGR rejected the submission\n");
    }
    memset(&info, 0, sizeof info);
    if (ngr_query(&info) != NGR_OK || !info.snapshot_valid || !info.completed ||
        info.last_completed_seq != seq || info.last_completed_queue != guest) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueSubmitCommands(%08x): NGR seq=%llu returned OK but query did not prove this queue's "
            "completion (snapshot=%u completed=%u seq=%llu queue=%08x); FATAL\n", (unsigned)guest,
            (unsigned long long)seq, info.snapshot_valid ? 1u : 0u, info.completed ? 1u : 0u,
            (unsigned long long)info.last_completed_seq, (unsigned)info.last_completed_queue);
        FATAL("nvnQueueSubmitCommands: NGR completion evidence mismatch\n");
    }
    nvn_queue_lock_table();
    q->have_submission = true;
    q->last_submit_empty = false;
    q->last_submit_ok = true;
    q->completed_valid = true;
    q->last_submitted_seq = seq;
    q->completed_seq = seq;
    q->completed_count++;
    q->last_ngr_status = (uint32_t)info.last_status;
    q->last_ngr_step = (uint32_t)info.last_step;
    q->last_ngr_raw = info.last_raw;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueueSubmitCommands(%08x): seq=%llu real NGR packet finished; queue completion recorded\n",
        (unsigned)guest, (unsigned long long)seq);
    RET(0u);
}

// void nvnQueueFinalize(NVNqueue *): submitMutex pins the record against Submit; g_lock is only held for table
// lookups/updates, never across ngr_query/ngr_release.  A non-last owner only retires its own record; the last
// owner consumes NGR only after a real successful release.  Failures retain the host record, the guest handle and
// the owner count for a later explicit Finalize; a guest +0 clear failure keeps RELEASED_PENDING_CLEAR and never
// consumes the native owner twice.
HLE_FUNC("nvnQueueFinalize", nvn_queue_finalize) {
    uint32_t guest = ARG(0), handle = 0u, qhandle;
    uint64_t qid;
    NvnQueue *q;
    bool joined, last;
    NgrInfo pre;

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
        // awaiting guest+0 clear.  A LIVE/published FINALIZING record must be named by its current handle.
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
                "record retained, native owner not consumed again\n", (unsigned)guest, (unsigned)qhandle,
                (unsigned long long)qid);
        }
        RET(0u);
        return;
    }
    if (q->phase == NVN_QUEUE_PHASE_RESERVED) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinalize(%08x): queue %u is still RESERVED; no native root or handle to release\n",
            (unsigned)guest, (unsigned)qhandle);
        RET(0u);
        return;
    }
    if (!guest_span(guest, 4u, MHGU_AOT_PERM_W)) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinalize(%08x): guest +0 is not writable; retaining queue %u and native owner\n",
            (unsigned)guest, (unsigned)qhandle);
        RET(0u);
        return;
    }
    joined = q->ngr_joined;
    last = joined && (g_queue_owners == 1u);
    if (last) {
        q->phase = NVN_QUEUE_PHASE_FINALIZING;
        nvn_queue_unlock_table();
        memset(&pre, 0, sizeof pre);
        if (ngr_query(&pre) != NGR_OK || !pre.snapshot_valid || pre.busy_op != NGR_BUSY_NONE) {
            nvn_queue_lock_table();
            q->phase = NVN_QUEUE_PHASE_FINALIZING;
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueFinalize(%08x): NGR query is busy/not a stable snapshot; queue %u retained for "
                "later retry\n", (unsigned)guest, (unsigned)qhandle);
            RET(0u);
            return;
        }
        if (ngr_release() != NGR_OK) {
            nvn_queue_lock_table();
            q->phase = NVN_QUEUE_PHASE_FINALIZING;
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueFinalize(%08x): NGR release failed; queue %u, guest handle and owner count "
                "retained for later explicit Finalize\n", (unsigned)guest, (unsigned)qhandle);
            RET(0u);
            return;
        }
        nvn_queue_lock_table();
        q->ngr_joined = false;
        if (g_queue_owners > 0u) g_queue_owners--;
        g_ngr_queue_active = (g_queue_owners != 0u);
        g_ngr_queue_owned = false;
        q->phase = NVN_QUEUE_PHASE_RELEASED_PENDING_CLEAR;
        nvn_queue_unlock_table();
    } else {
        nvn_queue_lock_table();
        if (joined) {
            q->ngr_joined = false;
            if (g_queue_owners > 0u) g_queue_owners--;
        }
        if (g_queue_owners == 0u) {
            g_ngr_queue_active = false;
            g_ngr_queue_owned = false;
        }
        q->phase = NVN_QUEUE_PHASE_RELEASED_PENDING_CLEAR;
        nvn_queue_unlock_table();
    }
    if (!queue_publish(guest, 0u)) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinalize(%08x): queue %u guest +0 clear failed; record retained in "
            "RELEASED_PENDING_CLEAR and native owner not consumed again\n", (unsigned)guest,
            (unsigned)qhandle);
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

// void nvnQueueFlush(NVNqueue *): Submit is synchronous under g_queue_submit_mutex, so Flush only waits for a
// real in-flight operation and never creates a fence, event or completion of its own.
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
    if (q == NULL || q->guest != guest || q->phase != NVN_QUEUE_PHASE_LIVE || !q->ngr_joined) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFlush(%08x): no live queue; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueFlush: queue is not live\n");
    }
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueueFlush(%08x): all submissions are synchronous; no pending native work\n",
        (unsigned)guest);
    RET(0u);
}

// void nvnQueueFinish(NVNqueue *): only the per-queue immutable completion evidence is consulted.  A later queue's
// NGR latest sequence cannot deny an earlier queue's completed work.  No new sequence, fence or event is made.
HLE_FUNC("nvnQueueFinish", nvn_queue_finish) {
    uint32_t guest = ARG(0);
    NvnQueue *q;
    bool have, ok, empty, completed;
    uint64_t seq;

    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueFinish(%08x): no readable queue object; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueFinish: invalid queue object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(guest));
    if (q == NULL || q->guest != guest || q->phase != NVN_QUEUE_PHASE_LIVE || !q->ngr_joined) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinish(%08x): no live queue; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueFinish: queue is not live\n");
    }
    have = q->have_submission;
    ok = q->last_submit_ok;
    empty = q->last_submit_empty;
    completed = q->completed_valid;
    seq = q->completed_seq;
    nvn_queue_unlock_table();
    if (have && !empty && (!ok || !completed)) {
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFinish(%08x): submission has no proved NGR completion; FATAL\n",
            (unsigned)guest);
        FATAL("nvnQueueFinish: no proved NGR completion\n");
    }
    nvn_queue_unlock_submit();
    if (have && !empty)
        LOG("[nvn] nvnQueueFinish(%08x): seq=%llu was already finished synchronously; no new Finish fabricated\n",
            (unsigned)guest, (unsigned long long)seq);
    else
        LOG("[nvn] nvnQueueFinish(%08x): no GPU work to finish; no fence/event fabricated\n",
            (unsigned)guest);
    RET(0u);
}

// NVNerror nvnQueueGetError(NVNqueue *): only a valid queue with no submission, a decoded empty submission, or a
// proved completed submission may return the baseline 0 (NONE).  No NVNerror enum or output struct has an
// independent source in this tree, so a failed/pending/uncertain state is FATAL rather than a fabricated value.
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
    bool normal;

    if (guest == 0u || !guest_span(guest, 4u, MHGU_AOT_PERM_R)) {
        LOG("[nvn] nvnQueueGetError(%08x): no readable queue object; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueGetError: invalid queue object\n");
    }
    nvn_queue_lock_submit();
    nvn_queue_lock_table();
    q = queue_of(LD32(guest));
    if (q == NULL || q->guest != guest || q->phase != NVN_QUEUE_PHASE_LIVE || !q->ngr_joined) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueGetError(%08x): no live queue; FATAL\n", (unsigned)guest);
        FATAL("nvnQueueGetError: queue is not live\n");
    }
    normal = !q->have_submission || q->last_submit_empty ||
             (q->last_submit_ok && q->completed_valid);
    if (!normal) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueGetError(%08x): pending/failed/uncertain state has no source-backed NVNerror; FATAL\n",
            (unsigned)guest);
        FATAL("nvnQueueGetError: refusing a fabricated NVNerror\n");
    }
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    RET(0u);
}

// nvnQueueFenceSync(queue, sync, condition, flags): all four arguments are 32-bit in the source ABI.  This port
// accepts only the raw condition=0/flags=0 pair; the tree has no condition/flags enum or CPU-cache semantics, so
// any other value is a concrete FATAL rather than a silent cache-flush claim.  A sync is signalled only after the
// queue's immutable completion proof is checked and the native event flag Set really returns 0.
HLE_FUNC("nvnQueueFenceSync", nvn_queue_fence_sync) {
    uint32_t qguest = ARG(0), sguest = ARG(1), condition = ARG(2), flags = ARG(3);
    uint32_t source = NVN_SYNC_SRC_NONE, revision, shandle;
    uint32_t proof_qhandle = 0u, proof_qguest = 0u;
    uint64_t proof_qid = 0u, proof_seq = 0u;
    NvnQueue *q;
    NvnSync *s;
    SceUID uid = 0;
    int rc;

    tally(FAM_SYNC);
    if (condition != 0u || flags != 0u) {
        LOG("[nvn] nvnQueueFenceSync(queue=%08x, sync=%08x, condition=%u, flags=%u): only condition 0/flags 0 "
            "is source-backed in this port; unsupported FATAL\n", (unsigned)qguest, (unsigned)sguest,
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
    if (q == NULL || q->guest != qguest || q->phase != NVN_QUEUE_PHASE_LIVE || !q->ngr_joined ||
        s == NULL || s->guest != sguest || s->phase != NVN_SYNC_PHASE_LIVE || !s->published ||
        !s->event_owned || s->event_busy || s->pins == UINT32_MAX) {
        nvn_queue_unlock_table();
        nvn_queue_unlock_submit();
        LOG("[nvn] nvnQueueFenceSync(%08x, %08x): queue/sync is not live, owned or free of a native event "
            "operation; unsupported FATAL\n", (unsigned)qguest, (unsigned)sguest);
        FATAL("nvnQueueFenceSync: queue/sync not signalable\n");
    }
    if (q->have_submission && !q->last_submit_empty) {
        if (!q->last_submit_ok || !q->completed_valid || q->completed_seq == 0u ||
            q->completed_seq != q->last_submitted_seq) {
            nvn_queue_unlock_table();
            nvn_queue_unlock_submit();
            LOG("[nvn] nvnQueueFenceSync(%08x): last nonempty submit has no proved completion (ok=%u valid=%u "
                "seq=%llu submitted=%llu); refusing signal\n", (unsigned)qguest,
                q->last_submit_ok ? 1u : 0u, q->completed_valid ? 1u : 0u,
                (unsigned long long)q->completed_seq, (unsigned long long)q->last_submitted_seq);
            FATAL("nvnQueueFenceSync: no proved queue completion\n");
        }
        source = NVN_SYNC_SRC_QUEUE_GPU;
        proof_seq = q->completed_seq;
    } else {
        source = NVN_SYNC_SRC_QUEUE_IDLE;
        proof_seq = 0u;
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
    s->source_kind = source;
    s->proof_queue_handle = proof_qhandle;
    s->proof_queue_guest = proof_qguest;
    s->proof_queue_id = proof_qid;
    s->proof_seq = proof_seq;
    s->signal_revision = revision;
    s->event_busy = false;
    s->pins--;
    nvn_queue_unlock_table();
    nvn_queue_unlock_submit();
    LOG("[nvn] nvnQueueFenceSync(%08x, %08x): source=%u queue=%u/%08x id=%llu seq=%llu revision=%u real "
        "event flag set\n", (unsigned)qguest, (unsigned)sguest, (unsigned)source, (unsigned)proof_qhandle,
        (unsigned)proof_qguest, (unsigned long long)proof_qid, (unsigned long long)proof_seq, (unsigned)revision);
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
    if (q == NULL || q->guest != qguest || q->phase != NVN_QUEUE_PHASE_LIVE || !q->ngr_joined ||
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

    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 0; i < NVN_MAX_SYNCS; i++)
        if (g_syncs[i].used && g_syncs[i].guest == guest) {
            pthread_mutex_unlock(&g_lock);
            return NULL;
        }
    for (uint32_t i = 0; i < NVN_MAX_SYNCS; i++)
        if (!g_syncs[i].used) { r = &g_syncs[i]; break; }
    if (r == NULL) {
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    if (g_sync_generation == 0u || g_sync_generation > NVN_SYNC_GENERATION_MASK) {
        pthread_mutex_unlock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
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

// NVNsyncWaitResult nvnSyncWait(NVNsync *, uint64_t): timeout is the AAPCS even/odd r2:r3 pair.  The only
// source-backed result is 0 = ALREADY_SIGNALED (reference objects.c:131-133); this port returns it only after a
// live proof is revalidated and the real native event flag bit polls set.  Any unsignalled/unknown-source case,
// including timeout 0/nonzero/max, remains a concrete FATAL rather than an invented TIMEOUT_EXPIRED/FAILED enum
// or an infinite CPU wait.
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

// ---- command buffer and draw capture --------------------------------------------------------------------
// The reference (references/MHGURecomp/runtime/nvn/cmdbuf.c) writes an 80-byte CmdRec header followed by the
// call's copied arguments into the memory the game loaned the command buffer.  This port does the same through
// the memory bridge; the guest's command memory really holds the stream, and EndRecording returns its first
// record address.  No GPU consumer is connected in this build: the native decode_submission reader is the only
// production reader, and it publishes transport metadata, not a GPU submission or present.  The old 64-slot
// draw ring is diagnostic only.
static NvnCmdBuf *cmd_live_locked(uint32_t handle, uint32_t guest) {
    NvnCmdBuf *cb = cmd_of(handle);
    if (cb == NULL || !cb->used || cb->guest != guest || cb->finalize_pending) return NULL;
    return cb;
}

static bool cmd_write_zero(uint32_t at, uint32_t bytes) {
    uint8_t zero[64];
    memset(zero, 0, sizeof zero);
    while (bytes != 0u) {
        uint32_t n = bytes > (uint32_t)sizeof zero ? (uint32_t)sizeof zero : bytes;
        if (mhgu_aot_write(at, n, zero).status != MHGU_AOT_OK) return false;
        at += n;
        bytes -= n;
    }
    return true;
}

// Copy through the bridge in bounded pieces: neither side is a host pointer, and the caller validated both spans.
static bool cmd_copy_guest(uint32_t dst, uint32_t src, uint32_t bytes) {
    uint8_t tmp[64];
    while (bytes != 0u) {
        uint32_t n = bytes > (uint32_t)sizeof tmp ? (uint32_t)sizeof tmp : bytes;
        if (mhgu_aot_read(src, n, tmp).status != MHGU_AOT_OK) return false;
        if (mhgu_aot_write(dst, n, tmp).status != MHGU_AOT_OK) return false;
        dst += n;
        src += n;
        bytes -= n;
    }
    return true;
}

// Emit one record at the current chunk tail.  The caller holds g_lock and checked that the 8-aligned span fits.
// Padding is explicitly zeroed, so no old guest byte is published as record data; `extra` is a host snapshot
// already read from the guest, `extra_guest` the alternative guest source pointer.
static bool cmd_emit_locked(NvnCmdBuf *cb, uint32_t op, const uint64_t x[7], const float f[4],
                            const void *extra, uint32_t extra_len, uint32_t extra_guest, uint32_t size) {
    NvnCmdRec rec;
    uint32_t at, pad;
    uint64_t at64;

    if (cb == NULL || !cb->used || cb->finalize_pending || cb->recording_failed) return false;
    if (size < NVN_CMD_HEADER || (size & 7u) != 0u || extra_len > size - NVN_CMD_HEADER) return false;
    at64 = cb->mem + cb->mem_used;
    if (at64 < cb->mem || at64 > (uint64_t)UINT32_MAX || size > UINT32_MAX) return false;
    if (cb->mem_size < (uint64_t)size || cb->mem_used > cb->mem_size - (uint64_t)size) return false;
    at = (uint32_t)at64;
    if (!guest_span(at, size, MHGU_AOT_PERM_W)) return false;
    if (extra_len != 0u) {
        if (extra != NULL) {
            if (mhgu_aot_write(at + NVN_CMD_HEADER, extra_len, extra).status != MHGU_AOT_OK) return false;
        } else {
            if (extra_guest == 0u || !guest_span(extra_guest, extra_len, MHGU_AOT_PERM_R)) return false;
            if (!cmd_copy_guest(at + NVN_CMD_HEADER, extra_guest, extra_len)) return false;
        }
    }
    pad = size - NVN_CMD_HEADER - extra_len;
    if (pad != 0u && !cmd_write_zero(at + NVN_CMD_HEADER + extra_len, pad)) return false;
    memset(&rec, 0, sizeof rec);
    rec.op = op;
    rec.size = size;
    if (x != NULL) memcpy(rec.x, x, sizeof rec.x);
    if (f != NULL) memcpy(rec.f, f, sizeof rec.f);
    if (mhgu_aot_write(at, NVN_CMD_HEADER, &rec).status != MHGU_AOT_OK) return false;
    cb->mem_used += size;
    return true;
}

// Port of cmdbuf.c's rec()/record_copy(): at most two callbacks, each outside g_lock with the original
// (cmd, OUT_OF_COMMAND_MEMORY, size + JUMP_RESERVE, data) arguments and a full Cpu save/restore.  A callback that
// does not make room fails the recording; it is never retried without bound.  The host cb is pinned across the
// callback so Finalize cannot clear or reuse it; the last unpin completes a pending finalize.
static bool cmd_record(Cpu *c, uint32_t cb_guest, uint32_t cb_handle, uint32_t op, const uint64_t x[7],
                       const float f[4], const void *extra, uint32_t extra_len, uint32_t extra_guest) {
    uint32_t size, tries = 0u;

    if (extra_len > UINT32_MAX - NVN_CMD_HEADER) return false;
    size = (NVN_CMD_HEADER + extra_len + 7u) & ~7u;
    if (size > UINT32_MAX - NVN_CMD_JUMP_RESERVE) return false;
    for (;;) {
        NvnCmdBuf *cb;
        uint32_t callback, callback_data, min_size;
        bool ok;

        pthread_mutex_lock(&g_lock);
        cb = cmd_live_locked(cb_handle, cb_guest);
        if (cb == NULL || cb->recording_failed) {
            if (cb != NULL) cb->recording_failed = true;
            pthread_mutex_unlock(&g_lock);
            return false;
        }
        if (cb->mem != 0u && cb->mem_size >= (uint64_t)size + NVN_CMD_JUMP_RESERVE &&
            cb->mem_used <= cb->mem_size - (uint64_t)size - NVN_CMD_JUMP_RESERVE) {
            ok = cmd_emit_locked(cb, op, x, f, extra, extra_len, extra_guest, size);
            if (!ok) cb->recording_failed = true;
            pthread_mutex_unlock(&g_lock);
            return ok;
        }
        if (cb->callback == 0u || tries >= 2u) {
            cb->recording_failed = true;
            pthread_mutex_unlock(&g_lock);
            return false;
        }
        cb->pins++;
        callback = cb->callback;
        callback_data = cb->callback_data;
        min_size = size + NVN_CMD_JUMP_RESERVE;
        pthread_mutex_unlock(&g_lock);
        {
            Cpu saved = *c;
            c->r[0] = cb_guest;
            c->r[1] = 0u;  // NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY
            c->r[2] = min_size;
            c->r[3] = callback_data;
            guest_call(c, callback);
            *c = saved;  // the callback's result never replaces the original call's return
        }
        pthread_mutex_lock(&g_lock);
        cb = cmd_of(cb_handle);
        if (cb == NULL || !cb->used || cb->guest != cb_guest) {
            pthread_mutex_unlock(&g_lock);
            return false;
        }
        if (cb->pins != 0u) {
            cb->pins--;
            if (cb->pins == 0u && cb->finalize_pending) {
                memset(cb, 0, sizeof *cb);
                pthread_mutex_unlock(&g_lock);
                return false;
            }
        }
        if (cb->recording_failed) {
            pthread_mutex_unlock(&g_lock);
            return false;
        }
        pthread_mutex_unlock(&g_lock);
        tries++;
    }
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

// Record a copied source state object into the actual CmdRec extra.  The guest bytes were already read in full;
// a bad source never reaches this helper and therefore never appends a partial record.
static bool cmd_record_state_bytes(Cpu *c, uint32_t guest, uint32_t op, const void *bytes, uint32_t len) {
    uint32_t handle = 0u;
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};
    if (!guest_u32(guest, &handle)) {
        cmd_mark_failed_guest(guest);
        return false;
    }
    if (!cmd_record(c, guest, handle, op, x, NULL, bytes, len, 0u)) {
        cmd_mark_failed_guest(guest);
        return false;
    }
    return true;
}

HLE_FUNC("nvnCommandBufferBindBlendState", nvn_command_buffer_bind_blend_state) {
    uint32_t guest = ARG(0), src = ARG(1);
    uint8_t b[8];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, 8u) || b[0] >= 8u) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    (void)cmd_record_state_bytes(c, guest, CMD_BIND_BLEND, b, 8u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferBindChannelMaskState", nvn_command_buffer_bind_channel_mask_state) {
    uint32_t guest = ARG(0), src = ARG(1);
    uint8_t b[4];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, 4u)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    (void)cmd_record_state_bytes(c, guest, CMD_BIND_CHANNEL_MASK, b, 4u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferBindColorState", nvn_command_buffer_bind_color_state) {
    uint32_t guest = ARG(0), src = ARG(1);
    uint8_t b[4];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, 4u)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    (void)cmd_record_state_bytes(c, guest, CMD_BIND_COLOR, b, 4u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferBindDepthStencilState", nvn_command_buffer_bind_depth_stencil_state) {
    uint32_t guest = ARG(0), src = ARG(1);
    uint8_t b[8];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, 8u)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    (void)cmd_record_state_bytes(c, guest, CMD_BIND_DEPTH_STENCIL, b, 8u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferBindMultisampleState", nvn_command_buffer_bind_multisample_state) {
    uint32_t guest = ARG(0), src = ARG(1);
    uint8_t b[24];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, 24u)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    (void)cmd_record_state_bytes(c, guest, CMD_BIND_MULTISAMPLE, b, 24u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferBindPolygonState", nvn_command_buffer_bind_polygon_state) {
    uint32_t guest = ARG(0), src = ARG(1);
    uint8_t b[4];
    tally(FAM_CMDBUF);
    if (!source_state_read(src, b, 4u)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    (void)cmd_record_state_bytes(c, guest, CMD_BIND_POLYGON, b, 4u);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetDepthRange", nvn_command_buffer_set_depth_range) {
    uint32_t guest = ARG(0), handle = 0u;
    float dr[2];
    uint64_t x[7] = {0u, 1u, 0u, 0u, 0u, 0u, 0u};
    tally(FAM_CMDBUF);
    dr[0] = ARGF(0);
    dr[1] = ARGF(1);
    if (!guest_u32(guest, &handle)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (!cmd_record(c, guest, handle, CMD_SET_DEPTH_RANGES, x, NULL, dr, 8u, 0u))
        cmd_mark_failed_guest(guest);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetDepthRanges", nvn_command_buffer_set_depth_ranges) {
    uint32_t guest = ARG(0), ranges = ARG(3), handle = 0u;
    int32_t first = (int32_t)ARG(1), count = (int32_t)ARG(2);
    float dr[16][2];
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};
    tally(FAM_CMDBUF);
    if (count == 0) {
        RET(0u);  // source no-op
        return;
    }
    if (first < 0 || count < 0 || count > 16 || (uint32_t)first + (uint32_t)count > 16u ||
        ranges == 0u || !guest_span(ranges, (uint32_t)count * 8u, MHGU_AOT_PERM_R) ||
        mhgu_aot_read(ranges, (uint32_t)count * 8u, dr).status != MHGU_AOT_OK) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    x[0] = (uint32_t)first;
    x[1] = (uint32_t)count;
    if (!guest_u32(guest, &handle)) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (!cmd_record(c, guest, handle, CMD_SET_DEPTH_RANGES, x, NULL, dr, (uint32_t)count * 8u, 0u))
        cmd_mark_failed_guest(guest);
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
        LOG("[nvn] nvnCommandBufferInitialize(%08x): command buffer %u (debug id %llu); commands are recorded "
            "as guest CmdRec bytes\n", (unsigned)guest, (unsigned)cb->handle, (unsigned long long)cb->id);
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
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
    if (guest_span(guest, 4u, MHGU_AOT_PERM_W)) ST32(guest, 0u);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferFinalize(%08x): host command-buffer record %s; guest command bytes are not "
            "cleared and no handle token is invalidated\n", (unsigned)guest,
            released ? "released" : (pending ? "pinned; finalize deferred to the callback unpin" : "absent"));
    RET(0u);
}

// void nvnCommandBufferAddCommandMemory(NVNcommandBuffer *, const NVNmemoryPool *, ptrdiff_t, size_t): records
// where the game's command memory is.  Its address is the pool's storage plus the offset, the same rule the
// reference uses, so a later reader of this record sees the same address the reference would have written into.
HLE_FUNC("nvnCommandBufferAddCommandMemory", nvn_command_buffer_add_command_memory) {
    uint32_t guest = ARG(0), pool = ARG(1), offset = ARG(2), size = ARG(3), cmd_handle = 0u;
    int32_t soffset = (int32_t)offset;
    uint32_t new_mem = 0u, pool_handle = 0u;
    bool ok = false, pool_read = false, jumped = false;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle) || size == 0u) {
        cmd_mark_failed_guest(guest);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x, pool %08x, offset %d, size %u): no readable "
                "command buffer or zero size; recording failed\n", (unsigned)guest, (unsigned)pool, (int)soffset,
                (unsigned)size);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        NvnPool *p;
        uint64_t mem = 0u;
        pool_read = pool != 0u && guest_u32(pool, &pool_handle);
        p = pool_read ? pool_of(pool_handle) : NULL;
        if (p != NULL && (!p->used || p->guest != pool)) p = NULL;
        if (cb == NULL) {
            pthread_mutex_unlock(&g_lock);
            if (spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x): no live command buffer handle; recording "
                    "failed\n", (unsigned)guest);
            RET(0u);
            return;
        }
        if (p != NULL && p->used && soffset >= 0 && p->storage != 0u && p->storage <= UINT32_MAX) {
            uint64_t off = (uint64_t)(uint32_t)soffset;
            if (off <= p->size && (uint64_t)size <= p->size - off && off <= UINT32_MAX &&
                p->storage + off <= UINT32_MAX &&
                (uint64_t)size <= MHGU_AOT_GUEST_LIMIT - p->storage - off) {
                mem = p->storage + off;
                ok = guest_span((uint32_t)mem, size, MHGU_AOT_PERM_W);
            }
        }
        if (!ok) {
            cb->recording_failed = true;
            pthread_mutex_unlock(&g_lock);
            if (spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x, pool %08x, offset %d, size %u): the pool "
                    "storage/offset/size is not a writable bounded guest span; recording failed\n",
                    (unsigned)guest, (unsigned)pool, (int)soffset, (unsigned)size);
            RET(0u);
            return;
        }
        if (cb->recording && cb->mem != 0u) {
            uint64_t jump[7] = {mem, 0u, 0u, 0u, 0u, 0u, 0u};
            if (!cmd_emit_locked(cb, CMD_JUMP, jump, NULL, NULL, 0u, 0u, NVN_CMD_HEADER)) {
                cb->recording_failed = true;
                pthread_mutex_unlock(&g_lock);
                if (spend(&g_bad_handle, 8u))
                    LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x): the old chunk tail cannot hold a real "
                        "CMD_JUMP; recording failed\n", (unsigned)guest);
                RET(0u);
                return;
            }
            jumped = true;
        }
        cb->mem = mem;
        cb->mem_size = size;
        cb->mem_used = 0u;
        new_mem = (uint32_t)mem;
    }
    pthread_mutex_unlock(&g_lock);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x, pool %08x, offset %u, size %u) -> command memory at "
            "%08x; %s and old handles stay valid\n", (unsigned)guest, (unsigned)pool, (unsigned)offset,
            (unsigned)size, (unsigned)new_mem,
            jumped ? "the old chunk tail got a real CMD_JUMP" : "no active recording; no JUMP was written");
    RET(0u);
}

// void nvnCommandBufferAddControlMemory(NVNcommandBuffer *, void *, size_t): recorded only (the reference ignores
// it as well: its control memory is the game's, and it encodes nothing into it).
HLE_FUNC("nvnCommandBufferAddControlMemory", nvn_command_buffer_add_control_memory) {
    uint32_t guest = ARG(0), memory = ARG(1), size = ARG(2), cmd_handle = 0u;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferAddControlMemory(%08x): no readable command buffer\n", (unsigned)guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *live = cmd_live_locked(cmd_handle, guest);
        if (live != NULL) {
            live->ctrl_mem = memory;
            live->ctrl_mem_size = size;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferAddControlMemory(%08x, %08x, %u): recorded; this build writes no control "
            "stream\n", (unsigned)guest, (unsigned)memory, (unsigned)size);
    RET(0u);
}

// void nvnCommandBufferSetMemoryCallback(NVNcommandBuffer *, NVNcommandBufferMemoryCallback): the reference
// calls it from rec() when the current chunk cannot hold the next record.  This port does the same, outside
// g_lock and with a full Cpu save/restore; the callback can re-enter AddCommandMemory for the same command buffer.
HLE_FUNC("nvnCommandBufferSetMemoryCallback", nvn_command_buffer_set_memory_callback) {
    uint32_t guest = ARG(0), callback = ARG(1), cmd_handle = 0u;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetMemoryCallback(%08x): no readable command buffer\n", (unsigned)guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) cb->callback = callback;
    }
    pthread_mutex_unlock(&g_lock);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetMemoryCallback(%08x, %08x): stored; called outside g_lock with full Cpu "
            "save/restore when a record does not fit\n", (unsigned)guest, (unsigned)callback);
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
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL) cb->callback_data = data;
    }
    pthread_mutex_unlock(&g_lock);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetMemoryCallbackData(%08x, %08x): stored as the callback's fourth argument\n",
            (unsigned)guest, (unsigned)data);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferBeginRecording", nvn_command_buffer_begin_recording) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBeginRecording(%08x): no readable command buffer\n", (unsigned)guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb == NULL || cb->recording) {
            if (cb != NULL) cb->recording_failed = true;
            pthread_mutex_unlock(&g_lock);
            if (spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferBeginRecording(%08x): nested/duplicate Begin; recording failed\n",
                    (unsigned)guest);
            RET(0u);
            return;
        }
        cb->recording = true;
        cb->recording_failed = false;
        cb->start = 0u;
    }
    pthread_mutex_unlock(&g_lock);
    if (!cmd_record(c, guest, cmd_handle, CMD_BARRIER, x, NULL, NULL, 0u, 0u)) {
        cmd_mark_failed_guest(guest);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBeginRecording(%08x): cannot reserve the first CmdRec; recording failed\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL && !cb->recording_failed && cb->mem_used >= NVN_CMD_HEADER)
            cb->start = cb->mem + cb->mem_used - NVN_CMD_HEADER;
        else if (cb != NULL)
            cb->recording_failed = true;
    }
    pthread_mutex_unlock(&g_lock);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBeginRecording(%08x): appended CMD_BARRIER at the used tail; bindings are "
            "kept across recordings\n", (unsigned)guest);
    RET(0u);
}

// NVNcommandHandle nvnCommandBufferEndRecording(NVNcommandBuffer *): the reference appends CMD_END and returns
// the guest address of the first record.  On any failure this returns 0 instead of a valid-looking half list.
HLE_FUNC("nvnCommandBufferEndRecording", nvn_command_buffer_end_recording) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u}, start = 0u;
    bool ok = false;

    tally(FAM_CMDBUF);
    if (!guest_u32(guest, &cmd_handle)) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferEndRecording(%08x): no readable command buffer; answering 0\n",
                (unsigned)guest);
        RET64(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb == NULL || !cb->recording) {
            if (cb != NULL) cb->recording_failed = true;
            pthread_mutex_unlock(&g_lock);
            RET64(0u);
            return;
        }
        if (cb->recording_failed) {
            cb->recording = false;
            pthread_mutex_unlock(&g_lock);
            RET64(0u);
            return;
        }
        start = cb->start;
    }
    pthread_mutex_unlock(&g_lock);
    if (!cmd_record(c, guest, cmd_handle, CMD_END, x, NULL, NULL, 0u, 0u)) {
        cmd_mark_failed_guest(guest);
        pthread_mutex_lock(&g_lock);
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) cb->recording = false;
        }
        pthread_mutex_unlock(&g_lock);
        RET64(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
        if (cb != NULL && cb->recording && !cb->recording_failed && cb->start == start && start != 0u)
            ok = true;
        if (cb != NULL) cb->recording = false;
    }
    pthread_mutex_unlock(&g_lock);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferEndRecording(%08x): command handle %s%08x; %s\n", (unsigned)guest,
            ok ? "" : "0 (recording failed); would have been ", ok ? (unsigned)(uint32_t)start : 0u,
            ok ? "real CMD_END in guest memory" : "no valid half list is published");
    RET64(ok ? start : 0u);
}

HLE_FUNC("nvnCommandBufferGetCommandMemorySize", nvn_command_buffer_get_command_memory_size) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        pthread_mutex_lock(&g_lock);
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = (uint32_t)cb->mem_size;
        }
        pthread_mutex_unlock(&g_lock);
    }
    RET(out);
}

HLE_FUNC("nvnCommandBufferGetCommandMemoryUsed", nvn_command_buffer_get_command_memory_used) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        pthread_mutex_lock(&g_lock);
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = (uint32_t)cb->mem_used;
        }
        pthread_mutex_unlock(&g_lock);
    }
    RET(out);
}

HLE_FUNC("nvnCommandBufferGetCommandMemoryFree", nvn_command_buffer_get_command_memory_free) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        pthread_mutex_lock(&g_lock);
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL && cb->mem_size > cb->mem_used + NVN_CMD_JUMP_RESERVE)
                out = (uint32_t)(cb->mem_size - cb->mem_used - NVN_CMD_JUMP_RESERVE);
        }
        pthread_mutex_unlock(&g_lock);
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
        pthread_mutex_lock(&g_lock);
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = cb->recording ? 1u : 0u;
        }
        pthread_mutex_unlock(&g_lock);
    }
    RET(out);
}
HLE_FUNC("nvnCommandBufferGetMemoryCallback", nvn_command_buffer_get_memory_callback) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        pthread_mutex_lock(&g_lock);
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = cb->callback;
        }
        pthread_mutex_unlock(&g_lock);
    }
    RET(out);
}
HLE_FUNC("nvnCommandBufferGetMemoryCallbackData", nvn_command_buffer_get_memory_callback_data) {
    uint32_t guest = ARG(0), cmd_handle = 0u, out = 0u;
    tally(FAM_CMDBUF);
    if (guest_u32(guest, &cmd_handle)) {
        pthread_mutex_lock(&g_lock);
        {
            NvnCmdBuf *cb = cmd_live_locked(cmd_handle, guest);
            if (cb != NULL) out = cb->callback_data;
        }
        pthread_mutex_unlock(&g_lock);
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

// void nvnCommandBufferClearColor(NVNcommandBuffer *, int, const float *, int): the reference records
// CMD_CLEAR_COLOR (cmdbuf.c:264..267) with x[0]=index, x[1]=the colour array's guest address (identity only),
// x[2]=mask, x[5]=mode (0 float, 1 int, 2 uint), plus the 16 colour bytes copied verbatim into extra.  The four
// words are read once here, at record time, and never re-read at submit; every bit is preserved (no CPU
// float/int conversion).  A NULL array keeps the reference's zeroed extra; an unreadable non-NULL array fails
// the recording instead of inventing a colour.
static void nvn_command_buffer_clear_color_common(Cpu *c, uint32_t guest, uint32_t index_raw,
                                                  uint32_t color, uint32_t mask, uint32_t mode,
                                                  bool read_color) {
    int32_t index = (int32_t)index_raw;
    uint32_t bits[4] = {0u, 0u, 0u, 0u};
    uint32_t cmd_handle = 0u;
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};

    if (index < 0 || index >= (int32_t)NVN_RT_COLORS) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE() || spend(&g_bad_handle, 8u))
            LOG("[nvn] clear colour index %d is outside 0..%u; recording failed\n", (int)index,
                (unsigned)(NVN_RT_COLORS - 1u));
        return;
    }
    if (read_color && color != 0u &&
        (!guest_span(color, 16u, MHGU_AOT_PERM_R) || mhgu_aot_read(color, 16u, bits).status != MHGU_AOT_OK)) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE() || spend(&g_bad_handle, 8u))
            LOG("[nvn] clear colour array %08x is not a readable 16-byte guest span; recording failed\n",
                (unsigned)color);
        return;
    }
    x[0] = (uint32_t)index;
    x[1] = color;
    x[2] = mask;
    x[5] = mode;
    if (guest_u32(guest, &cmd_handle))
        (void)cmd_record(c, guest, cmd_handle, CMD_CLEAR_COLOR, x, NULL, bits, 16u, 0u);
    else
        cmd_mark_failed_guest(guest);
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

// void nvnCommandBufferDiscardColor(NVNcommandBuffer *, int): the reference records a colour clear to zero
// with mask 0xF and float mode (cmdbuf.c, DiscardColor).  It is the same CMD_CLEAR_COLOR, not a Draw.
HLE_FUNC("nvnCommandBufferDiscardColor", nvn_command_buffer_discard_color) {
    tally(FAM_CMDBUF);
    nvn_command_buffer_clear_color_common(c, ARG(0), ARG(1), 0u, 0xFu, 0u, false);
    RET(0u);
}

// void nvnCommandBufferClearDepthStencil(NVNcommandBuffer *, float, int, int, int): signature "ifiii"
// (cmdbuf.c:267), so the depth float is in s0 and r1/r2/r3 carry depthMask/stencil/stencilMask.  The record
// keeps the source's words: f[0] is the raw depth float and x[0..2] are the three masks; no ARG4 is read.
HLE_FUNC("nvnCommandBufferClearDepthStencil", nvn_command_buffer_clear_depth_stencil) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    uint32_t depth_mask = ARG(1), stencil = ARG(2), mask = ARG(3);
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};
    float f[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    tally(FAM_CMDBUF);
    f[0] = ARGF(0);
    x[0] = depth_mask;
    x[1] = stencil;
    x[2] = mask;
    if (guest_u32(guest, &cmd_handle))
        (void)cmd_record(c, guest, cmd_handle, CMD_CLEAR_DEPTH_STENCIL, x, f, NULL, 0u, 0u);
    else
        cmd_mark_failed_guest(guest);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetViewport", nvn_command_buffer_set_viewport) {
    uint32_t guest = ARG(0);
    int32_t h = (int32_t)STK(0);  // 5th arg is stack word 0 under AAPCS; read before any callback
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetViewport(%08x): no live command buffer handle there; nothing recorded\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    cb->viewport[0] = (int32_t)ARG(1);
    cb->viewport[1] = (int32_t)ARG(2);
    cb->viewport[2] = (int32_t)ARG(3);
    cb->viewport[3] = h;
    cb->viewport_set = true;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetViewport(%08x, %d, %d, %d, %d)\n", (unsigned)guest, cb->viewport[0],
            cb->viewport[1], cb->viewport[2], cb->viewport[3]);
    {
        uint32_t cmd_handle = 0u;
        uint64_t x[7] = {0u, 1u, 0u, 0u, 0u, 0u, 0u};
        float v[4] = {(float)(int32_t)ARG(1), (float)(int32_t)ARG(2), (float)(int32_t)ARG(3),
                      (float)h};
        if (guest_u32(guest, &cmd_handle))
            (void)cmd_record(c, guest, cmd_handle, CMD_SET_VIEWPORTS, x, NULL, v, 16u, 0u);
        else
            cmd_mark_failed_guest(guest);
    }
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetScissor", nvn_command_buffer_set_scissor) {
    uint32_t guest = ARG(0);
    int32_t h = (int32_t)STK(0);  // 5th arg is stack word 0 under AAPCS; read before any callback
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetScissor(%08x): no live command buffer handle there; nothing recorded\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    cb->scissor[0] = (int32_t)ARG(1);
    cb->scissor[1] = (int32_t)ARG(2);
    cb->scissor[2] = (int32_t)ARG(3);
    cb->scissor[3] = h;
    cb->scissor_set = true;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetScissor(%08x, %d, %d, %d, %d)\n", (unsigned)guest, cb->scissor[0],
            cb->scissor[1], cb->scissor[2], cb->scissor[3]);
    {
        uint32_t cmd_handle = 0u;
        uint64_t x[7] = {0u, 1u, 0u, 0u, 0u, 0u, 0u};
        int32_t v[4] = {(int32_t)ARG(1), (int32_t)ARG(2), (int32_t)ARG(3), h};
        if (guest_u32(guest, &cmd_handle))
            (void)cmd_record(c, guest, cmd_handle, CMD_SET_SCISSORS, x, NULL, v, 16u, 0u);
        else
            cmd_mark_failed_guest(guest);
    }
    RET(0u);
}

// void nvnCommandBufferBindVertexBuffer(NVNcommandBuffer *, int, NVNbufferAddress, size_t): the reference
// signature is "iili", so r0 is the command buffer, r1 the index, the 64-bit address is the even/odd pair
// r2:r3, and size_t (32-bit in the guest ABI) is stack word 0 only.  The address and size are stored complete;
// a zero address keeps the raw size and is marked unresolved, leaving every other stream untouched.
HLE_FUNC("nvnCommandBufferBindVertexBuffer", nvn_command_buffer_bind_vertex_buffer) {
    uint32_t guest = ARG(0), index = ARG(1), cmd_handle = 0u, resolved;
    uint64_t address = ARG64(2);
    uint64_t size = (uint64_t)STK(0);
    bool cmd_read, live = false, first_call = NVN_ONCE();

    tally(FAM_CMDBUF);
    if (index >= NVN_MAX_VSTREAMS) {
        cmd_mark_failed_guest(guest);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffer: stream %u is past NVN's %u-stream bound; recording "
                "failed\n", (unsigned)index, (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    resolved = vertex_span_resolved(address, size) ? 1u : 0u;
    cmd_read = guest_u32(guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffer(%08x): the command buffer changed/finalized; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindVertexBuffer(%08x, stream %u, address %016llx, size %llu, resolved "
            "%u)\n", (unsigned)guest, (unsigned)index, (unsigned long long)address,
            (unsigned long long)size, (unsigned)resolved);
    {
        uint64_t x[7] = {index, 1u, 0u, 0u, 0u, 0u, 0u};
        uint64_t range[2] = {address, size};
        x[2] = size;
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_VERTEX_BUFFERS, x, NULL, range, 16u, 0u);
    }
    RET(0u);
}

// void nvnCommandBufferBindVertexBuffers(NVNcommandBuffer *, int, int, const NVNbufferRange *): NVNbufferRange is
// {u64 address, u64 size}, 16 bytes per stream.  The whole guest array is copied into one bounded local array
// before the lock; a short/unreadable array or an out-of-range first/count rejects the whole call and changes no
// slot.  A successful call commits exactly [first, first+count) under one lock, with each full address and size.
HLE_FUNC("nvnCommandBufferBindVertexBuffers", nvn_command_buffer_bind_vertex_buffers) {
    uint32_t guest = ARG(0), ranges = ARG(3), cmd_handle = 0u, bytes = 0u, high_water = 0u;
    int32_t first_index = (int32_t)ARG(1), count = (int32_t)ARG(2);
    mhgu_nvn_scene_vertex_buffer local[NVN_MAX_VSTREAMS];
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
                "in 0..%u; recording failed\n", (unsigned)guest, (int)first_index, (int)count,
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
                    "%u-byte range array is not readable through the bridge; recording failed\n", (unsigned)guest,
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
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffers(%08x): the command buffer changed/finalized; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindVertexBuffers(%08x, first %d, count %d, ranges %08x): committed %d "
            "stream range(s) with full address/size; high-water mark %u\n", (unsigned)guest, (int)first_index,
            (int)count, (unsigned)ranges, (int)count, (unsigned)high_water);
    {
        uint64_t x[7] = {(uint32_t)first_index, (uint32_t)count, ranges, 0u, 0u, 0u, 0u};
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_VERTEX_BUFFERS, x, NULL, raw_ranges, bytes, 0u);
    }
    RET(0u);
}

// void nvnCommandBufferBindVertexAttribFormat(NVNcommandBuffer *, int, const NVNvertexAttribFormat *): NOT in the
// reference, and no NVNvertexAttribFormat layout is available.  Recording a count without its 4-byte words would
// pair a new count with old state, so this non-authoritative entry point changes nothing rather than guessing.
// The title's real path is nvnCommandBufferBindVertexAttribState below.
HLE_FUNC("nvnCommandBufferBindVertexAttribFormat", nvn_command_buffer_bind_vertex_attrib_format) {
    uint32_t guest = ARG(0), count = ARG(1), state = ARG(2);

    tally(FAM_CMDBUF);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindVertexAttribFormat(%08x, %u attribute(s), %08x): layout unavailable; "
            "recording failed rather than pairing a count with unknown state\n", (unsigned)guest, (unsigned)count,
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
            LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x, count %d): count must be 0..%u; recording "
                "failed\n", (unsigned)guest, (int)count, (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    if (count != 0 &&
        (state == 0u || !guest_span(state, (uint32_t)count * 4u, MHGU_AOT_PERM_R) ||
         mhgu_aot_read(state, (uint32_t)count * 4u, raw).status != MHGU_AOT_OK)) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x, count %d, state %08x): the whole %u-byte "
                "state array is not readable through the bridge; recording failed\n", (unsigned)guest,
                (int)count, (unsigned)state, (unsigned)((uint32_t)count * 4u));
        RET(0u);
        return;
    }
    cmd_read = guest_u32(guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            for (uint32_t i = 0; i < (uint32_t)count; i++) cb->attrib_state[i] = raw[i];
            for (uint32_t i = (uint32_t)count; i < NVN_MAX_VSTREAMS; i++) cb->attrib_state[i] = 0u;
            cb->attribs = (uint32_t)count;
            live = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x): the command buffer changed/finalized; "
                "nothing recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x, count %d, state %08x): committed raw packed "
            "word(s); slots >= count cleared\n", (unsigned)guest, (int)count, (unsigned)state);
    {
        uint64_t x[7] = {(uint32_t)count, state, 0u, 0u, 0u, 0u, 0u};
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_VERTEX_ATTRIB, x, NULL, raw, (uint32_t)count * 4u, 0u);
    }
    RET(0u);
}

// void nvnCommandBufferBindVertexStreamState(NVNcommandBuffer *, int, const NVNvertexStreamState *): the
// reference copies count * 8 bytes, {stride u32, divisor u32}.  The same whole-array, one-lock commit rule as
// the attribute bind applies; count 0 clears the active count and all 16 raw stream slots.
HLE_FUNC("nvnCommandBufferBindVertexStreamState", nvn_command_buffer_bind_vertex_stream_state) {
    uint32_t guest = ARG(0), state = ARG(2), cmd_handle = 0u;
    int32_t count = (int32_t)ARG(1);
    mhgu_nvn_scene_vertex_stream raw[NVN_MAX_VSTREAMS];
    bool cmd_read, live = false, first_call = NVN_ONCE();

    memset(raw, 0, sizeof raw);
    tally(FAM_CMDBUF);
    if (count < 0 || count > (int32_t)NVN_MAX_VSTREAMS) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexStreamState(%08x, count %d): count must be 0..%u; recording "
                "failed\n", (unsigned)guest, (int)count, (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    if (count != 0 &&
        (state == 0u || !guest_span(state, (uint32_t)count * 8u, MHGU_AOT_PERM_R) ||
         mhgu_aot_read(state, (uint32_t)count * 8u, raw).status != MHGU_AOT_OK)) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexStreamState(%08x, count %d, state %08x): the whole %u-byte "
                "stream array is not readable through the bridge; recording failed\n", (unsigned)guest,
                (int)count, (unsigned)state, (unsigned)((uint32_t)count * 8u));
        RET(0u);
        return;
    }
    cmd_read = guest_u32(guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexStreamState(%08x): the command buffer changed/finalized; "
                "nothing recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindVertexStreamState(%08x, count %d, state %08x): committed raw "
            "stride/divisor word(s); slots >= count cleared\n", (unsigned)guest, (int)count, (unsigned)state);
    {
        uint64_t x[7] = {(uint32_t)count, state, 0u, 0u, 0u, 0u, 0u};
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_VERTEX_STREAM, x, NULL, raw, (uint32_t)count * 8u, 0u);
    }
    RET(0u);
}

// void nvnCommandBufferBindElementBuffer(NVNcommandBuffer *, NVNbufferAddress): not in the reference, which passes
// the index buffer per draw (DrawElements' fifth argument).  It is one 64-bit address in the even/odd pair r2:r3
// after the command-buffer pointer (r1 padding).  The full value is recorded but has no consumer in this build;
// the old 7u32 draw summary still gets its low word, and a non-zero high word is marked unresolved rather than
// truncated.  It is never substituted for a missing DrawElements index argument.
HLE_FUNC("nvnCommandBufferBindElementBuffer", nvn_command_buffer_bind_element_buffer) {
    uint32_t guest = ARG(0), cmd_handle = 0u;
    uint64_t address = ARG64(2);
    uint32_t resolved = vertex_span_resolved(address, 1u) ? 1u : 0u;
    bool cmd_read, live = false, first_call = NVN_ONCE();

    tally(FAM_CMDBUF);
    cmd_read = guest_u32(guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            cb->ib_addr = gpu_addr(address, "nvnCommandBufferBindElementBuffer");
            cb->ib_addr64 = address;
            cb->ib_resolved = resolved;
            live = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindElementBuffer(%08x): the command buffer changed/finalized; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call)
        LOG("[nvn] nvnCommandBufferBindElementBuffer(%08x, address %016llx, summary %08x, resolved %u): "
            "not in the reference; recording failed\n", (unsigned)guest, (unsigned long long)address,
            (unsigned)(uint32_t)address, (unsigned)resolved);
    cmd_mark_failed_guest(guest);
    RET(0u);
}

// void nvnCommandBufferBindProgram(NVNcommandBuffer *, NVNshaderStageBits, NVNprogram *): the program pointer is
// the third argument.  The reference overwrites its x[0] with a host NvnProgram*; this port records the guest
// program identity in x[0], the stage mask in x[1], and the opaque host handle+id in x[2]/x[3].  No host pointer
// enters guest memory.  No source_epoch is recorded: the decoder must snapshot the source content current when
// the draw executes, while handle+id rejects a reinitialized lifetime.
HLE_FUNC("nvnCommandBufferBindProgram", nvn_command_buffer_bind_program) {
    uint32_t guest = ARG(0), stage_mask = ARG(1), program = ARG(2);
    uint32_t cmd_handle = 0u, program_handle = 0u;
    uint64_t program_id = 0u;
    NvnCmdBuf *cb = NULL;
    bool valid = (stage_mask & ~((1u << NVN_PROG_STAGES) - 1u)) == 0u;

    tally(FAM_CMDBUF);
    if (valid && program != 0u && !guest_u32(program, &program_handle)) valid = false;
    pthread_mutex_lock(&g_lock);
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
    pthread_mutex_unlock(&g_lock);
    if (!valid) {
        cmd_mark_failed_guest(guest);
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindProgram(%08x, mask %#x, program %08x): invalid mask or no live "
                "program/cmdbuf; recording poisoned\n", (unsigned)guest, (unsigned)stage_mask, (unsigned)program);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindProgram(%08x, stage mask %#x, program %08x): recorded guest identity, "
            "handle %u, id %llu; not compiled\n", (unsigned)guest, (unsigned)stage_mask, (unsigned)program,
            (unsigned)program_handle, (unsigned long long)program_id);
    {
        uint64_t x[7] = {program, stage_mask, program_handle, program_id, 0u, 0u, 0u};
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_PROGRAM, x, NULL, NULL, 0u, 0u);
    }
    RET(0u);
}

// void nvnCommandBufferBindUniformBuffer(NVNcommandBuffer *, int stage, int index, NVNbufferAddress,
// size_t): the reference signature is "iiili" (cmdbuf.c:132).  r0/r1/r2 carry cmd/stage/index; the 64-bit
// address forces the next even register pair, so r3 is the padding word and the address is stack words 0:1;
// the 32-bit size is stack word 2 (nvn_args.c).  The record keeps the source shape: x[0]=stage, x[1]=index,
// x[2]=count 1, and a 16-byte {u64 address, u64 size} in extra.  The address is stored complete and no range
// byte is read while recording; the Draw decoder copies exactly the bytes it consumes.
HLE_FUNC("nvnCommandBufferBindUniformBuffer", nvn_command_buffer_bind_uniform_buffer) {
    uint32_t guest = ARG(0), stage = ARG(1);
    int32_t index = (int32_t)ARG(2);
    uint64_t address = ((uint64_t)STK(1) << 32) | STK(0);
    uint64_t size = (uint64_t)STK(2);
    uint32_t cmd_handle = 0u;
    uint64_t range[2];
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};

    tally(FAM_CMDBUF);
    if (stage >= NVN_UBO_STAGES || index < 0 || index >= (int32_t)NVN_UBO_SLOTS) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE() || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindUniformBuffer(%08x, stage %u, index %d): stage must be 0..%u and "
                "index 0..%u; recording failed\n", (unsigned)guest, (unsigned)stage, (int)index,
                (unsigned)(NVN_UBO_STAGES - 1u), (unsigned)(NVN_UBO_SLOTS - 1u));
        RET(0u);
        return;
    }
    range[0] = address;
    range[1] = size;
    x[0] = stage;
    x[1] = (uint32_t)index;
    x[2] = 1u;
    if (guest_u32(guest, &cmd_handle))
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_UNIFORM_BUFFERS, x, NULL, range, 16u, 0u);
    else
        cmd_mark_failed_guest(guest);
    RET(0u);
}

// void nvnCommandBufferBindUniformBuffers(NVNcommandBuffer *, int stage, int first, int count,
// const NVNbufferRange *ranges): all five arguments are 32-bit (cmdbuf.c:131), so the range-array pointer is
// stack word 0.  Each NVNbufferRange is exactly {u64 address, u64 size}; the whole count*16-byte array is read
// into a bounded local before the record is reserved.  A bad stage/count or short array rejects the whole call;
// no slot is half-updated and no address is truncated.
HLE_FUNC("nvnCommandBufferBindUniformBuffers", nvn_command_buffer_bind_uniform_buffers) {
    uint32_t guest = ARG(0), stage = ARG(1);
    int32_t first = (int32_t)ARG(2), count = (int32_t)ARG(3);
    uint32_t ranges = STK(0), cmd_handle = 0u, bytes = 0u;
    uint64_t raw[2u * NVN_UBO_SLOTS];
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};

    memset(raw, 0, sizeof raw);
    tally(FAM_CMDBUF);
    if (stage >= NVN_UBO_STAGES || first < 0 || count < 0 ||
        (uint64_t)(uint32_t)first + (uint64_t)(uint32_t)count > (uint64_t)NVN_UBO_SLOTS) {
        cmd_mark_failed_guest(guest);
        if (NVN_ONCE() || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindUniformBuffers(%08x, stage %u, first %d, count %d): stage must be "
                "0..%u and [first, first+count) must lie in 0..%u; recording failed\n", (unsigned)guest,
                (unsigned)stage, (int)first, (int)count, (unsigned)(NVN_UBO_STAGES - 1u),
                (unsigned)NVN_UBO_SLOTS);
        RET(0u);
        return;
    }
    if (count != 0) {
        bytes = (uint32_t)count * 16u;
        if (ranges == 0u || !guest_span(ranges, bytes, MHGU_AOT_PERM_R) ||
            mhgu_aot_read(ranges, bytes, raw).status != MHGU_AOT_OK) {
            cmd_mark_failed_guest(guest);
            if (NVN_ONCE() || spend(&g_bad_handle, 8u))
                LOG("[nvn] nvnCommandBufferBindUniformBuffers(%08x, stage %u, first %d, count %d, ranges "
                    "%08x): the whole %u-byte range array is not readable; recording failed\n", (unsigned)guest,
                    (unsigned)stage, (int)first, (int)count, (unsigned)ranges, (unsigned)bytes);
            RET(0u);
            return;
        }
    }
    x[0] = stage;
    x[1] = (uint32_t)first;
    x[2] = (uint32_t)count;
    x[3] = ranges;
    if (guest_u32(guest, &cmd_handle))
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_UNIFORM_BUFFERS, x, NULL, raw, bytes, 0u);
    else
        cmd_mark_failed_guest(guest);
    RET(0u);
}

// void nvnCommandBufferSetTexturePool(NVNcommandBuffer *, const NVNtexturePool *): only the guest object's
// opaque handle at +0 is read.  A dead/unknown pool handle is still stored as the opaque state, but every one of
// the 192 bindings' resolved fields is cleared (the opaque handles stay); BindTexture will never fall back to an
// older texture or data address.
HLE_FUNC("nvnCommandBufferSetTexturePool", nvn_command_buffer_set_texture_pool) {
    uint32_t guest = ARG(0), pool_guest = ARG(1), pool_handle = 0u, cmd_handle = 0u;
    NvnCmdBuf *cb;
    bool cmd_read;
    bool readable = pool_guest == 0u || guest_u32(pool_guest, &pool_handle);
    uint32_t stored_pool = (pool_guest != 0u && readable) ? pool_handle : 0u;
    uint32_t stored_guest = (pool_guest != 0u && readable) ? pool_guest : 0u;
    uint64_t pool_id = 0u;
    bool live = false;
    bool first = NVN_ONCE();

    tally(FAM_CMDBUF);
    cmd_read = guest_u32(guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
    cb = cmd_read ? cmd_of(cmd_handle) : NULL;
    if (cb != NULL && cb->used && cb->guest == guest) {
        NvnTexPool *tp = stored_pool ? texpool_of(stored_pool) : NULL;
        cb->texture_pool = stored_pool;
        cb->texture_pool_guest = stored_guest;
        cb->texture_pool_id =
            (tp != NULL && stored_guest != 0u && tp->guest == stored_guest) ? tp->id : 0u;
        pool_id = cb->texture_pool_id;
        cmdbuf_clear_texture_resolution_locked(cb);
        live = true;
    }
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetTexturePool(%08x): the command buffer changed/finalized; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first)
        LOG("[nvn] nvnCommandBufferSetTexturePool(%08x, %08x): opaque texture-pool handle %08x (%s), guest "
            "identity %08x, lifetime id %llu; all 192 binding resolutions cleared (opaque handles kept)\n",
            (unsigned)guest, (unsigned)pool_guest, (unsigned)stored_pool,
            readable ? "read from the object's +0 word" : "object word unreadable", (unsigned)stored_guest,
            (unsigned long long)pool_id);
    {
        uint64_t x[7] = {pool_guest, 0u, 0u, 0u, 0u, 0u, 0u};
        if (readable)
            (void)cmd_record(c, guest, cmd_handle, CMD_SET_TEXTURE_POOL, x, NULL, NULL, 0u, 0u);
        else
            cmd_mark_failed_guest(guest);
    }
    RET(0u);
}

// void nvnCommandBufferSetSamplerPool(NVNcommandBuffer *, const NVNsamplerPool *): record the guest identity,
// opaque handle, lifetime id and pool generation at call time.  No host pointer enters the CmdRec and no entry
// revision is frozen here: submit execution resolves the live pool and the latest registration.  A reinit or
// finalize changes generation, so that later decode fails instead of replaying a stale pool.
HLE_FUNC("nvnCommandBufferSetSamplerPool", nvn_command_buffer_set_sampler_pool) {
    uint32_t guest = ARG(0), pool_guest = ARG(1), pool_handle = 0u, cmd_handle = 0u;
    uint64_t pool_id = 0u, generation = 0u;
    bool readable = pool_guest == 0u || guest_u32(pool_guest, &pool_handle);
    uint32_t stored_pool = (pool_guest != 0u && readable) ? pool_handle : 0u;
    uint32_t stored_guest = (pool_guest != 0u && readable) ? pool_guest : 0u;
    bool cmd_read, live = false;
    tally(FAM_CMDBUF);
    cmd_read = guest_u32(guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            NvnSamplerPool *sp = stored_pool ? samplerpool_of(stored_pool) : NULL;
            if (sp != NULL && sp->used && sp->guest == stored_guest) {
                pool_id = sp->id;
                generation = sp->generation;
            }
            live = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        RET(0u);
        return;
    }
    if (pool_guest != 0u && !readable) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    {
        uint64_t x[7] = {stored_guest, stored_pool, pool_id, generation, 0u, 0u, 0u};
        (void)cmd_record(c, guest, cmd_handle, CMD_SET_SAMPLER_POOL, x, NULL, NULL, 0u, 0u);
    }
    RET(0u);
}

// void nvnCommandBufferSetRenderTargets(NVNcommandBuffer *, int n, const NVNtexture *const *colors,
// const NVNtextureView *const *views, const NVNtexture *depth, const NVNtextureView *depthView): all six
// arguments are 32-bit, so depth is stack word 0 and depthView stack word 1 (cmdbuf.c:175).  This port supports
// the view-NULL subset only: views may be NULL or hold zero in every entry, and depthView must be 0.  A
// non-NULL view is refused at record time because the reference copies a host NvnTextureView object, whose
// layout must not be read from an unknown guest object and must not be replayed as if it were applied.
// colors/depth are guest texture identities stored as 32-bit integers with zero reserved words; no host pointer
// or UID enters guest memory.  Each texture's own +0 opaque word is resolved at decode time.
HLE_FUNC("nvnCommandBufferSetRenderTargets", nvn_command_buffer_set_render_targets) {
    uint32_t guest = ARG(0), colors = ARG(2), views = ARG(3);
    uint32_t depth = STK(0), depth_view = STK(1);
    int32_t n = (int32_t)ARG(1);
    uint32_t raw_colors[NVN_RT_COLORS], raw_views[NVN_RT_COLORS];
    uint32_t cmd_handle = 0u, i;
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};
    NvnRtRec rt;

    memset(&rt, 0, sizeof rt);
    memset(raw_colors, 0, sizeof raw_colors);
    memset(raw_views, 0, sizeof raw_views);
    tally(FAM_CMDBUF);
    if (n < 0 || n > (int32_t)NVN_RT_COLORS) goto refuse;
    if (n != 0) {
        uint32_t bytes = (uint32_t)n * 4u;
        if (colors != 0u) {
            if (!guest_span(colors, bytes, MHGU_AOT_PERM_R) ||
                mhgu_aot_read(colors, bytes, raw_colors).status != MHGU_AOT_OK)
                goto refuse;
        }
        if (views != 0u) {
            if (!guest_span(views, bytes, MHGU_AOT_PERM_R) ||
                mhgu_aot_read(views, bytes, raw_views).status != MHGU_AOT_OK)
                goto refuse;
            for (i = 0u; i < (uint32_t)n; i++)
                if (raw_views[i] != 0u) goto refuse;
        }
    }
    if (depth_view != 0u) goto refuse;
    rt.magic = NVN_RT_REC_MAGIC;
    rt.n = (uint32_t)n;
    for (i = 0u; i < (uint32_t)n; i++) rt.color[i] = raw_colors[i];
    rt.depth = depth;
    x[0] = (uint32_t)n;
    if (!guest_u32(guest, &cmd_handle)) goto refuse;
    (void)cmd_record(c, guest, cmd_handle, CMD_SET_RENDER_TARGETS, x, NULL, &rt, (uint32_t)sizeof rt, 0u);
    RET(0u);
    return;
refuse:
    cmd_mark_failed_guest(guest);
    if (NVN_ONCE() || spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnCommandBufferSetRenderTargets(%08x, n %d, colors %08x, views %08x, depth %08x, "
            "depthView %08x): n must be 0..%u, a non-NULL view/depthView is unsupported, and every read array "
            "must be complete; recording failed\n", (unsigned)guest, (int)n, (unsigned)colors, (unsigned)views,
            (unsigned)depth, (unsigned)depth_view, (unsigned)NVN_RT_COLORS);
    RET(0u);
}

// void nvnCommandBufferBindTexture(NVNcommandBuffer *, NVNshaderStage, int, NVNtextureHandle): one 64-bit
// handle after three packed arguments, so it is the first stacked argument.  It goes through the same per-slot
// helper and the same 6x32 bounds as BindTextures; an invalid stage/index is refused without touching slot 0 or
// any other slot.  The handle is never a GPU address, and a missing/expired object clears only this slot's
// resolved fields (the opaque handle stays); nothing falls back to the previous texture.
HLE_FUNC("nvnCommandBufferBindTexture", nvn_command_buffer_bind_texture) {
    uint32_t guest = ARG(0), stage = ARG(1), index_raw = ARG(2), cmd_handle = 0u;
    uint64_t handle = ((uint64_t)STK(1) << 32) | STK(0);
    int32_t index = (int32_t)index_raw;
    uint32_t live_tex = 0u, live_guest = 0u, live_view = 0u, live_id = 0u;
    uint64_t live_va = 0u;
    bool resolved = false, view_unapplied = false, live = false, cmd_read;
    bool first = NVN_ONCE();

    tally(FAM_CMDBUF);
    if (stage >= NVN_TEX_STAGES || index < 0 || index >= (int32_t)NVN_TEX_SLOTS) {
        cmd_mark_failed_guest(guest);
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTexture(%08x, stage %u, index %d, handle %016llx): stage must be "
                "0..%u and index 0..%u; recording failed\n", (unsigned)guest, (unsigned)stage, (int)index,
                (unsigned long long)handle, (unsigned)(NVN_TEX_STAGES - 1u), (unsigned)(NVN_TEX_SLOTS - 1u));
        RET(0u);
        return;
    }
    cmd_read = guest_u32(guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            NvnTextureBinding *b = &cb->bindings[stage][(uint32_t)index];
            b->handle = handle;
            cmdbuf_resolve_binding_locked(cb, b);
            live_tex = b->texture_tex;
            live_guest = b->texture_guest;
            live_id = b->texture_live_id;
            live_view = b->view_guest;
            live_va = b->texture_va;
            resolved = b->resolved;
            view_unapplied = b->view_unapplied;
            live = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTexture(%08x): the command buffer changed/finalized; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first) {
        if (resolved)
            LOG("[nvn] nvnCommandBufferBindTexture(%08x, stage %u, index %u, handle %016llx): opaque handle; "
                "pool id %u -> live texture %u guest %08x, dataVA %016llx, view %08x (%s); host identity only "
                "(no sampler/view applied)\n", (unsigned)guest, (unsigned)stage, (unsigned)index,
                (unsigned long long)handle, (unsigned)live_id, (unsigned)live_tex, (unsigned)live_guest,
                (unsigned long long)live_va, (unsigned)live_view,
                view_unapplied ? "recorded/unapplied" : "none");
        else
            LOG("[nvn] nvnCommandBufferBindTexture(%08x, stage %u, index %u, handle %016llx): opaque handle; "
                "zero or no live registration/texture/parent; this slot's resolved fields cleared, VA 0\n",
                (unsigned)guest, (unsigned)stage, (unsigned)index, (unsigned long long)handle);
    }
    {
        uint64_t x[7] = {stage, (uint32_t)index, 1u, 0u, 0u, 0u, 0u};
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_TEXTURES, x, NULL, &handle, 8u, 0u);
    }
    RET(0u);
}

// void nvnCommandBufferBindTextures(NVNcommandBuffer *, NVNshaderStage, int, int, const NVNtextureHandle *):
// the reference's five arguments (exec.c:695 tex[6][32], cmdbuf.c:146 record_copy(CMD_BIND_TEXTURES, 4,
// A(3) * 8)), with r0..r3 carrying cb/stage/first/count and the handles pointer as the first stacked argument
// (nvn_args.c:25..27 keeps four register arguments).  stage is the 6x32 array's first index, NOT a mask.  Every
// count*8 handle byte is read through the bridge into one bounded local array before g_lock; a failed read
// changes nothing.  A successful call commits exactly [first, first+count) under one lock, and handle 0 unbinds
// only its own slot.
HLE_FUNC("nvnCommandBufferBindTextures", nvn_command_buffer_bind_textures) {
    uint32_t guest = ARG(0), stage = ARG(1), first_raw = ARG(2), count_raw = ARG(3);
    int32_t first_index = (int32_t)first_raw, count = (int32_t)count_raw;
    uint32_t cmd_handle = 0u, handles_guest = 0u, bound = 0u;
    uint64_t handles[NVN_TEX_SLOTS] = {0u};
    bool cmd_read, live = false;
    bool first_call = NVN_ONCE();

    tally(FAM_CMDBUF);
    if (stage >= NVN_TEX_STAGES || first_index < 0 || count < 0 ||
        (uint64_t)(uint32_t)first_index + (uint64_t)(uint32_t)count > (uint64_t)NVN_TEX_SLOTS) {
        cmd_mark_failed_guest(guest);
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTextures(%08x, stage %u, first %d, count %d): stage must be 0..%u "
                "and [first, first+count) must lie in 0..%u; recording failed\n", (unsigned)guest,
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
                    "whole %u-byte handle array is not readable through the bridge; no slot changed\n",
                    (unsigned)guest, (unsigned)stage, (int)first_index, (int)count, (unsigned)handles_guest,
                    (unsigned)((uint32_t)count * 8u));
            RET(0u);
            return;
        }
    }
    cmd_read = guest_u32(guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        if (cb != NULL && cb->used && cb->guest == guest) {
            for (uint32_t i = 0; i < (uint32_t)count; i++) {
                NvnTextureBinding *b = &cb->bindings[stage][(uint32_t)first_index + i];
                b->handle = handles[i];
                cmdbuf_resolve_binding_locked(cb, b);
            }
            bound = (uint32_t)count;
            live = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (!live) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTextures(%08x): the command buffer changed/finalized; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first_call && bound != 0u)
        LOG("[nvn] nvnCommandBufferBindTextures(%08x, stage %u, first %d, count %d, handles %08x): committed "
            "%u contiguous slot(s) under one lock; each non-zero handle resolved against the current pool\n",
            (unsigned)guest, (unsigned)stage, (int)first_index, (int)count, (unsigned)handles_guest,
            (unsigned)bound);
    else if (first_call)
        LOG("[nvn] nvnCommandBufferBindTextures(%08x, stage %u, first %d, count 0): valid no-op; no handle "
            "read, no slot changed\n", (unsigned)guest, (unsigned)stage, (int)first_index);
    {
        uint64_t x[7] = {stage, (uint32_t)first_index, (uint32_t)count, handles_guest, 0u, 0u, 0u};
        (void)cmd_record(c, guest, cmd_handle, CMD_BIND_TEXTURES, x, NULL, handles, (uint32_t)count * 8u, 0u);
    }
    RET(0u);
}

// CallCommands and CopyCommands have the same reference encoding: CMD_CALL with x[0]=count and the complete
// 8-byte guest handle array copied into extra.  The whole array is snapshotted before the record is reserved, so
// a memory callback cannot change the argument bytes under the copy.  The handles are copies, not deep lists.
static void nvn_command_buffer_call_common(Cpu *c, uint32_t guest, uint32_t count, uint32_t handles_guest) {
    uint64_t *handles = NULL;
    uint32_t bytes = 0u, cmd_handle = 0u;
    uint64_t x[7] = {0u, 0u, 0u, 0u, 0u, 0u, 0u};

    if (count != 0u) {
        if (count > NVN_CMD_MAX_EXTRA / 8u || handles_guest == 0u) {
            cmd_mark_failed_guest(guest);
            return;
        }
        bytes = count * 8u;
        if (!guest_span(handles_guest, bytes, MHGU_AOT_PERM_R)) {
            cmd_mark_failed_guest(guest);
            return;
        }
        handles = malloc(bytes);
        if (handles == NULL) {
            cmd_mark_failed_guest(guest);
            return;
        }
        if (mhgu_aot_read(handles_guest, bytes, handles).status != MHGU_AOT_OK) {
            free(handles);
            cmd_mark_failed_guest(guest);
            return;
        }
    }
    x[0] = count;
    x[1] = handles_guest;
    if (guest_u32(guest, &cmd_handle))
        (void)cmd_record(c, guest, cmd_handle, CMD_CALL, x, NULL, handles, bytes, 0u);
    else
        cmd_mark_failed_guest(guest);
    free(handles);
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
static NvnDraw g_draw_ring[NVN_DRAW_RING];
// Per-draw texture and vertex snapshots, one bounded record per ring slot and counts written in the same
// critical section.  A draw keeps only its non-zero active texture bindings, but each slot is sized for all 192,
// so there is no 16/32 truncation.  Resident bytes: texture 64 * 192 * sizeof(NvnTexSnapshot=56) = 688,128;
// texture counts 256; sequence stamps 512; draw summaries 64 * 28 = 1,792; vertex records 64 * 632 = 40,448
// (sizeof(NvnVertexState) is asserted above).  Whole draw ring: 731,136 bytes.  Nothing is malloc'd per draw and
// no historical frame accumulates.
static NvnTexSnapshot g_draw_tex_ring[NVN_DRAW_RING][NVN_TEX_BINDINGS];
static uint32_t g_draw_tex_count[NVN_DRAW_RING];
static NvnVertexState g_draw_vertex_ring[NVN_DRAW_RING];
static uint64_t g_draw_seq_ring[NVN_DRAW_RING];  // committed sequence stamped into this slot
static uint64_t g_draw_seq_newest;               // 0 before the first draw; sequences start at 1, never wrap
static uint32_t g_draw_next;  // ring cursor; the ring keeps the last NVN_DRAW_RING draws

// Every draw lands here: one bounded ring entry (with that draw's active binding snapshot), then a log line for
// the first draw and every 1000th.  The live command buffer is found from the CURRENT guest object word inside
// g_lock, never from a stale pointer captured outside it.  All per-draw snapshot data and its count are written
// under that one lock; only the log runs outside.  Changing the pool or re-registering later never rewrites a
// stored snapshot.
static void draw_note(const char *what, uint32_t cb_guest, uint64_t index_address,
                      bool index_resolved, bool indexed, NvnDraw *d) {
    uint32_t n = tally(FAM_DRAW);  // 1 for the first draw of the run
    uint32_t program = 0u, attribs = 0u, cb_streams = 0u, cb_vb0 = 0u;
    uint32_t snap_n = 0u, first_stage = 0u, first_slot = 0u, first_tex = 0u, first_guest = 0u;
    uint32_t first_live_id = 0u, first_view_guest = 0u, vb_n = 0u;
    uint64_t first_handle = 0u, first_va = 0u, first_epoch = 0u, first_upload = 0u;
    uint64_t vb_copy[NVN_MAX_VSTREAMS];
    NvnVertexState vertex;
    int32_t vp_copy[4], sc_copy[4];
    bool first_resolved = false, first_view_unapplied = false, first_payload = false;
    bool vp_set = false, sc_set = false;
    bool cmd_read = false, have_cmd = false;
    uint32_t cmd_handle = 0u;

    memset(vb_copy, 0, sizeof vb_copy);
    memset(&vertex, 0, sizeof vertex);
    memset(vp_copy, 0, sizeof vp_copy);
    memset(sc_copy, 0, sizeof sc_copy);
    if (cb_guest != 0u) cmd_read = guest_u32(cb_guest, &cmd_handle);
    pthread_mutex_lock(&g_lock);
    {
        NvnCmdBuf *cb = cmd_read ? cmd_of(cmd_handle) : NULL;
        uint64_t seq;
        uint32_t k = 0u;
        if (cb != NULL && cb->used && cb->guest == cb_guest) {
            have_cmd = true;
            program = cb->program;
            attribs = cb->attribs;
            cb_streams = cb->streams;
            if (cb_streams != 0u) cb_vb0 = (uint32_t)cb->vb[0].address;
            d->vb_addr = cb_vb0;
            d->streams = cb_streams;
            vertex.mode = d->mode;
            vertex.count = d->count;
            vertex.first = d->first;
            vertex.indexed = indexed ? 1u : 0u;
            vertex.index_type = d->ib_format;
            vertex.index_count = indexed ? d->count : 0u;
            vertex.index_address = index_address;
            vertex.index_resolved = index_resolved ? 1u : 0u;
            vertex.attrib_count = cb->attribs;
            memcpy(vertex.attrib, cb->attrib_state, sizeof vertex.attrib);
            vertex.stream_count = cb->stream_count;
            memcpy(vertex.stream, cb->stream, sizeof vertex.stream);
            vertex.vb_count = cb_streams;
            memcpy(vertex.vb, cb->vb, sizeof vertex.vb);
            for (uint32_t stage = 0; stage < NVN_TEX_STAGES; stage++) {
                for (uint32_t slot = 0; slot < NVN_TEX_SLOTS; slot++) {
                    NvnTextureBinding *b = &cb->bindings[stage][slot];
                    NvnTexSnapshot *s;
                    if (b->handle == 0u) continue;  // empty slots never query the registration table
                    cmdbuf_resolve_binding_locked(cb, b);
                    s = &g_draw_tex_ring[g_draw_next][k++];
                    s->handle = b->handle;
                    s->texture_tex = b->texture_tex;
                    s->texture_guest = b->texture_guest;
                    s->texture_live_id = b->texture_live_id;
                    s->view_guest = b->view_guest;
                    s->texture_va = b->texture_va;
                    s->stage = (uint8_t)stage;
                    s->index = (uint8_t)slot;
                    s->resolved = b->resolved;
                    s->view_unapplied = b->view_unapplied;
                    s->payload_valid = false;
                    s->texture_epoch = 0u;
                    s->upload_revision = 0u;
                    if (b->resolved) {
                        NvnTexture *lt = tex_of(b->texture_tex);
                        if (lt != NULL && lt->used && lt->guest == b->texture_guest) {
                            s->texture_epoch = lt->id;
                            s->payload_valid = lt->payload_valid && !lt->payload_write_active;
                            s->upload_revision = s->payload_valid ? lt->upload_revision : 0u;
                        }
                    }
                    if (k == 1u) {
                        first_handle = b->handle;
                        first_tex = b->texture_tex;
                        first_guest = b->texture_guest;
                        first_live_id = b->texture_live_id;
                        first_view_guest = b->view_guest;
                        first_va = b->texture_va;
                        first_epoch = s->texture_epoch;
                        first_upload = s->upload_revision;
                        first_payload = s->payload_valid;
                        first_stage = stage;
                        first_slot = slot;
                        first_resolved = b->resolved;
                        first_view_unapplied = b->view_unapplied;
                    }
                }
            }
            snap_n = k;
            if (n == 1u) {
                for (vb_n = 0; vb_n < NVN_MAX_VSTREAMS && vb_n < cb_streams; vb_n++)
                    vb_copy[vb_n] = cb->vb[vb_n].address;
                for (uint32_t i = 0; i < 4u; i++) {
                    vp_copy[i] = cb->viewport[i];
                    sc_copy[i] = cb->scissor[i];
                }
                vp_set = cb->viewport_set;
                sc_set = cb->scissor_set;
            }
        }
        if (g_draw_seq_newest == UINT64_MAX)
            FATAL("nvn: draw sequence exhausted; refusing to wrap\n");
        seq = g_draw_seq_newest + 1u;
        g_draw_ring[g_draw_next] = *d;
        g_draw_vertex_ring[g_draw_next] = vertex;
        g_draw_tex_count[g_draw_next] = snap_n;
        g_draw_seq_ring[g_draw_next] = seq;
        g_draw_seq_newest = seq;
        g_draw_next = (g_draw_next + 1u) % NVN_DRAW_RING;
    }
    pthread_mutex_unlock(&g_lock);
    if (n != 1u && (n % 1000u) != 0u) return;  // the ring has it; the log does not, by design
    LOG("[nvn] draw %u %s: mode %u count %u first %u | index buffer %08x fmt %u | stream 0 %08x, %u stream(s) "
        "bound | program %08x | attributes %u | active texture bindings %u (ring keeps the last %u draws)\n",
        (unsigned)n, what, (unsigned)d->mode, (unsigned)d->count, (unsigned)d->first, (unsigned)d->ib_addr,
        (unsigned)d->ib_format, (unsigned)d->vb_addr, (unsigned)d->streams, (unsigned)program, (unsigned)attribs,
        (unsigned)snap_n, (unsigned)NVN_DRAW_RING);
    if (snap_n != 0u)
        LOG("[nvn]   draw %u first active binding: stage %u slot %u handle %016llx -> texture %08x guest %08x "
            "id %u epoch %llu upload %llu payload %s dataVA %016llx resolved %s view %08x (%s)\n",
            (unsigned)n, (unsigned)first_stage, (unsigned)first_slot, (unsigned long long)first_handle,
            (unsigned)first_tex, (unsigned)first_guest, (unsigned)first_live_id,
            (unsigned long long)first_epoch, (unsigned long long)first_upload,
            first_payload ? "valid" : "invalid", (unsigned long long)first_va,
            first_resolved ? "yes" : "no", (unsigned)first_view_guest,
            first_view_unapplied ? "recorded/unapplied" : "none");
    if (n == 1u && have_cmd) {
        uint32_t i;
        for (i = 0; i < vb_n; i++)
            LOG("[nvn]   draw 1 stream %u: %08x\n", (unsigned)i, (unsigned)vb_copy[i]);
        LOG("[nvn]   draw 1 viewport %d,%d %dx%d (%s), scissor %d,%d %dx%d (%s)\n", vp_copy[0], vp_copy[1],
            vp_copy[2], vp_copy[3], vp_set ? "set" : "never set", sc_copy[0], sc_copy[1], sc_copy[2], sc_copy[3],
            sc_set ? "set" : "never set");
        LOG("[nvn]   draw 1 is diagnostic only: the real CmdRec stream is in guest memory and is read by "
            "mhgu_nvn_scene_decode_submission; no GPU submission or present is connected\n");
    }
}

// void nvnCommandBufferDrawArrays(NVNcommandBuffer *, NVNdrawPrimitives, int, int): mode, first, count.
HLE_FUNC("nvnCommandBufferDrawArrays", nvn_command_buffer_draw_arrays) {
    uint32_t guest = ARG(0);
    NvnDraw d;

    memset(&d, 0, sizeof d);
    d.mode = ARG(1);
    d.first = ARG(2);
    d.count = ARG(3);
    d.ib_format = 0u;  // no index buffer: this is the arrays form
    d.ib_addr = 0u;
    draw_note("DrawArrays", guest, 0u, false, false, &d);
    {
        uint32_t cmd_handle = 0u;
        uint64_t x[7] = {ARG(1), ARG(2), ARG(3), 0u, 1u, 0u, 0u};
        if (guest_u32(guest, &cmd_handle))
            (void)cmd_record(c, guest, cmd_handle, CMD_DRAW_ARRAYS, x, NULL, NULL, 0u, 0u);
        else
            cmd_mark_failed_guest(guest);
    }
    RET(0u);
}

// void nvnCommandBufferDrawElements(NVNcommandBuffer *, NVNdrawPrimitives, NVNindexType, int, NVNbufferAddress): the
// index buffer address is the 64-bit fifth argument, so it is the first stacked argument (r0-r3 carry the four
// packed values).
HLE_FUNC("nvnCommandBufferDrawElements", nvn_command_buffer_draw_elements) {
    uint32_t guest = ARG(0), type = ARG(2);
    uint64_t index_buffer = ((uint64_t)STK(1) << 32) | STK(0);
    NvnDraw d;

    memset(&d, 0, sizeof d);
    d.mode = ARG(1);
    d.count = ARG(3);
    d.first = 0u;  // DrawElements has no first-vertex argument; the index buffer carries the offsets
    d.ib_format = type;
    d.ib_addr = gpu_addr(index_buffer, "nvnCommandBufferDrawElements");
    draw_note("DrawElements", guest, index_buffer,
              vertex_index_span_resolved(index_buffer, type, d.count), true, &d);
    {
        uint32_t cmd_handle = 0u;
        uint64_t x[7] = {ARG(1), ARG(2), ARG(3), index_buffer, 0u, 0u, 1u};
        if (guest_u32(guest, &cmd_handle))
            (void)cmd_record(c, guest, cmd_handle, CMD_DRAW_ELEMENTS, x, NULL, NULL, 0u, 0u);
        else
            cmd_mark_failed_guest(guest);
    }
    RET(0u);
}

// void nvnCommandBufferSetViewports(NVNcommandBuffer *, int first, size_t count, const NVNviewport *):
// the reference records one CMD_SET_VIEWPORTS entry of count*16 bytes (cmdbuf.c:194).  This port's
// decoder already consumes that exact shape (first from x[0], count from x[1], count*16 bytes read at
// decode time), so the record is emitted with the guest array as its source and nothing is staged host-side.
HLE_FUNC("nvnCommandBufferSetViewports", nvn_command_buffer_set_viewports) {
    uint32_t guest = ARG(0), first = ARG(1), count = ARG(2), array = ARG(3);
    uint32_t cmd_handle = 0u;
    uint64_t x[7] = {first, count, 0u, 0u, 0u, 0u, 0u};
    uint32_t bytes = (count > 64u) ? 0u : count * 16u;  /* >64 is beyond any NVNviewport array this
                                                             port's decoder accepts; a count that large is
                                                             refused at record time rather than emitting a
                                                             record the decoder must reject wholesale */
    tally(FAM_CMDBUF);
    if (bytes != 0u && (array == 0u || !guest_span(array, bytes, MHGU_AOT_PERM_R))) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle))
        (void)cmd_record(c, guest, cmd_handle, CMD_SET_VIEWPORTS, x, NULL, NULL, bytes, bytes != 0u ? array : 0u);
    else
        cmd_mark_failed_guest(guest);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetScissors", nvn_command_buffer_set_scissors) {
    uint32_t guest = ARG(0), first = ARG(1), count = ARG(2), array = ARG(3);
    uint32_t cmd_handle = 0u;
    uint64_t x[7] = {first, count, 0u, 0u, 0u, 0u, 0u};
    uint32_t bytes = (count > 64u) ? 0u : count * 16u;
    tally(FAM_CMDBUF);
    if (bytes != 0u && (array == 0u || !guest_span(array, bytes, MHGU_AOT_PERM_R))) {
        cmd_mark_failed_guest(guest);
        RET(0u);
        return;
    }
    if (guest_u32(guest, &cmd_handle))
        (void)cmd_record(c, guest, cmd_handle, CMD_SET_SCISSORS, x, NULL, NULL, bytes, bytes != 0u ? array : 0u);
    else
        cmd_mark_failed_guest(guest);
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
NVN_CB_NOOP(nvn_command_buffer_bind_separate_samplers, "nvnCommandBufferBindSeparateSamplers", "")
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

// ---- recorded command-stream decoder (production scene transport) --------------------------------------
// The 64-slot ring above is diagnostic.  This decoder reads the real guest CmdRec stream and builds immutable
// submission packets.  It never uses cb->bindings or the draw ring: replay state is advanced only by the
// records it executes, so a callee's bind is visible to a caller's later Draw.  No guest call is made and
// g_lock is held for the whole decode.
typedef struct {
    mhgu_nvn_scene_draw summary;
    mhgu_nvn_scene_vertex_state vertex;
    uint64_t source_handle;
    uint32_t source_index;
    uint32_t tex_first;
    uint32_t tex_count;
    mhgu_nvn_scene_draw_state state;
    uint32_t reserved;
    uint64_t geom_offset, geom_bytes;  // owned geometry region offset within the header's geometry area, exact bytes
    uint64_t geom_source_start;        // complete source VA copied for this Draw; trace identity only
    uint32_t geom_stride, geom_off;
    uint32_t geom_count, geom_first;
    uint32_t geom_format, geom_mode;
    uint32_t geom_owned;               // 1 only after the full source span copied; 0 means UNSUPPORTED
} NvnSubDraw;

// One executed scene action.  The fixed public snapshot is copied verbatim by the reader; rt_first/ubo_first
// are indexes into the submission's compact target/uniform arrays, never pointers.  Array order is execution
// order.
typedef struct {
    mhgu_nvn_scene_action pub;
    uint32_t rt_first, ubo_first;
    uint32_t program_first, program_count;  // compact active source-stage range in the owned block
} NvnSubAction;

typedef struct {
    mhgu_nvn_scene_uniform pub;
    uint64_t offset;  // byte offset from the submission's ubo_bytes_offset; no pointer escapes
} NvnSubUniform;

// Private per-binding sampler+layout wrapper.  The public sampler_profile is copied by the old 104-byte
// sampler reader; the extra 8-byte layout remains private to the submission block.
typedef struct {
    mhgu_nvn_scene_sampler_profile sampler;
    mhgu_nvn_scene_texture_layout layout;
} NvnSubSampledBinding;
typedef char nvn_sub_sampled_binding_size[(sizeof(NvnSubSampledBinding) == 112u) ? 1 : -1];

typedef struct {
    mhgu_nvn_scene_submission_info info;  // exactly the old 56-byte public ABI
    // Frozen per-submission device modes.  This grows the private header from 120 to 136 bytes; every array
    // offset is derived from sizeof(NvnSubHeader) below, so the budget/span/layout checks move with it, and the
    // public info/draw/vertex/texture/action records are untouched.
    mhgu_nvn_scene_submission_device_state device;
    uint32_t draws_offset, textures_offset, samplers_offset;
    uint32_t actions_offset, actions_count;
    uint32_t rts_offset, rt_count;
    uint32_t ubos_offset, ubo_count;
    uint32_t ubo_bytes_offset, programs_offset;
    uint32_t programs_count, sampler_count;
    uint32_t geometry_offset, geometry_size;
    uint32_t reserved0;
} NvnSubHeader;

typedef struct {
    bool used;
    uint64_t seq;
    uint8_t *block;
    uint64_t bytes;
} NvnSubSlot;

typedef struct {
    uint8_t *draws;
    uint32_t draw_cap, draw_used;
    uint8_t *texs;
    uint32_t tex_cap, tex_used;
    uint8_t *samplers;
    uint32_t sampler_cap, sampler_used;
    uint8_t *actions;
    uint32_t action_cap, action_used;
    uint8_t *rts;
    uint32_t rt_cap, rt_used;
    uint8_t *ubos;
    uint32_t ubo_cap, ubo_used;
    uint8_t *ubo_bytes;
    uint32_t ubo_bytes_cap, ubo_bytes_used;
    uint8_t *programs;
    uint32_t program_cap, program_used, program_count;
    uint8_t *geom;
    uint32_t geom_cap, geom_used;
    uint32_t draw_count, tex_count, sampler_count, action_count, rt_count, ubo_count;
    uint32_t handle_bytes;
} NvnSubBuilder;

typedef struct {
    uint64_t address, size;
} NvnUboRange;

typedef struct {
    bool valid;
    uint32_t program[NVN_PROG_STAGES];
    uint32_t program_mask[NVN_PROG_STAGES];
    uint32_t program_handle[NVN_PROG_STAGES];  // lifetime handle captured at BindProgram
    uint64_t program_id[NVN_PROG_STAGES];      // lifetime id; reinit invalidates, SetShaders does not
    uint32_t pool_handle, pool_guest;
    uint64_t pool_id;
    uint32_t sampler_pool_handle, sampler_pool_guest;
    uint64_t sampler_pool_id, sampler_pool_generation;
    uint64_t tex[NVN_TEX_STAGES][NVN_TEX_SLOTS];
    NvnUboRange ubuf[NVN_UBO_STAGES][NVN_UBO_SLOTS];
    uint32_t rt_color[NVN_RT_COLORS];
    uint32_t rt_depth;
    uint32_t rt_n;
    uint32_t attribs, attrib[NVN_MAX_VSTREAMS];
    uint32_t stream_count;
    mhgu_nvn_scene_vertex_stream stream[NVN_MAX_VSTREAMS];
    mhgu_nvn_scene_vertex_buffer vb[NVN_MAX_VSTREAMS];
    uint32_t streams;
    float viewport[16][4];
    int32_t scissor[16][4];
    uint32_t viewport_set_mask, scissor_set_mask;
    uint8_t blend_state[8][8];
    uint8_t color_state[4];
    uint32_t channel_mask;
    uint8_t depth_stencil_state[8];
    uint8_t multisample_state[24];
    uint8_t polygon_state[4];
    float depth_range[16][2];
    uint32_t depth_range_set_mask;
    uint32_t state_valid_mask;
} NvnReplayState;

static NvnSubSlot g_sub_slots[MHGU_NVN_SCENE_SUBMISSION_SLOTS];
static uint64_t g_sub_newest;
static uint64_t g_sub_next_seq = 1u;
static uint64_t g_sub_retained_bytes;
static NvnReplayState g_replay;
static mhgu_nvn_scene_texture g_decode_tex[NVN_TEX_BINDINGS];  // decode scratch, guarded by g_lock
static NvnSubSampledBinding g_decode_sampler[NVN_TEX_BINDINGS];  // private 112-byte binding, same ordinal as g_decode_tex

typedef char nvn_scene_draw_state_size_matches[(sizeof(mhgu_nvn_scene_draw_state) == 124u) ? 1 : -1];
typedef char nvn_scene_draw_geometry_info_size_matches[(sizeof(mhgu_nvn_scene_draw_geometry_info) == 48u) ? 1 : -1];
typedef char nvn_sub_draw_size_matches[(sizeof(NvnSubDraw) % 8u) == 0u ? 1 : -1];
typedef char nvn_sub_draw_exact_size_matches[(sizeof(NvnSubDraw) == 872u) ? 1 : -1];
typedef char nvn_sub_header_size_matches[(sizeof(NvnSubHeader) % 8u) == 0u ? 1 : -1];
typedef char nvn_sub_header_exact_size[(sizeof(NvnSubHeader) == 136u) ? 1 : -1];
typedef char nvn_sub_device_state_size[(sizeof(mhgu_nvn_scene_submission_device_state) == 16u) ? 1 : -1];

// Copy the current replay source state into the fixed per-Draw packet.  This is a value snapshot only: it does
// not interpret source enums, reject a Draw, or turn any valid bit into a GXM pipeline claim.
static void state_snapshot(const NvnReplayState *s, mhgu_nvn_scene_draw_state *out) {
    memset(out, 0, sizeof *out);
    memcpy(out->blend, s->blend_state, sizeof out->blend);
    memcpy(out->color, s->color_state, sizeof out->color);
    out->channel_mask = s->channel_mask;
    memcpy(out->depth_stencil, s->depth_stencil_state, sizeof out->depth_stencil);
    memcpy(out->multisample, s->multisample_state, sizeof out->multisample);
    memcpy(out->polygon, s->polygon_state, sizeof out->polygon);
    out->depth_range0[0] = f32_bits(s->depth_range[0][0]);
    out->depth_range0[1] = f32_bits(s->depth_range[0][1]);
    out->valid_mask = s->state_valid_mask;
}
typedef char nvn_sub_action_size_matches[(sizeof(NvnSubAction) % 8u) == 0u ? 1 : -1];
typedef char nvn_sub_uniform_size_matches[(sizeof(NvnSubUniform) % 8u) == 0u ? 1 : -1];
typedef char nvn_sub_program_size_matches[(sizeof(mhgu_nvn_scene_program_stage) % 8u) == 0u ? 1 : -1];
typedef char nvn_sub_program_exact_size[(sizeof(mhgu_nvn_scene_program_stage) == 80u) ? 1 : -1];

static uint64_t sub_temp_bytes_locked(const NvnSubBuilder *b) {
    return (uint64_t)b->draw_cap + (uint64_t)b->tex_cap + (uint64_t)b->sampler_cap +
           (uint64_t)b->action_cap + (uint64_t)b->rt_cap + (uint64_t)b->ubo_cap +
           (uint64_t)b->ubo_bytes_cap + (uint64_t)b->program_cap + (uint64_t)b->geom_cap;
}

static bool sub_budget_ok_locked(uint64_t temp_bytes, uint64_t handle_bytes) {
    uint64_t total;

    if (temp_bytes > MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES) return false;
    if (handle_bytes > MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES - temp_bytes) return false;
    total = temp_bytes + handle_bytes;
    if (g_sub_retained_bytes > MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES) return false;
    return g_sub_retained_bytes <= MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES - total;
}

static bool sub_align8_u64(uint64_t value, uint64_t *out) {
    if (value > UINT64_MAX - 7u) return false;
    *out = (value + 7u) & ~(uint64_t)7u;
    return true;
}

static bool sub_next_offset(uint64_t base, uint64_t add, uint64_t *out) {
    if (base > UINT64_MAX - add) return false;
    return sub_align8_u64(base + add, out);
}

static bool sub_add_u64(uint64_t a, uint64_t b, uint64_t *out) {
    if (a > UINT64_MAX - b) return false;
    *out = a + b;
    return true;
}

// One grow rule for every builder array.  The old cap is replaced by the new one in the temp-byte sum, so the
// check is about real malloc'd bytes, not requested lengths.  All arithmetic is 64-bit and the index-space
// total is bounded by the same 8 MiB policy as the retained blocks.
static bool sub_reserve_bytes_locked(NvnSubBuilder *b, uint8_t **ptr, uint32_t *cap, uint32_t used,
                                     uint32_t add) {
    uint64_t need, newcap, temp;
    uint8_t *p;

    if (add == 0u) return true;
    need = (uint64_t)used + (uint64_t)add;
    if (need > UINT32_MAX) return false;
    if (need <= (uint64_t)*cap) return true;
    newcap = *cap ? (uint64_t)*cap : 4096u;
    while (newcap < need) {
        if (newcap >= MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES) {
            newcap = need;
            break;
        }
        newcap *= 2u;
    }
    if (newcap > UINT32_MAX) return false;
    temp = sub_temp_bytes_locked(b) - (uint64_t)*cap + newcap;
    if (!sub_budget_ok_locked(temp, b->handle_bytes)) return false;
    p = realloc(*ptr, (size_t)newcap);
    if (p == NULL) return false;
    *ptr = p;
    *cap = (uint32_t)newcap;
    return true;
}

static bool sub_reserve_draws_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->draws, &b->draw_cap, b->draw_used, add);
}

static bool sub_reserve_texs_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->texs, &b->tex_cap, b->tex_used, add);
}

static bool sub_reserve_actions_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->actions, &b->action_cap, b->action_used, add);
}

static bool sub_reserve_rts_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->rts, &b->rt_cap, b->rt_used, add);
}

static bool sub_reserve_ubos_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->ubos, &b->ubo_cap, b->ubo_used, add);
}

static bool sub_reserve_ubo_bytes_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->ubo_bytes, &b->ubo_bytes_cap, b->ubo_bytes_used, add);
}

static bool sub_reserve_programs_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->programs, &b->program_cap, b->program_used, add);
}

static bool sub_reserve_geom_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->geom, &b->geom_cap, b->geom_used, add);
}

static bool sub_reserve_samplers_locked(NvnSubBuilder *b, uint32_t add) {
    return sub_reserve_bytes_locked(b, &b->samplers, &b->sampler_cap, b->sampler_used, add);
}

static bool sub_append_draw_locked(NvnSubBuilder *b, const NvnSubDraw *d,
                                   const mhgu_nvn_scene_texture *texs,
                                   const NvnSubSampledBinding *samplers, uint32_t n) {
    NvnSubDraw copy;
    if (b->draw_count >= MHGU_NVN_SCENE_SUBMISSION_MAX_DRAWS) return false;
    if (!sub_reserve_draws_locked(b, (uint32_t)sizeof *d)) return false;
    if (n != 0u) {
        uint32_t bytes = n * (uint32_t)sizeof(mhgu_nvn_scene_texture);
        uint32_t sbytes = n * (uint32_t)sizeof(NvnSubSampledBinding);
        if (!sub_reserve_texs_locked(b, bytes)) return false;
        if (!sub_reserve_samplers_locked(b, sbytes)) return false;
        memcpy(b->texs + b->tex_used, texs, (size_t)bytes);
        memcpy(b->samplers + b->sampler_used, samplers, (size_t)sbytes);
        b->tex_used += bytes;
        b->sampler_used += sbytes;
    }
    copy = *d;
    copy.tex_first = b->tex_count;
    copy.tex_count = n;
    memcpy(b->draws + b->draw_used, &copy, sizeof copy);
    b->draw_used += (uint32_t)sizeof copy;
    b->draw_count++;
    b->tex_count += n;
    b->sampler_count += n;
    return true;
}

// Append one action and its compact arrays.  Only active/non-NULL entries are passed in; nothing is copied for
// a clear's uniforms and nothing is allocated per possible slot.  The fixed action snapshot lives in the action
// record; the reader assembles the rest from these indexes.
static bool sub_append_action_locked(NvnSubBuilder *b, const NvnSubAction *a,
                                     const mhgu_nvn_scene_render_target *rts, uint32_t rt_n,
                                     const NvnSubUniform *us, uint32_t ubo_n) {
    NvnSubAction copy;

    if (b->action_count >= MHGU_NVN_SCENE_SUBMISSION_MAX_ACTIONS) return false;
    if (!sub_reserve_actions_locked(b, (uint32_t)sizeof *a)) return false;
    if (rt_n != 0u) {
        uint32_t bytes = rt_n * (uint32_t)sizeof *rts;
        if (!sub_reserve_rts_locked(b, bytes)) return false;
        memcpy(b->rts + b->rt_used, rts, (size_t)bytes);
        b->rt_used += bytes;
    }
    if (ubo_n != 0u) {
        uint32_t bytes = ubo_n * (uint32_t)sizeof *us;
        if (!sub_reserve_ubos_locked(b, bytes)) return false;
        memcpy(b->ubos + b->ubo_used, us, (size_t)bytes);
        b->ubo_used += bytes;
    }
    copy = *a;
    copy.pub.target_count = rt_n;
    copy.pub.uniform_count = ubo_n;
    copy.rt_first = b->rt_count;
    copy.ubo_first = b->ubo_count;
    memcpy(b->actions + b->action_used, &copy, sizeof copy);
    b->action_used += (uint32_t)sizeof copy;
    b->action_count++;
    b->rt_count += rt_n;
    b->ubo_count += ubo_n;
    return true;
}

typedef struct {
    NvnReplayState *state;
    NvnSubBuilder *builder;
    uint32_t records;
    uint64_t top_handle;
    uint32_t top_index;
    uint32_t record_address;  // guest address of the CmdRec being executed
    uint32_t record_depth;    // CALL depth of that record
} NvnDecodeCtx;

// Resolve the complete 64-bit source handle against the CURRENT live sampler pool and the latest registration.
// This is a conservative all-active rule: any active texture handle without a live pool/entry fails the whole
// submission.  A zero handle is a true unbind and is skipped by decode_draw, not looked up as samplerID 0.
static bool sampler_profile_from_handle_locked(const NvnDecodeCtx *ctx, uint64_t handle,
                                               mhgu_nvn_scene_sampler_profile *out) {
    // pool + entry + parent memory pool must all be live at submit execution; no default sampler row.
    uint32_t sid = (uint32_t)((handle >> 20) & 0x00000FFFu);
    NvnSamplerPool *sp;
    NvnSamplerRegistration *r;
    NvnPool *parent;
    if (ctx->state->sampler_pool_handle == 0u) return false;
    sp = samplerpool_of(ctx->state->sampler_pool_handle);
    if (sp == NULL || !sp->used || sp->guest != ctx->state->sampler_pool_guest ||
        sp->id != ctx->state->sampler_pool_id || sp->generation != ctx->state->sampler_pool_generation)
        return false;
    parent = sp->parent_memory_pool_handle ? pool_of(sp->parent_memory_pool_handle) : NULL;
    if (parent == NULL || parent->guest != sp->parent_memory_pool_guest ||
        parent->id != sp->parent_memory_pool_id)
        return false;
    if (sid >= sp->count) return false;
    r = samplerreg_find_locked(sp->handle, (int32_t)sid);
    if (r == NULL) return false;
    memset(out, 0, sizeof *out);
    out->handle = handle;
    out->pool_id = sp->id;
    out->pool_generation = sp->generation;
    out->entry_revision = r->entry_revision;
    out->pool_guest = sp->guest;
    out->entry_id = sid;
    out->state = r->state;
    return true;
}

static bool decode_read_u64(uint32_t at, uint64_t *out) {
    return mhgu_aot_read(at, 8u, out).status == MHGU_AOT_OK;
}

// Snapshot one render target from the source NVNtexture* identity.  Only the object's +0 opaque word is read
// from guest memory; every other field comes from the live host record after the three-way guest/handle/parent
// check.  A dead or unreadable object keeps `guest` as the captured identity with resolved=0 and no host
// handle/epoch, so a consumer can never bind a later object that reused the slot.
static void decode_rt_snapshot(uint32_t index, uint32_t guest_ptr, mhgu_nvn_scene_render_target *out) {
    NvnTexture *t;
    uint32_t handle = 0u;

    memset(out, 0, sizeof *out);
    out->index = index;
    out->guest = guest_ptr;
    if (guest_ptr == 0u || !guest_u32(guest_ptr, &handle)) return;
    t = tex_of(handle);
    if (t == NULL || !t->used || t->guest != guest_ptr || !texture_parent_live_locked(t, NULL)) return;
    out->texture = t->handle;
    out->format = t->format;
    out->width = t->width;
    out->height = t->height;
    out->depth = t->depth;
    out->levels = t->levels;
    out->samples = t->samples;
    out->texture_epoch = t->id;
    out->resolved = 1u;
}

static void decode_action_common(NvnDecodeCtx *ctx, NvnSubAction *a, uint32_t kind) {
    memset(a, 0, sizeof *a);
    a->pub.kind = kind;
    a->pub.draw_ordinal = 0xFFFFFFFFu;
    a->pub.source_handle = ctx->top_handle;
    a->pub.source_index = ctx->top_index;
    a->pub.source_address = ctx->record_address;
    a->pub.source_depth = ctx->record_depth;
    memcpy(a->pub.program_ref, ctx->state->program, sizeof a->pub.program_ref);
    memcpy(a->pub.program_mask, ctx->state->program_mask, sizeof a->pub.program_mask);
    memcpy(a->pub.viewport, ctx->state->viewport[0], sizeof a->pub.viewport);
    memcpy(a->pub.scissor, ctx->state->scissor[0], sizeof a->pub.scissor);
    a->pub.viewport_set = (ctx->state->viewport_set_mask & 1u) != 0u ? 1u : 0u;
    a->pub.scissor_set = (ctx->state->scissor_set_mask & 1u) != 0u ? 1u : 0u;
}

// Freeze exactly the active source stages a Draw action names.  This is execution-time state: a BindProgram
// recorded earlier stores no source_epoch, so a SetShaders before submission is reflected here; a SetShaders
// after this block is published cannot change it.  A reinitialized program fails the whole submission through
// the handle+id check.  Clear actions call no snapshot and copy no program metadata.
static bool decode_program_snapshot(NvnDecodeCtx *ctx, NvnSubAction *a) {
    uint32_t first = ctx->builder->program_count;

    for (uint32_t stage = 0u; stage < NVN_PROG_STAGES; stage++) {
        uint32_t ref = ctx->state->program[stage];
        uint32_t handle = ctx->state->program_handle[stage];
        uint64_t id = ctx->state->program_id[stage];
        NvnProgram *p;
        NvnProgramStage *src;
        mhgu_nvn_scene_program_stage *dst;

        if (ref == 0u) continue;
        if (handle == 0u || id == 0u) return false;
        p = prog_of(handle);
        if (p == NULL || !p->used || p->guest != ref || p->id != id) return false;
        if (p->source_metadata_accepted == 0u) return false;
        if ((p->stage_mask & (1u << stage)) == 0u) continue;
        src = &p->stages[stage];
        if (src->header_bytes != NVN_PROGRAM_HEADER_BYTES) return false;
        if (!sub_reserve_programs_locked(ctx->builder, (uint32_t)sizeof *dst)) return false;
        dst = (mhgu_nvn_scene_program_stage *)(ctx->builder->programs + ctx->builder->program_used);
        memset(dst, 0, sizeof *dst);
        dst->code_addr = src->code_addr;
        dst->program_id = p->id;
        dst->source_epoch = p->source_epoch;
        dst->control_va = src->control_va;
        dst->const_offset = src->const_offset;
        dst->const_size = src->const_size;
        dst->stage = src->stage;
        dst->header_bytes = src->header_bytes;
        dst->flags = MHGU_NVN_SCENE_PROGRAM_SOURCE_ACCEPTED | MHGU_NVN_SCENE_PROGRAM_NATIVE_GXP_REQUIRED;
        if (src->constant_span_valid != 0u) dst->flags |= MHGU_NVN_SCENE_PROGRAM_CONSTANT_SPAN_VALID;
        if (src->known_xyuv_profile) dst->flags |= MHGU_NVN_SCENE_PROGRAM_SOURCE_XYUV;
        memcpy(dst->header_sha256, src->header_sha256, sizeof dst->header_sha256);
        ctx->builder->program_used += (uint32_t)sizeof *dst;
        ctx->builder->program_count++;
    }
    a->program_first = first;
    a->program_count = ctx->builder->program_count - first;
    return true;
}

// Append the Draw action and the actual bytes of every active uniform range.  The copy happens here, while the
// Draw record is decoded, and is owned by this submission; nothing is read at record time or from a later
// "latest" buffer.  An active range that cannot be read, or any byte that would exceed the 8 MiB real budget,
// fails the whole submission instead of being truncated.  A zero range is unbound and contributes no entry.
static bool decode_draw_action(NvnDecodeCtx *ctx, uint32_t draw_ordinal) {
    NvnSubAction a;
    mhgu_nvn_scene_render_target rts[NVN_RT_TARGETS];
    NvnSubUniform us[NVN_UBO_STAGES * NVN_UBO_SLOTS];
    uint32_t rt_n = 0u, ubo_n = 0u, i, stage, slot;

    memset(rts, 0, sizeof rts);
    memset(us, 0, sizeof us);
    decode_action_common(ctx, &a, NVN_ACTION_DRAW);
    a.pub.draw_ordinal = draw_ordinal;
    if (!decode_program_snapshot(ctx, &a)) return false;
    for (i = 0u; i < ctx->state->rt_n && i < NVN_RT_COLORS; i++) {
        if (ctx->state->rt_color[i] == 0u) continue;
        decode_rt_snapshot(i, ctx->state->rt_color[i], &rts[rt_n++]);
    }
    if (ctx->state->rt_depth != 0u)
        decode_rt_snapshot(NVN_RT_COLORS, ctx->state->rt_depth, &rts[rt_n++]);
    for (stage = 0u; stage < NVN_UBO_STAGES; stage++) {
        for (slot = 0u; slot < NVN_UBO_SLOTS; slot++) {
            const NvnUboRange *r = &ctx->state->ubuf[stage][slot];
            uint32_t offset;

            if (r->address == 0u && r->size == 0u) continue;  // unbound: never a fabricated zero matrix
            if (r->size == 0u) continue;                       // a zero-length range binds no bytes
            if (r->address == 0u || r->address > (uint64_t)UINT32_MAX || r->size > (uint64_t)UINT32_MAX)
                return false;
            if (!guest_span((uint32_t)r->address, (uint32_t)r->size, MHGU_AOT_PERM_R)) return false;
            offset = ctx->builder->ubo_bytes_used;
            if (!sub_reserve_ubo_bytes_locked(ctx->builder, (uint32_t)r->size)) return false;
            if (mhgu_aot_read((uint32_t)r->address, (uint32_t)r->size,
                              ctx->builder->ubo_bytes + offset).status != MHGU_AOT_OK)
                return false;
            ctx->builder->ubo_bytes_used += (uint32_t)r->size;
            us[ubo_n].pub.stage = stage;
            us[ubo_n].pub.slot = slot;
            us[ubo_n].pub.bytes_valid = 1u;
            us[ubo_n].pub.address = r->address;
            us[ubo_n].pub.size = r->size;
            us[ubo_n].pub.bytes = r->size;
            us[ubo_n].offset = (uint64_t)offset;
            ubo_n++;
        }
    }
    return sub_append_action_locked(ctx->builder, &a, rts, rt_n, us, ubo_n);
}

// A clear only needs the one target it actually touched (the selected colour or depth) and its raw clear words.
// The source executes a clear against an unbound target as a no-op; such a record appends no scene action, and
// no UBO bytes are ever copied for a clear.
static bool decode_clear_action(NvnDecodeCtx *ctx, uint32_t kind, uint32_t index, const uint32_t color[4],
                                uint32_t mode, uint32_t mask, uint32_t depth_mask, uint32_t stencil,
                                uint32_t stencil_mask, uint32_t depth_bits) {
    NvnSubAction a;
    mhgu_nvn_scene_render_target rt;
    uint32_t guest_ptr, rt_index;

    decode_action_common(ctx, &a, kind);
    if (kind == NVN_ACTION_CLEAR_COLOR) {
        if (index >= NVN_RT_COLORS) return false;
        if (index >= ctx->state->rt_n || ctx->state->rt_color[index] == 0u) return true;  // source no-op
        guest_ptr = ctx->state->rt_color[index];
        rt_index = index;
        a.pub.clear_index = index;
        a.pub.clear_mask = mask;
        a.pub.clear_mode = mode;
        if (color != NULL) memcpy(a.pub.color, color, sizeof a.pub.color);
    } else {
        if (ctx->state->rt_depth == 0u) return true;  // source no-op
        guest_ptr = ctx->state->rt_depth;
        rt_index = NVN_RT_COLORS;
        a.pub.depth_bits = depth_bits;
        a.pub.depth_mask = depth_mask;
        a.pub.stencil = stencil;
        a.pub.stencil_mask = stencil_mask;
    }
    decode_rt_snapshot(rt_index, guest_ptr, &rt);
    return sub_append_action_locked(ctx->builder, &a, &rt, 1u, NULL, 0u);
}

typedef enum {
    NVN_GEOM_COPY_UNSUPPORTED = 0,
    NVN_GEOM_COPY_OK = 1,
    NVN_GEOM_COPY_FAIL = 2
} NvnGeomCopyResult;

static bool decode_geom_u64_add(uint64_t a, uint64_t b, uint64_t *out) {
    if (a > UINT64_MAX - b) return false;
    *out = a + b;
    return true;
}

static bool decode_geom_u64_mul(uint64_t a, uint64_t b, uint64_t *out) {
    if (a != 0u && b > UINT64_MAX / a) return false;
    *out = a * b;
    return true;
}

// The frozen geometry subset needs exactly the execution-time VS/FS pair and nothing else.  This is the same
// source profile flag the action snapshot publishes; it is source identity only and carries no native readiness.
static bool decode_geom_stage_is_xyuv(const NvnReplayState *s, uint32_t stage) {
    uint32_t ref = s->program[stage];
    uint32_t handle = s->program_handle[stage];
    uint64_t id = s->program_id[stage];
    NvnProgram *p;
    const NvnProgramStage *src;

    if (ref == 0u || handle == 0u || id == 0u) return false;
    p = prog_of(handle);
    if (p == NULL || !p->used || p->guest != ref || p->id != id) return false;
    if (p->source_metadata_accepted == 0u) return false;
    if ((p->stage_mask & (1u << stage)) == 0u) return false;
    src = &p->stages[stage];
    if (src->stage != stage || src->header_bytes != NVN_PROGRAM_HEADER_BYTES) return false;
    return src->known_xyuv_profile;
}

static bool decode_geom_profile_is_xyuv_pair(const NvnReplayState *s) {
    if (!decode_geom_stage_is_xyuv(s, 0u) || !decode_geom_stage_is_xyuv(s, 1u)) return false;
    for (uint32_t stage = 2u; stage < NVN_PROG_STAGES; stage++)
        if (s->program[stage] != 0u) return false;
    return true;
}

// Freeze only the source bytes the Draw actually addresses.  A profile/format/index/stride/mode outside the
// subset is UNSUPPORTED and keeps the generic Draw metadata without an owned span.  Once the subset is proven,
// any overflow, out-of-VB range, unreadable span, oversized span or allocator failure fails the whole submission.
static NvnGeomCopyResult decode_draw_geometry_locked(NvnDecodeCtx *ctx, bool indexed, const NvnCmdRec *rec,
                                                     NvnSubDraw *d) {
    const NvnReplayState *s = ctx->state;
    uint32_t mode, count, first, word, format, stream;
    int32_t offset;
    uint64_t stride, source_start, source_end, vb_end, first_bytes, tail, bytes;
    mhgu_aot_result rr;
    uint32_t geom_at;

    if (indexed) return NVN_GEOM_COPY_UNSUPPORTED;
    mode = (uint32_t)rec->x[0];
    count = (uint32_t)rec->x[2];
    first = (uint32_t)rec->x[1];
    if ((mode != 4u && mode != 5u) || count == 0u || count > 65535u)
        return NVN_GEOM_COPY_UNSUPPORTED;
    if (!decode_geom_profile_is_xyuv_pair(s)) return NVN_GEOM_COPY_UNSUPPORTED;
    if (s->attribs == 0u || s->stream_count == 0u || s->streams == 0u)
        return NVN_GEOM_COPY_UNSUPPORTED;
    word = s->attrib[0];
    format = word & 0xffu;
    stream = (word >> 8) & 0x1fu;
    offset = ((int32_t)word) >> 13;
    if (format != 0x2Eu || stream != 0u || offset < 0 || offset > 65535)
        return NVN_GEOM_COPY_UNSUPPORTED;
    stride = s->stream[0].stride;
    if (stride == 0u || stride > 65535u || s->stream[0].divisor != 0u ||
        stride < (uint64_t)offset + 16u)
        return NVN_GEOM_COPY_UNSUPPORTED;
    if (!s->vb[0].resolved || s->vb[0].address == 0u || s->vb[0].size == 0u ||
        s->vb[0].address > UINT32_MAX || s->vb[0].size > UINT32_MAX)
        return NVN_GEOM_COPY_UNSUPPORTED;
    if (!decode_geom_u64_mul((uint64_t)first, stride, &first_bytes) ||
        !decode_geom_u64_add(s->vb[0].address, first_bytes, &source_start) ||
        !decode_geom_u64_mul((uint64_t)(count - 1u), stride, &tail) ||
        !decode_geom_u64_add(tail, (uint64_t)offset + 16u, &bytes) ||
        !decode_geom_u64_add(source_start, bytes, &source_end) ||
        !decode_geom_u64_add(s->vb[0].address, s->vb[0].size, &vb_end))
        return NVN_GEOM_COPY_FAIL;
    if (bytes == 0u || bytes > MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES || bytes > UINT32_MAX)
        return NVN_GEOM_COPY_FAIL;
    if (source_start < s->vb[0].address || source_end < source_start || source_end > vb_end ||
        source_start > UINT32_MAX || source_end > MHGU_AOT_GUEST_LIMIT)
        return NVN_GEOM_COPY_FAIL;
    if (!guest_span((uint32_t)source_start, (uint32_t)bytes, MHGU_AOT_PERM_R))
        return NVN_GEOM_COPY_FAIL;
    geom_at = ctx->builder->geom_used;
    if (!sub_reserve_geom_locked(ctx->builder, (uint32_t)bytes)) return NVN_GEOM_COPY_FAIL;
    rr = mhgu_aot_read((uint32_t)source_start, (uint32_t)bytes, ctx->builder->geom + geom_at);
    if (rr.status != MHGU_AOT_OK || rr.bytes_completed != (uint32_t)bytes)
        return NVN_GEOM_COPY_FAIL;
    ctx->builder->geom_used += (uint32_t)bytes;
    d->geom_offset = geom_at;
    d->geom_bytes = (uint32_t)bytes;
    d->geom_source_start = source_start;
    d->geom_stride = (uint32_t)stride;
    d->geom_off = (uint32_t)offset;
    d->geom_count = count;
    d->geom_first = first;
    d->geom_format = format;
    d->geom_mode = mode;
    d->geom_owned = 1u;
    return NVN_GEOM_COPY_OK;
}

static bool decode_draw(NvnDecodeCtx *ctx, bool indexed, const NvnCmdRec *rec) {
    NvnSubDraw d;
    mhgu_nvn_scene_vertex_state v;
    uint64_t index_address = indexed ? rec->x[3] : 0u;
    uint32_t index_type = indexed ? (uint32_t)rec->x[1] : 0u;
    uint32_t texn = 0u, ordinal = 0u;

    memset(&d, 0, sizeof d);
    memset(&v, 0, sizeof v);
    d.summary.mode = (uint32_t)rec->x[0];
    d.summary.count = (uint32_t)rec->x[2];
    d.summary.first = indexed ? 0u : (uint32_t)rec->x[1];
    d.summary.ib_format = index_type;
    d.summary.ib_addr = indexed ? (uint32_t)index_address : 0u;
    d.summary.vb_addr = (uint32_t)ctx->state->vb[0].address;
    d.summary.streams = ctx->state->streams;
    v.mode = d.summary.mode;
    v.count = d.summary.count;
    v.first = d.summary.first;
    v.indexed = indexed ? 1u : 0u;
    v.index_type = index_type;
    v.index_count = indexed ? d.summary.count : 0u;
    v.index_address = index_address;
    v.index_resolved = vertex_index_span_resolved(index_address, index_type, v.index_count) ? 1u : 0u;
    v.attrib_count = ctx->state->attribs;
    memcpy(v.attrib, ctx->state->attrib, sizeof v.attrib);
    v.stream_count = ctx->state->stream_count;
    memcpy(v.stream, ctx->state->stream, sizeof v.stream);
    v.vb_count = ctx->state->streams;
    memcpy(v.vb, ctx->state->vb, sizeof v.vb);
    for (uint32_t stage = 0; stage < NVN_TEX_STAGES; stage++) {
        for (uint32_t slot = 0; slot < NVN_TEX_SLOTS; slot++) {
            uint64_t handle = ctx->state->tex[stage][slot];
            NvnTextureBinding b;
            NvnSubSampledBinding *binding;
            mhgu_nvn_scene_texture *s;
            if (handle == 0u) continue;
            if (texn >= NVN_TEX_BINDINGS) return false;
            memset(&b, 0, sizeof b);
            b.handle = handle;
            tex_binding_resolve_locked(ctx->state->pool_handle, ctx->state->pool_guest,
                                       ctx->state->pool_id, handle, &b);
            binding = &g_decode_sampler[texn];
            memset(binding, 0, sizeof *binding);
            if (!sampler_profile_from_handle_locked(ctx, handle, &binding->sampler)) return false;
            if (binding->sampler.handle != handle) return false;
            s = &g_decode_tex[texn++];
            memset(s, 0, sizeof *s);
            s->handle = handle;
            s->texture_tex = b.texture_tex;
            s->texture_guest = b.texture_guest;
            s->texture_live_id = b.texture_live_id;
            s->view_guest = b.view_guest;
            s->texture_va = b.texture_va;
            s->stage = (uint8_t)stage;
            s->index = (uint8_t)slot;
            s->resolved = b.resolved;
            s->view_unapplied = b.view_unapplied;
            if (!b.resolved) return false;
            {
                NvnTexture *lt = tex_of(b.texture_tex);
                if (lt == NULL || !lt->used || lt->guest != b.texture_guest) return false;
                s->texture_epoch = lt->id;
                s->payload_valid = lt->payload_valid && !lt->payload_write_active;
                s->upload_revision = s->payload_valid ? lt->upload_revision : 0u;
                memcpy(binding->layout.swizzle, lt->swizzle, sizeof binding->layout.swizzle);
                binding->layout.depth_stencil_mode = lt->depth_stencil_mode;
            }
        }
    }
    d.vertex = v;
    state_snapshot(ctx->state, &d.state);
    d.source_handle = ctx->top_handle;
    d.source_index = ctx->top_index;
    {
        NvnGeomCopyResult geom = decode_draw_geometry_locked(ctx, indexed, rec, &d);
        if (geom == NVN_GEOM_COPY_FAIL) return false;
    }
    ordinal = ctx->builder->draw_count;
    if (!sub_append_draw_locked(ctx->builder, &d, g_decode_tex, g_decode_sampler, texn)) return false;
    return decode_draw_action(ctx, ordinal);
}

static bool decode_exec(NvnDecodeCtx *ctx, uint64_t list, uint32_t depth) {
    uint64_t p = list;
    for (;;) {
        NvnCmdRec rec;
        uint64_t next;
        if (p == 0u || p > (uint64_t)UINT32_MAX) return false;
        if (ctx->records >= MHGU_NVN_SCENE_SUBMISSION_MAX_RECORDS) return false;
        if (mhgu_aot_read((uint32_t)p, NVN_CMD_HEADER, &rec).status != MHGU_AOT_OK) return false;
        if (rec.size < NVN_CMD_HEADER || (rec.size & 7u) != 0u) return false;
        if (!guest_span((uint32_t)p, rec.size, MHGU_AOT_PERM_R)) return false;
        next = p + rec.size;
        if (next < p || next > (uint64_t)UINT32_MAX) return false;
        ctx->records++;
        ctx->record_address = (uint32_t)p;
        ctx->record_depth = depth;
        switch (rec.op) {
        case CMD_END:
            if (rec.size != NVN_CMD_HEADER) return false;
            return true;
        case CMD_JUMP:
            if (rec.size != NVN_CMD_HEADER || rec.x[0] == 0u || rec.x[0] > (uint64_t)UINT32_MAX) return false;
            p = rec.x[0];
            continue;
        case CMD_CALL: {
            uint64_t n = rec.x[0];
            if (depth >= MHGU_NVN_SCENE_SUBMISSION_CALL_DEPTH) return false;
            if (n > (UINT32_MAX - NVN_CMD_HEADER) / 8u) return false;
            if (rec.size != NVN_CMD_HEADER + n * 8u) return false;
            for (uint64_t i = 0; i < n; i++) {
                uint64_t h;
                if (!decode_read_u64((uint32_t)(p + NVN_CMD_HEADER + i * 8u), &h)) return false;
                if (h == 0u || !decode_exec(ctx, h, depth + 1u)) return false;
            }
            break;
        }
        case CMD_BARRIER:
            if (rec.size != NVN_CMD_HEADER) return false;
            break;
        case CMD_BIND_BLEND: {
            uint8_t b[8];
            if (rec.size != NVN_CMD_HEADER + 8u ||
                mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, 8u, b).status != MHGU_AOT_OK)
                return false;
            if (b[0] >= 8u) return false;
            memcpy(ctx->state->blend_state[b[0]], b, sizeof b);
            ctx->state->state_valid_mask |= MHGU_NVN_SCENE_STATE_BLEND_TARGET(b[0]);
            break;
        }
        case CMD_BIND_CHANNEL_MASK: {
            uint32_t mask;
            if (rec.size != NVN_CMD_HEADER + ((4u + 7u) & ~7u) ||
                mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, 4u, &mask).status != MHGU_AOT_OK)
                return false;
            ctx->state->channel_mask = mask;
            ctx->state->state_valid_mask |= MHGU_NVN_SCENE_STATE_CHANNEL_MASK;
            break;
        }
        case CMD_BIND_COLOR: {
            uint8_t c[4];
            if (rec.size != NVN_CMD_HEADER + ((4u + 7u) & ~7u) ||
                mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, 4u, c).status != MHGU_AOT_OK)
                return false;
            memcpy(ctx->state->color_state, c, sizeof c);
            ctx->state->state_valid_mask |= MHGU_NVN_SCENE_STATE_COLOR;
            break;
        }
        case CMD_BIND_DEPTH_STENCIL: {
            uint8_t d[8];
            if (rec.size != NVN_CMD_HEADER + 8u ||
                mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, 8u, d).status != MHGU_AOT_OK)
                return false;
            memcpy(ctx->state->depth_stencil_state, d, sizeof d);
            ctx->state->state_valid_mask |= MHGU_NVN_SCENE_STATE_DEPTH_STENCIL;
            break;
        }
        case CMD_BIND_MULTISAMPLE: {
            uint8_t m[24];
            if (rec.size != NVN_CMD_HEADER + 24u ||
                mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, 24u, m).status != MHGU_AOT_OK)
                return false;
            memcpy(ctx->state->multisample_state, m, sizeof m);
            ctx->state->state_valid_mask |= MHGU_NVN_SCENE_STATE_MULTISAMPLE;
            break;
        }
        case CMD_BIND_POLYGON: {
            uint8_t p[4];
            if (rec.size != NVN_CMD_HEADER + ((4u + 7u) & ~7u) ||
                mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, 4u, p).status != MHGU_AOT_OK)
                return false;
            memcpy(ctx->state->polygon_state, p, sizeof p);
            ctx->state->state_valid_mask |= MHGU_NVN_SCENE_STATE_POLYGON;
            break;
        }
        case CMD_SET_DEPTH_RANGES: {
            uint64_t first64 = rec.x[0], n64 = rec.x[1];
            uint32_t first, n;
            float dr[16][2];
            if (first64 > 16u || n64 > 16u) return false;
            if (first64 + n64 > 16u) return false;
            first = (uint32_t)first64;
            n = (uint32_t)n64;
            if (rec.size != NVN_CMD_HEADER + (uint64_t)n * 8u) return false;
            if (n == 0u) break;
            if (mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, n * 8u, dr).status != MHGU_AOT_OK)
                return false;
            memcpy(&ctx->state->depth_range[first][0], dr, (size_t)n * 8u);
            ctx->state->depth_range_set_mask |= ((1u << n) - 1u) << first;
            if (first == 0u) ctx->state->state_valid_mask |= MHGU_NVN_SCENE_STATE_DEPTH_RANGE0;
            break;
        }
        case CMD_BIND_PROGRAM: {
            uint32_t program = (uint32_t)rec.x[0], mask = (uint32_t)rec.x[1];
            uint32_t handle = (uint32_t)rec.x[2];
            uint64_t id = rec.x[3];
            if (rec.size != NVN_CMD_HEADER || (mask & ~((1u << NVN_PROG_STAGES) - 1u)) != 0u) return false;
            if (mask == 0u) break;  // baseline BindProgram with no named stage changes nothing
            if (program == 0u) {
                if (handle != 0u || id != 0u) return false;
            } else {
                NvnProgram *p;
                if (handle == 0u || id == 0u) return false;
                p = prog_of(handle);
                if (p == NULL || !p->used || p->guest != program || p->id != id) return false;
            }
            // Apply exactly the stages the guest named.  A zero program clears those stages alone; it never
            // falls back to another stage or to a latest program.  No source_epoch is checked here.
            for (uint32_t stage = 0u; stage < NVN_PROG_STAGES; stage++) {
                if ((mask & (1u << stage)) == 0u) continue;
                ctx->state->program[stage] = program;
                ctx->state->program_mask[stage] = mask;
                ctx->state->program_handle[stage] = program ? handle : 0u;
                ctx->state->program_id[stage] = program ? id : 0u;
            }
            break;
        }
        case CMD_SET_TEXTURE_POOL: {
            uint32_t pool_guest = (uint32_t)rec.x[0];
            if (rec.size != NVN_CMD_HEADER) return false;
            ctx->state->pool_guest = pool_guest;
            ctx->state->pool_handle = 0u;
            ctx->state->pool_id = 0u;
            if (pool_guest != 0u) {
                uint32_t handle;
                NvnTexPool *tp;
                if (!guest_u32(pool_guest, &handle)) return false;
                tp = texpool_of(handle);
                ctx->state->pool_handle = handle;
                if (tp != NULL && tp->used && tp->guest == pool_guest) ctx->state->pool_id = tp->id;
            }
            break;
        }
        case CMD_SET_SAMPLER_POOL: {
            uint32_t pool_guest = (uint32_t)rec.x[0], handle = (uint32_t)rec.x[1];
            uint64_t id = rec.x[2], generation = rec.x[3];
            if (rec.size != NVN_CMD_HEADER) return false;
            ctx->state->sampler_pool_guest = pool_guest;
            ctx->state->sampler_pool_handle = 0u;
            ctx->state->sampler_pool_id = 0u;
            ctx->state->sampler_pool_generation = 0u;
            if (pool_guest != 0u) {
                NvnSamplerPool *sp = samplerpool_of(handle);
                if (sp != NULL && sp->used && sp->guest == pool_guest && sp->id == id &&
                    sp->generation == generation) {
                    ctx->state->sampler_pool_handle = handle;
                    ctx->state->sampler_pool_id = id;
                    ctx->state->sampler_pool_generation = generation;
                }
            }
            break;
        }
        case CMD_SET_RENDER_TARGETS: {
            NvnRtRec rt;
            if (rec.size != NVN_CMD_HEADER + (uint64_t)sizeof rt) return false;
            if (mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, (uint32_t)sizeof rt, &rt).status != MHGU_AOT_OK)
                return false;
            if (rt.magic != NVN_RT_REC_MAGIC || rt.n > NVN_RT_COLORS || (uint32_t)rec.x[0] != rt.n)
                return false;
            for (uint32_t i = 0u; i < 7u; i++)
                if (rt.reserved[i] != 0u) return false;
            for (uint32_t i = 0u; i < NVN_RT_COLORS; i++)
                ctx->state->rt_color[i] = i < rt.n ? rt.color[i] : 0u;
            ctx->state->rt_depth = rt.depth;
            ctx->state->rt_n = rt.n;
            break;
        }
        case CMD_BIND_TEXTURES: {
            uint32_t stage = (uint32_t)rec.x[0], first = (uint32_t)rec.x[1], n = (uint32_t)rec.x[2];
            if (stage >= NVN_TEX_STAGES || n > NVN_TEX_SLOTS || first > NVN_TEX_SLOTS - n) return false;
            if (rec.size != NVN_CMD_HEADER + (uint64_t)n * 8u) return false;
            for (uint32_t i = 0; i < n; i++) {
                uint64_t h;
                if (!decode_read_u64((uint32_t)(p + NVN_CMD_HEADER + i * 8u), &h)) return false;
                ctx->state->tex[stage][first + i] = h;
            }
            break;
        }
        case CMD_BIND_VERTEX_BUFFERS: {
            uint32_t first = (uint32_t)rec.x[0], n = (uint32_t)rec.x[1];
            uint64_t raw[2u * NVN_MAX_VSTREAMS];
            if (n > NVN_MAX_VSTREAMS || first > NVN_MAX_VSTREAMS - n) return false;
            if (rec.size != NVN_CMD_HEADER + (uint64_t)n * 16u) return false;
            if (n != 0u && mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, n * 16u, raw).status != MHGU_AOT_OK)
                return false;
            for (uint32_t i = 0; i < n; i++) {
                mhgu_nvn_scene_vertex_buffer *vb = &ctx->state->vb[first + i];
                vb->address = raw[2u * i];
                vb->size = raw[2u * i + 1u];
                vb->resolved = vertex_span_resolved(vb->address, vb->size) ? 1u : 0u;
                vb->reserved = 0u;
            }
            if (n != 0u && first + n > ctx->state->streams) ctx->state->streams = first + n;
            break;
        }
        case CMD_BIND_UNIFORM_BUFFERS: {
            uint32_t stage = (uint32_t)rec.x[0], first = (uint32_t)rec.x[1], n = (uint32_t)rec.x[2];
            uint64_t raw[2u * NVN_UBO_SLOTS];
            if (stage >= NVN_UBO_STAGES || first > NVN_UBO_SLOTS || n > NVN_UBO_SLOTS - first) return false;
            if (rec.size != NVN_CMD_HEADER + (uint64_t)n * 16u) return false;
            if (n != 0u && mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, n * 16u, raw).status != MHGU_AOT_OK)
                return false;
            for (uint32_t i = 0u; i < n; i++) {
                ctx->state->ubuf[stage][first + i].address = raw[2u * i];
                ctx->state->ubuf[stage][first + i].size = raw[2u * i + 1u];
            }
            break;
        }
        case CMD_BIND_VERTEX_ATTRIB: {
            uint32_t n = (uint32_t)rec.x[0];
            uint32_t expected;
            if (n > NVN_MAX_VSTREAMS) return false;
            expected = NVN_CMD_HEADER + ((n * 4u + 7u) & ~7u);
            if (rec.size != expected) return false;
            if (n != 0u && mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, n * 4u, ctx->state->attrib).status !=
                               MHGU_AOT_OK)
                return false;
            for (uint32_t i = n; i < NVN_MAX_VSTREAMS; i++) ctx->state->attrib[i] = 0u;
            ctx->state->attribs = n;
            break;
        }
        case CMD_BIND_VERTEX_STREAM: {
            uint32_t n = (uint32_t)rec.x[0];
            if (n > NVN_MAX_VSTREAMS || rec.size != NVN_CMD_HEADER + (uint64_t)n * 8u) return false;
            if (n != 0u && mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, n * 8u, ctx->state->stream).status !=
                               MHGU_AOT_OK)
                return false;
            for (uint32_t i = n; i < NVN_MAX_VSTREAMS; i++) {
                ctx->state->stream[i].stride = 0u;
                ctx->state->stream[i].divisor = 0u;
            }
            ctx->state->stream_count = n;
            break;
        }
        case CMD_SET_VIEWPORTS: {
            uint32_t first = (uint32_t)rec.x[0], n = (uint32_t)rec.x[1];
            if (n > 16u || first > 16u - n) return false;
            if (rec.size != NVN_CMD_HEADER + (uint64_t)n * 16u) return false;
            if (n != 0u) {
                if (mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, n * 16u,
                                  &ctx->state->viewport[first][0]).status != MHGU_AOT_OK)
                    return false;
                ctx->state->viewport_set_mask |= ((1u << n) - 1u) << first;
            }
            break;
        }
        case CMD_SET_SCISSORS: {
            uint32_t first = (uint32_t)rec.x[0], n = (uint32_t)rec.x[1];
            if (n > 16u || first > 16u - n) return false;
            if (rec.size != NVN_CMD_HEADER + (uint64_t)n * 16u) return false;
            if (n != 0u) {
                if (mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, n * 16u,
                                  &ctx->state->scissor[first][0]).status != MHGU_AOT_OK)
                    return false;
                ctx->state->scissor_set_mask |= ((1u << n) - 1u) << first;
            }
            break;
        }
        case CMD_CLEAR_COLOR: {
            uint32_t index = (uint32_t)rec.x[0], mask = (uint32_t)rec.x[2], mode = (uint32_t)rec.x[5];
            uint32_t color[4];
            if (rec.size != NVN_CMD_HEADER + 16u || index >= NVN_RT_COLORS || mode > 2u) return false;
            if (mhgu_aot_read((uint32_t)p + NVN_CMD_HEADER, 16u, color).status != MHGU_AOT_OK) return false;
            if (!decode_clear_action(ctx, NVN_ACTION_CLEAR_COLOR, index, color, mode, mask, 0u, 0u, 0u, 0u))
                return false;
            break;
        }
        case CMD_CLEAR_DEPTH_STENCIL: {
            uint32_t depth_bits = 0u;
            if (rec.size != NVN_CMD_HEADER) return false;
            memcpy(&depth_bits, &rec.f[0], sizeof depth_bits);
            if (!decode_clear_action(ctx, NVN_ACTION_CLEAR_DEPTH_STENCIL, 0u, NULL, 0u, 0u,
                                     (uint32_t)rec.x[0], (uint32_t)rec.x[1], (uint32_t)rec.x[2], depth_bits))
                return false;
            break;
        }
        case CMD_DRAW_ARRAYS:
            // The 28-byte scene summary has no base-instance/instance-count fields.  This port records the
            // non-instanced form only; anything else is unsupported and fails the whole submission.
            if (rec.size != NVN_CMD_HEADER || rec.x[3] != 0u || rec.x[4] != 1u ||
                !decode_draw(ctx, false, &rec))
                return false;
            break;
        case CMD_DRAW_ELEMENTS:
            // Same rule for base vertex / base instance / instance count.
            if (rec.size != NVN_CMD_HEADER || rec.x[4] != 0u || rec.x[5] != 0u || rec.x[6] != 1u ||
                !decode_draw(ctx, true, &rec))
                return false;
            break;
        default:
            return false;  // source-defined but not represented here: the whole submission is INCOMPLETE
        }
        p = next;
    }
}

static void sub_builder_free(NvnSubBuilder *b) {
    free(b->draws);
    free(b->texs);
    free(b->samplers);
    free(b->actions);
    free(b->rts);
    free(b->ubos);
    free(b->ubo_bytes);
    free(b->programs);
    free(b->geom);
    memset(b, 0, sizeof *b);
}

static bool sub_seq_status_locked(uint64_t seq, mhgu_nvn_scene_status *status) {
    uint64_t newest = g_sub_newest, oldest;
    if (newest == 0u) {
        *status = MHGU_NVN_SCENE_NOT_READY;
        return false;
    }
    oldest = newest >= MHGU_NVN_SCENE_SUBMISSION_SLOTS
                 ? newest - (MHGU_NVN_SCENE_SUBMISSION_SLOTS - 1u)
                 : 1u;
    if (seq < oldest) {
        *status = MHGU_NVN_SCENE_OVERWRITTEN;
        return false;
    }
    if (seq > newest) {
        *status = MHGU_NVN_SCENE_NOT_READY;
        return false;
    }
    return true;
}

static NvnSubSlot *sub_slot_locked(uint64_t seq) {
    for (uint32_t i = 0; i < MHGU_NVN_SCENE_SUBMISSION_SLOTS; i++)
        if (g_sub_slots[i].used && g_sub_slots[i].seq == seq) return &g_sub_slots[i];
    return NULL;
}

mhgu_nvn_scene_status mhgu_nvn_scene_decode_submission(uint32_t queue_guest, uint32_t count,
                                                       uint32_t handles_guest,
                                                       uint64_t *submission_seq) {
    NvnSubBuilder b;
    NvnReplayState work;
    NvnDecodeCtx ctx;
    uint64_t *handles = NULL;
    uint8_t *block = NULL;
    uint64_t seq, final_bytes;
    uint32_t i;
    mhgu_nvn_scene_status status = MHGU_NVN_SCENE_INCOMPLETE;

    if (submission_seq == NULL) return MHGU_NVN_SCENE_INVALID;
    *submission_seq = 0u;
    if (count != 0u && handles_guest == 0u) return MHGU_NVN_SCENE_INVALID;
    if (count > MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES / 8u) return MHGU_NVN_SCENE_INCOMPLETE;
    memset(&b, 0, sizeof b);
    pthread_mutex_lock(&g_lock);
    if (count != 0u) {
        b.handle_bytes = count * 8u;
        if (!sub_budget_ok_locked(0u, b.handle_bytes)) goto fail;
        handles = malloc(b.handle_bytes);
        if (handles == NULL) goto fail;
        if (mhgu_aot_read(handles_guest, b.handle_bytes, handles).status != MHGU_AOT_OK) goto fail;
    }
    work = g_replay;
    ctx.state = &work;
    ctx.builder = &b;
    ctx.records = 0u;
    ctx.record_address = 0u;
    ctx.record_depth = 0u;
    for (i = 0; i < count; i++) {
        if (handles[i] == 0u) goto fail;
        ctx.top_handle = handles[i];
        ctx.top_index = i;
        if (!decode_exec(&ctx, handles[i], 0u)) goto fail;
    }
    seq = g_sub_next_seq ? g_sub_next_seq : 1u;
    if (seq == UINT64_MAX) goto fail;
    {
        uint64_t draws_offset, textures_offset, samplers_offset, actions_offset, rts_offset, ubos_offset;
        uint64_t ubo_bytes_offset, programs_offset, geometry_offset, budget_total;
        NvnSubHeader *h;

        if (!sub_align8_u64((uint64_t)sizeof(NvnSubHeader), &draws_offset)) goto fail;
        if (!sub_next_offset(draws_offset, b.draw_used, &textures_offset)) goto fail;
        if (!sub_next_offset(textures_offset, b.tex_used, &samplers_offset)) goto fail;
        if (!sub_next_offset(samplers_offset, b.sampler_used, &actions_offset)) goto fail;
        if (!sub_next_offset(actions_offset, b.action_used, &rts_offset)) goto fail;
        if (!sub_next_offset(rts_offset, b.rt_used, &ubos_offset)) goto fail;
        if (!sub_next_offset(ubos_offset, b.ubo_used, &ubo_bytes_offset)) goto fail;
        if (!sub_next_offset(ubo_bytes_offset, b.ubo_bytes_used, &programs_offset)) goto fail;
        if (!sub_next_offset(programs_offset, b.program_used, &geometry_offset)) goto fail;
        if (!sub_add_u64(geometry_offset, b.geom_used, &final_bytes)) goto fail;
        if (final_bytes > MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES || final_bytes > UINT32_MAX) goto fail;
        if (!sub_add_u64(sub_temp_bytes_locked(&b), final_bytes, &budget_total)) goto fail;
        if (!sub_budget_ok_locked(budget_total, b.handle_bytes)) goto fail;
        block = malloc((size_t)final_bytes);
        if (block == NULL) goto fail;
        memset(block, 0, (size_t)final_bytes);
        h = (NvnSubHeader *)block;
        h->info.seq = seq;
        h->info.guest_handles = count ? handles_guest : 0u;
        h->info.retained_bytes = final_bytes;
        h->info.queue_guest = queue_guest;
        h->info.handle_count = count;
        h->info.draw_count = b.draw_count;
        h->info.record_count = ctx.records;
        h->info.texture_count = b.tex_count;
        h->info.complete = 1u;
        // g_lock is held for the whole decode, so this is one consistent snapshot of the two process-lifetime
        // raw words.  Both are known (source static initial 0 plus every later Set), hence valid_mask 3.
        h->device.queue_guest = queue_guest;
        h->device.window_origin_mode = g_window_origin_mode;
        h->device.depth_mode = g_depth_mode;
        h->device.valid_mask = 3u;
        h->draws_offset = (uint32_t)draws_offset;
        h->textures_offset = (uint32_t)textures_offset;
        h->samplers_offset = (uint32_t)samplers_offset;
        h->actions_offset = (uint32_t)actions_offset;
        h->actions_count = b.action_count;
        h->rts_offset = (uint32_t)rts_offset;
        h->rt_count = b.rt_count;
        h->ubos_offset = (uint32_t)ubos_offset;
        h->ubo_count = b.ubo_count;
        h->ubo_bytes_offset = (uint32_t)ubo_bytes_offset;
        h->programs_offset = (uint32_t)programs_offset;
        h->programs_count = b.program_count;
        h->sampler_count = b.sampler_count;
        h->geometry_offset = (uint32_t)geometry_offset;
        h->geometry_size = b.geom_used;
        h->reserved0 = 0u;
        if (b.draw_used != 0u) memcpy(block + draws_offset, b.draws, b.draw_used);
        if (b.tex_used != 0u) memcpy(block + textures_offset, b.texs, b.tex_used);
        if (b.sampler_used != 0u) memcpy(block + samplers_offset, b.samplers, b.sampler_used);
        if (b.action_used != 0u) memcpy(block + actions_offset, b.actions, b.action_used);
        if (b.rt_used != 0u) memcpy(block + rts_offset, b.rts, b.rt_used);
        if (b.ubo_used != 0u) memcpy(block + ubos_offset, b.ubos, b.ubo_used);
        if (b.ubo_bytes_used != 0u) memcpy(block + ubo_bytes_offset, b.ubo_bytes, b.ubo_bytes_used);
        if (b.program_used != 0u) memcpy(block + programs_offset, b.programs, b.program_used);
        if (b.geom_used != 0u) memcpy(block + geometry_offset, b.geom, b.geom_used);
    }
    {
        uint32_t slot = (uint32_t)((seq - 1u) % MHGU_NVN_SCENE_SUBMISSION_SLOTS);
        NvnSubSlot *s = &g_sub_slots[slot];
        if (s->used) {
            if (g_sub_retained_bytes >= s->bytes)
                g_sub_retained_bytes -= s->bytes;
            else
                g_sub_retained_bytes = 0u;
            free(s->block);
            s->used = false;
            s->seq = 0u;
            s->block = NULL;
            s->bytes = 0u;
        }
        s->used = true;
        s->seq = seq;
        s->block = block;
        s->bytes = final_bytes;
        g_sub_retained_bytes += final_bytes;
        g_sub_newest = seq;
        g_sub_next_seq = seq + 1u;
        *submission_seq = seq;
    }
    g_replay = work;
    free(handles);
    sub_builder_free(&b);
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;

fail:
    free(block);
    free(handles);
    sub_builder_free(&b);
    pthread_mutex_unlock(&g_lock);
    *submission_seq = 0u;
    return status;
}

mhgu_nvn_scene_status mhgu_nvn_scene_get_submission_bounds(mhgu_nvn_scene_submission_bounds *out) {
    uint64_t newest, oldest;
    uint32_t count;
    if (out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    newest = g_sub_newest;
    if (newest == 0u) {
        oldest = 0u;
        count = 0u;
    } else {
        count = newest >= MHGU_NVN_SCENE_SUBMISSION_SLOTS ? MHGU_NVN_SCENE_SUBMISSION_SLOTS : (uint32_t)newest;
        oldest = newest - (count - 1u);
    }
    pthread_mutex_unlock(&g_lock);
    out->has_submissions = newest != 0u;
    out->oldest_seq = oldest;
    out->newest_seq = newest;
    out->submission_count = count;
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_info(uint64_t submission_seq,
                                                          mhgu_nvn_scene_submission_info *out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    if (out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    *out = ((NvnSubHeader *)s->block)->info;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_draw(
    uint64_t submission_seq, uint32_t draw_ordinal, mhgu_nvn_scene_draw *summary_out,
    mhgu_nvn_scene_vertex_state *vertex_out, mhgu_nvn_scene_texture *textures_out, uint32_t capacity,
    uint32_t *required_out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubDraw *d;
    if (required_out == NULL) return MHGU_NVN_SCENE_INVALID;
    *required_out = 0u;
    if (summary_out == NULL || vertex_out == NULL || (capacity != 0u && textures_out == NULL))
        return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (draw_ordinal >= h->info.draw_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    d = (NvnSubDraw *)(s->block + h->draws_offset) + draw_ordinal;
    *required_out = d->tex_count;
    if (capacity < d->tex_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_CAPACITY;
    }
    *summary_out = d->summary;
    *vertex_out = d->vertex;
    if (d->tex_count != 0u)
        memcpy(textures_out,
               s->block + h->textures_offset + (size_t)d->tex_first * sizeof(mhgu_nvn_scene_texture),
               (size_t)d->tex_count * sizeof(mhgu_nvn_scene_texture));
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_draw_state(
    uint64_t submission_seq, uint32_t draw_ordinal, mhgu_nvn_scene_draw_state *out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubDraw *d;
    uint64_t draw_bytes;

    if (out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    draw_bytes = (uint64_t)h->info.draw_count * sizeof(NvnSubDraw);
    if (draw_ordinal >= h->info.draw_count || h->draws_offset > s->bytes ||
        draw_bytes > s->bytes - h->draws_offset) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    d = (NvnSubDraw *)(s->block + h->draws_offset) + draw_ordinal;
    *out = d->state;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_draw_source(uint64_t submission_seq,
                                                                 uint32_t draw_ordinal,
                                                                 uint64_t *handle_out,
                                                                 uint32_t *index_out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubDraw *d;
    if (handle_out == NULL || index_out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (draw_ordinal >= h->info.draw_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    d = (NvnSubDraw *)(s->block + h->draws_offset) + draw_ordinal;
    *handle_out = d->source_handle;
    *index_out = d->source_index;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

// ---- ordered scene actions and frozen pipeline snapshots ------------------------------------------------
// The action array is the order the decoder executed Draw/ClearColor/ClearDepthStencil records.  The fixed
// action record carries the execution-time program refs/masks, viewport/scissor 0 and source origin; render
// targets and active uniform ranges are compact non-NULL/active arrays referenced by index.  Every read is
// made under g_lock from the immutable published block; only plain copies leave this file.
static bool sub_offset_in_block(uint64_t block_bytes, uint32_t offset, uint64_t need) {
    return (uint64_t)offset <= block_bytes && need <= block_bytes - (uint64_t)offset;
}

// Reads the 16-byte device-state snapshot of one published submission.  The sequence/slot stamp, published
// block size and the producer's own valid_mask are checked under the same lock as the copy; no live global is
// read here and the old 56-byte info record is not touched.
mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_device_state(
    uint64_t submission_seq, mhgu_nvn_scene_submission_device_state *out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;

    if (out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL || !sub_offset_in_block(s->bytes, 0u, (uint64_t)sizeof(NvnSubHeader))) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (h->info.seq != submission_seq || h->device.queue_guest != h->info.queue_guest ||
        h->device.valid_mask != 3u) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    *out = h->device;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

static bool sub_action_layout_ok_locked(const NvnSubSlot *s, const NvnSubHeader *h,
                                        const NvnSubAction *a) {
    uint64_t bytes = s->bytes;

    if (!sub_offset_in_block(bytes, h->draws_offset, (uint64_t)h->info.draw_count * sizeof(NvnSubDraw)))
        return false;
    if (!sub_offset_in_block(bytes, h->geometry_offset, (uint64_t)h->geometry_size))
        return false;
    if (!sub_offset_in_block(bytes, h->textures_offset,
                             (uint64_t)h->info.texture_count * sizeof(mhgu_nvn_scene_texture)))
        return false;
    if (h->sampler_count != h->info.texture_count) return false;
    if (!sub_offset_in_block(bytes, h->samplers_offset,
                             (uint64_t)h->sampler_count * sizeof(NvnSubSampledBinding)))
        return false;
    if (!sub_offset_in_block(bytes, h->actions_offset,
                             (uint64_t)h->actions_count * sizeof(NvnSubAction)))
        return false;
    if (!sub_offset_in_block(bytes, h->rts_offset,
                             (uint64_t)h->rt_count * sizeof(mhgu_nvn_scene_render_target)))
        return false;
    if (!sub_offset_in_block(bytes, h->ubos_offset, (uint64_t)h->ubo_count * sizeof(NvnSubUniform)))
        return false;
    if (!sub_offset_in_block(bytes, h->programs_offset,
                             (uint64_t)h->programs_count * sizeof(mhgu_nvn_scene_program_stage)))
        return false;
    if (h->ubo_bytes_offset > bytes) return false;
    if (a->pub.kind > NVN_ACTION_CLEAR_DEPTH_STENCIL) return false;
    if (a->pub.kind == NVN_ACTION_DRAW && a->pub.draw_ordinal >= h->info.draw_count) return false;
    if (a->pub.target_count > h->rt_count || a->rt_first > h->rt_count - a->pub.target_count) return false;
    if (a->pub.uniform_count > h->ubo_count ||
        a->ubo_first > h->ubo_count - a->pub.uniform_count)
        return false;
    if (a->program_first > h->programs_count ||
        a->program_count > h->programs_count - a->program_first)
        return false;
    if (a->program_count != 0u && a->pub.kind != NVN_ACTION_DRAW) return false;
    return true;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_draw_geometry(
    uint64_t submission_seq, uint32_t draw_ordinal, mhgu_nvn_scene_draw_geometry_info *info_out,
    void *dst, uint64_t capacity, uint64_t *required_out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubDraw *d;
    mhgu_nvn_scene_draw_geometry_info info;
    uint64_t source_end, expected, tail;
    const uint8_t *geom;

    if (info_out == NULL || required_out == NULL) return MHGU_NVN_SCENE_INVALID;
    *required_out = 0u;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (draw_ordinal >= h->info.draw_count ||
        !sub_offset_in_block(s->bytes, h->draws_offset,
                             (uint64_t)h->info.draw_count * sizeof(NvnSubDraw)) ||
        !sub_offset_in_block(s->bytes, h->geometry_offset, h->geometry_size)) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    d = (NvnSubDraw *)(s->block + h->draws_offset) + draw_ordinal;
    if (d->geom_owned == 0u) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_UNSUPPORTED;
    }
    if (d->geom_owned != 1u || d->geom_count == 0u || d->geom_count > 65535u ||
        d->geom_stride == 0u || d->geom_stride > 65535u || d->geom_off > 65535u ||
        d->geom_stride < (uint64_t)d->geom_off + 16u || d->geom_format != 0x2Eu ||
        (d->geom_mode != 4u && d->geom_mode != 5u) ||
        d->geom_offset > h->geometry_size ||
        d->geom_bytes > h->geometry_size - d->geom_offset ||
        d->geom_bytes == 0u || d->geom_bytes > MHGU_NVN_SCENE_SUBMISSION_MAX_BYTES ||
        d->geom_source_start == 0u || d->geom_source_start > UINT32_MAX) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    if (!decode_geom_u64_mul((uint64_t)(d->geom_count - 1u), (uint64_t)d->geom_stride, &tail) ||
        !decode_geom_u64_add(tail, (uint64_t)d->geom_off + 16u, &expected) ||
        expected != d->geom_bytes ||
        !decode_geom_u64_add(d->geom_source_start, d->geom_bytes, &source_end) ||
        source_end > MHGU_AOT_GUEST_LIMIT) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    *required_out = d->geom_bytes;
    if (capacity < d->geom_bytes) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_CAPACITY;
    }
    if (dst == NULL) {
        *required_out = 0u;
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    info.source_start = d->geom_source_start;
    info.bytes = d->geom_bytes;
    info.stride = d->geom_stride;
    info.offset = d->geom_off;
    info.count = d->geom_count;
    info.first = d->geom_first;
    info.format = d->geom_format;
    info.mode = d->geom_mode;
    info.owned = d->geom_owned;
    info.reserved = 0u;
    geom = s->block + h->geometry_offset + d->geom_offset;
    memcpy(dst, geom, (size_t)d->geom_bytes);
    *info_out = info;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_action_count(uint64_t submission_seq,
                                                                  uint32_t *action_count_out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;

    if (action_count_out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (!sub_offset_in_block(s->bytes, h->actions_offset,
                             (uint64_t)h->actions_count * sizeof(NvnSubAction))) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    *action_count_out = h->actions_count;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_action(
    uint64_t submission_seq, uint32_t action_ordinal, mhgu_nvn_scene_action *out,
    mhgu_nvn_scene_render_target *targets_out, uint32_t capacity, uint32_t *required_out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubAction *a;

    if (out == NULL || required_out == NULL) return MHGU_NVN_SCENE_INVALID;
    *required_out = 0u;
    if (capacity != 0u && targets_out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (action_ordinal >= h->actions_count ||
        !sub_offset_in_block(s->bytes, h->actions_offset,
                             (uint64_t)h->actions_count * sizeof(NvnSubAction))) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    a = (NvnSubAction *)(s->block + h->actions_offset) + action_ordinal;
    if (!sub_action_layout_ok_locked(s, h, a)) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    *required_out = a->pub.target_count;
    if (capacity < a->pub.target_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_CAPACITY;
    }
    if (a->pub.target_count != 0u)
        memcpy(targets_out,
               (const mhgu_nvn_scene_render_target *)(s->block + h->rts_offset) + a->rt_first,
               (size_t)a->pub.target_count * sizeof *targets_out);
    *out = a->pub;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_action_program(
    uint64_t submission_seq, uint32_t action_ordinal, uint32_t stage,
    mhgu_nvn_scene_program_stage *out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubAction *a;

    if (out == NULL || stage >= MHGU_NVN_SCENE_PIPELINE_STAGES) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (action_ordinal >= h->actions_count ||
        !sub_offset_in_block(s->bytes, h->actions_offset,
                             (uint64_t)h->actions_count * sizeof(NvnSubAction))) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    a = (NvnSubAction *)(s->block + h->actions_offset) + action_ordinal;
    if (!sub_action_layout_ok_locked(s, h, a)) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    if (a->pub.kind != NVN_ACTION_DRAW) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_UNSUPPORTED;
    }
    for (uint32_t i = 0u; i < a->program_count; i++) {
        const mhgu_nvn_scene_program_stage *p =
            (const mhgu_nvn_scene_program_stage *)(s->block + h->programs_offset) + a->program_first + i;
        if (p->stage == stage) {
            *out = *p;
            pthread_mutex_unlock(&g_lock);
            return MHGU_NVN_SCENE_OK;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_UNSUPPORTED;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_action_uniforms(
    uint64_t submission_seq, uint32_t action_ordinal, mhgu_nvn_scene_uniform *out, uint32_t capacity,
    uint32_t *required_out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubAction *a;

    if (required_out == NULL) return MHGU_NVN_SCENE_INVALID;
    *required_out = 0u;
    if (capacity != 0u && out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (action_ordinal >= h->actions_count ||
        !sub_offset_in_block(s->bytes, h->actions_offset,
                             (uint64_t)h->actions_count * sizeof(NvnSubAction))) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    a = (NvnSubAction *)(s->block + h->actions_offset) + action_ordinal;
    if (!sub_action_layout_ok_locked(s, h, a)) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    *required_out = a->pub.uniform_count;
    if (capacity < a->pub.uniform_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_CAPACITY;
    }
    if (a->pub.uniform_count != 0u) {
        const NvnSubUniform *u = (const NvnSubUniform *)(s->block + h->ubos_offset) + a->ubo_first;
        for (uint32_t i = 0u; i < a->pub.uniform_count; i++) out[i] = u[i].pub;
    }
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_uniform_payload(
    uint64_t submission_seq, uint32_t action_ordinal, uint32_t stage, uint32_t slot,
    void *dst, uint64_t capacity, uint64_t *required_out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubAction *a;
    const NvnSubUniform *u;
    uint64_t base, i;

    if (required_out == NULL) return MHGU_NVN_SCENE_INVALID;
    *required_out = 0u;
    if (stage >= NVN_UBO_STAGES || slot >= NVN_UBO_SLOTS) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (action_ordinal >= h->actions_count ||
        !sub_offset_in_block(s->bytes, h->actions_offset,
                             (uint64_t)h->actions_count * sizeof(NvnSubAction))) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    a = (NvnSubAction *)(s->block + h->actions_offset) + action_ordinal;
    if (!sub_action_layout_ok_locked(s, h, a)) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    u = (const NvnSubUniform *)(s->block + h->ubos_offset) + a->ubo_first;
    for (i = 0u; i < a->pub.uniform_count; i++)
        if (u[i].pub.stage == stage && u[i].pub.slot == slot) break;
    if (i == a->pub.uniform_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_UNSUPPORTED;
    }
    if (u[i].pub.bytes_valid == 0u || u[i].pub.bytes == 0u || u[i].pub.bytes > u[i].pub.size) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    base = (uint64_t)h->ubo_bytes_offset;
    if (u[i].offset > s->bytes || base > s->bytes || u[i].offset > s->bytes - base ||
        u[i].pub.bytes > s->bytes - base - u[i].offset) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    *required_out = u[i].pub.bytes;
    if (capacity < u[i].pub.bytes) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_CAPACITY;
    }
    if (dst == NULL) {
        *required_out = 0u;
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    memcpy(dst, s->block + base + u[i].offset, (size_t)u[i].pub.bytes);
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

// ---- native scene capture API -------------------------------------------------------------------------
// Exported for the future native renderer and declared in nvn_scene.h.  These are the real readers of the
// draw ring, so the ring arrays are live read/write state in a non-LTO whole-archive build; this is not a
// static getter and it relies on no LOG/volatile/used-attribute crutch.  Every reader copies under g_lock and
// never hands out a pointer into the mutable ring.  No blocking wait, timer or thread is introduced.
mhgu_nvn_scene_status mhgu_nvn_scene_get_bounds(mhgu_nvn_scene_bounds *out) {
    uint64_t newest, oldest;
    uint32_t count;

    if (out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    newest = g_draw_seq_newest;
    if (newest == 0u) {
        oldest = 0u;
        count = 0u;
    } else {
        oldest = newest >= (uint64_t)NVN_DRAW_RING ? newest - (uint64_t)(NVN_DRAW_RING - 1u) : 1u;
        count = newest >= (uint64_t)NVN_DRAW_RING ? NVN_DRAW_RING : (uint32_t)newest;
    }
    pthread_mutex_unlock(&g_lock);
    out->has_draws = newest != 0u;
    out->oldest_seq = oldest;
    out->newest_seq = newest;
    out->draw_count = count;
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_draw(uint64_t requested_seq,
                                               mhgu_nvn_scene_draw *summary_out,
                                               mhgu_nvn_scene_texture *textures_out, uint32_t capacity,
                                               uint32_t *required_out) {
    uint64_t newest, oldest, slot;
    uint32_t required, i;
    mhgu_nvn_scene_status status;

    if (required_out == NULL) return MHGU_NVN_SCENE_INVALID;
    *required_out = 0u;
    if (summary_out == NULL || (capacity != 0u && textures_out == NULL))
        return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    newest = g_draw_seq_newest;
    if (newest == 0u) {
        status = MHGU_NVN_SCENE_NOT_READY;
    } else {
        oldest = newest >= (uint64_t)NVN_DRAW_RING ? newest - (uint64_t)(NVN_DRAW_RING - 1u) : 1u;
        if (requested_seq < oldest) {
            status = MHGU_NVN_SCENE_OVERWRITTEN;
        } else if (requested_seq > newest) {
            status = MHGU_NVN_SCENE_NOT_READY;
        } else {
            slot = (requested_seq - 1u) % (uint64_t)NVN_DRAW_RING;
            if (g_draw_seq_ring[slot] != requested_seq) {
                status = MHGU_NVN_SCENE_INVALID;
            } else {
                required = g_draw_tex_count[slot];
                *required_out = required;
                if (capacity < required) {
                    status = MHGU_NVN_SCENE_CAPACITY;
                } else {
                    *summary_out = g_draw_ring[slot];
                    for (i = 0u; i < required; i++) textures_out[i] = g_draw_tex_ring[slot][i];
                    status = MHGU_NVN_SCENE_OK;
                }
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    return status;
}

// Reads the vertex state committed with this sequence.  The slot is selected and its stamp checked under the
// same lock as the producer; no field of *out is touched unless the whole record is copied.
mhgu_nvn_scene_status mhgu_nvn_scene_read_vertex_state(uint64_t requested_seq,
                                                       mhgu_nvn_scene_vertex_state *out) {
    uint64_t newest, oldest, slot;
    mhgu_nvn_scene_status status;

    if (out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    newest = g_draw_seq_newest;
    if (newest == 0u) {
        status = MHGU_NVN_SCENE_NOT_READY;
    } else {
        oldest = newest >= (uint64_t)NVN_DRAW_RING ? newest - (uint64_t)(NVN_DRAW_RING - 1u) : 1u;
        if (requested_seq < oldest) {
            status = MHGU_NVN_SCENE_OVERWRITTEN;
        } else if (requested_seq > newest) {
            status = MHGU_NVN_SCENE_NOT_READY;
        } else {
            slot = (requested_seq - 1u) % (uint64_t)NVN_DRAW_RING;
            if (g_draw_seq_ring[slot] != requested_seq) {
                status = MHGU_NVN_SCENE_INVALID;
            } else {
                *out = g_draw_vertex_ring[slot];
                status = MHGU_NVN_SCENE_OK;
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    return status;
}

// The one validated payload helper both readers use.  It checks this snapshot's epoch/revision against the
// live texture and copies under the caller's g_lock; a newer payload is never substituted.  On CAPACITY only
// required_out is written; on success the full payload and metadata are written together.
static mhgu_nvn_scene_status texture_snapshot_payload_locked(
    const mhgu_nvn_scene_texture *snap, mhgu_nvn_scene_texture_payload_info *info_out, void *dst,
    uint64_t capacity, uint64_t *required_out) {
    NvnTexture *t;
    mhgu_nvn_scene_texture_payload_info info;
    *required_out = 0u;
    if (!snap->resolved || snap->view_unapplied || snap->view_guest != 0u)
        return MHGU_NVN_SCENE_UNSUPPORTED;
    if (!snap->payload_valid || snap->upload_revision == 0u || snap->texture_epoch == 0u)
        return MHGU_NVN_SCENE_STALE_TEXTURE;
    t = tex_of(snap->texture_tex);
    if (t == NULL || !t->used || t->guest != snap->texture_guest || t->id != snap->texture_epoch ||
        !texture_parent_live_locked(t, NULL) || !t->payload_valid || t->payload_write_active ||
        t->upload_revision != snap->upload_revision || t->payload == NULL || t->payload_bytes == 0u)
        return MHGU_NVN_SCENE_STALE_TEXTURE;
    info.format = t->format;
    info.width = t->width;
    info.height = t->height;
    info.row_stride = t->payload_rowstride;
    info.bytes = t->payload_bytes;
    info.texture_epoch = t->id;
    info.upload_revision = t->upload_revision;
    *required_out = t->payload_bytes;
    if (capacity < t->payload_bytes) return MHGU_NVN_SCENE_CAPACITY;
    if (dst == NULL) {
        *required_out = 0u;
        return MHGU_NVN_SCENE_INVALID;
    }
    memcpy(dst, t->payload, (size_t)t->payload_bytes);
    *info_out = info;
    return MHGU_NVN_SCENE_OK;
}

// Reads one captured linear WriteTexels payload.  The snapshot's epoch/revision and the live texture's parent
// lifetime are checked under the same lock as the byte copy; a mismatch is STALE_TEXTURE, never a fallback to
// the newest bytes.  A view-bearing or unresolved binding is UNSUPPORTED.  On CAPACITY only required_out is
// written; on success the full payload and metadata are written together.
mhgu_nvn_scene_status mhgu_nvn_scene_read_texture_payload(
    uint64_t requested_seq, uint32_t texture_index, mhgu_nvn_scene_texture_payload_info *info_out,
    void *dst, uint64_t capacity, uint64_t *required_out) {
    uint64_t newest, oldest, slot;
    mhgu_nvn_scene_status status;
    const mhgu_nvn_scene_texture *snap;

    if (info_out == NULL || required_out == NULL) return MHGU_NVN_SCENE_INVALID;
    *required_out = 0u;
    pthread_mutex_lock(&g_lock);
    newest = g_draw_seq_newest;
    if (newest == 0u) {
        status = MHGU_NVN_SCENE_NOT_READY;
    } else {
        oldest = newest >= (uint64_t)NVN_DRAW_RING ? newest - (uint64_t)(NVN_DRAW_RING - 1u) : 1u;
        if (requested_seq < oldest) {
            status = MHGU_NVN_SCENE_OVERWRITTEN;
        } else if (requested_seq > newest) {
            status = MHGU_NVN_SCENE_NOT_READY;
        } else {
            slot = (requested_seq - 1u) % (uint64_t)NVN_DRAW_RING;
            if (g_draw_seq_ring[slot] != requested_seq || texture_index >= g_draw_tex_count[slot]) {
                status = MHGU_NVN_SCENE_INVALID;
            } else {
                snap = &g_draw_tex_ring[slot][texture_index];
                status = texture_snapshot_payload_locked(snap, info_out, dst, capacity, required_out);
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    return status;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_texture_payload(
    uint64_t submission_seq, uint32_t draw_ordinal, uint32_t texture_ordinal,
    mhgu_nvn_scene_texture_payload_info *info_out, void *dst, uint64_t capacity, uint64_t *required_out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubDraw *d;
    const mhgu_nvn_scene_texture *snap;

    if (info_out == NULL || required_out == NULL) return MHGU_NVN_SCENE_INVALID;
    *required_out = 0u;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (draw_ordinal >= h->info.draw_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    d = (NvnSubDraw *)(s->block + h->draws_offset) + draw_ordinal;
    if (texture_ordinal >= d->tex_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    snap = (const mhgu_nvn_scene_texture *)(s->block + h->textures_offset) + d->tex_first + texture_ordinal;
    status = texture_snapshot_payload_locked(snap, info_out, dst, capacity, required_out);
    pthread_mutex_unlock(&g_lock);
    return status;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_sampler_profile(
    uint64_t submission_seq, uint32_t draw_ordinal, uint32_t texture_ordinal,
    mhgu_nvn_scene_sampler_profile *out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubDraw *d;
    const NvnSubSampledBinding *snap;

    if (out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (draw_ordinal >= h->info.draw_count || h->sampler_count != h->info.texture_count ||
        !sub_offset_in_block(s->bytes, h->samplers_offset,
                             (uint64_t)h->sampler_count * sizeof(NvnSubSampledBinding)) ||
        !sub_offset_in_block(s->bytes, h->draws_offset,
                             (uint64_t)h->info.draw_count * sizeof(NvnSubDraw))) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    d = (NvnSubDraw *)(s->block + h->draws_offset) + draw_ordinal;
    if (d->tex_first > h->info.texture_count ||
        d->tex_count > h->info.texture_count - d->tex_first ||
        texture_ordinal >= d->tex_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    snap = (const NvnSubSampledBinding *)(s->block + h->samplers_offset) +
           d->tex_first + texture_ordinal;
    *out = snap->sampler;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

mhgu_nvn_scene_status mhgu_nvn_scene_read_submission_texture_layout(
    uint64_t submission_seq, uint32_t draw_ordinal, uint32_t texture_ordinal,
    mhgu_nvn_scene_texture_layout *out) {
    mhgu_nvn_scene_status status;
    NvnSubSlot *s;
    NvnSubHeader *h;
    NvnSubDraw *d;
    const NvnSubSampledBinding *snap;
    mhgu_nvn_scene_texture_layout tmp;

    if (out == NULL) return MHGU_NVN_SCENE_INVALID;
    pthread_mutex_lock(&g_lock);
    if (!sub_seq_status_locked(submission_seq, &status)) {
        pthread_mutex_unlock(&g_lock);
        return status;
    }
    s = sub_slot_locked(submission_seq);
    if (s == NULL) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    h = (NvnSubHeader *)s->block;
    if (draw_ordinal >= h->info.draw_count || h->sampler_count != h->info.texture_count ||
        !sub_offset_in_block(s->bytes, h->samplers_offset,
                             (uint64_t)h->sampler_count * sizeof(NvnSubSampledBinding)) ||
        !sub_offset_in_block(s->bytes, h->draws_offset,
                             (uint64_t)h->info.draw_count * sizeof(NvnSubDraw))) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    d = (NvnSubDraw *)(s->block + h->draws_offset) + draw_ordinal;
    if (d->tex_first > h->info.texture_count ||
        d->tex_count > h->info.texture_count - d->tex_first ||
        texture_ordinal >= d->tex_count) {
        pthread_mutex_unlock(&g_lock);
        return MHGU_NVN_SCENE_INVALID;
    }
    snap = (const NvnSubSampledBinding *)(s->block + h->samplers_offset) +
           d->tex_first + texture_ordinal;
    tmp = snap->layout;
    *out = tmp;
    pthread_mutex_unlock(&g_lock);
    return MHGU_NVN_SCENE_OK;
}

// ---- the report -----------------------------------------------------------------------------------------
// Exported and called from nowhere in this slice, on purpose: the task forbids changing another file to call it.
// It prints what was bound, how many calls each family took (most calls first), and how many calls landed on the
// shared unimplemented stub.
void nvn_report(void) {
    uint32_t bound = 0, unbound = 0, i, j;
    uint32_t counts[FAM_COUNT];
    int order[FAM_COUNT];

    pthread_mutex_lock(&g_lock);
    for (i = 0; i < g_procs_n; i++) {
        if (g_procs[i].bound) bound++;
        else unbound++;
    }
    for (i = 0; i < FAM_COUNT; i++) counts[i] = g_family_calls[i];
    pthread_mutex_unlock(&g_lock);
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
    LOG("[nvn] report: %u draw(s) recorded; the ring keeps the last %u, the log printed draw 1 and every 1000th\n",
        (unsigned)counts[FAM_DRAW], (unsigned)NVN_DRAW_RING);
    if (counts[FAM_DRAW] > 0u) {
        uint32_t last = (g_draw_next + NVN_DRAW_RING - 1u) % NVN_DRAW_RING;  // the newest ring entry
        LOG("[nvn] report: last draw: mode %u count %u first %u, index buffer %08x fmt %u, stream 0 %08x, %u "
            "stream(s)\n", (unsigned)g_draw_ring[last].mode, (unsigned)g_draw_ring[last].count,
            (unsigned)g_draw_ring[last].first, (unsigned)g_draw_ring[last].ib_addr,
            (unsigned)g_draw_ring[last].ib_format, (unsigned)g_draw_ring[last].vb_addr,
            (unsigned)g_draw_ring[last].streams);
    }
}
