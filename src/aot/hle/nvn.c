// NVN entry points for the AOT slice: the names the game asks for through nvnBootstrapLoader or
// nvnDeviceGetProcAddress, bound to host functions that keep a real object graph and record what the game
// asked the GPU to do.
//
// WHAT THIS IS.  A device, memory pools, buffers, textures, a window, syncs and command buffers, each with a
// real lifetime: created by its Initialize, identified inside the guest by a handle, released by its Finalize.
// Every call is counted, and the first call of each name is logged with its arguments, so the log states what
// the game asked for rather than what this slice wishes it asked for.
//
// WHAT THIS IS NOT.  There is no NVN renderer here.  No command is encoded, no shader is compiled and no pixel
// is produced; recording is captured host-side (see the command-buffer section).  Everything that needs a GPU
// to exist is reported as missing once and then counted, never dressed up as working.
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
//     sync 64, command buffer 8.  A full table is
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

#include "hle.h"
#include "nvn_scene.h"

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

#define NVN_KIND_DEVICE 1u
#define NVN_KIND_POOL 2u
#define NVN_KIND_BUFFER 3u
#define NVN_KIND_TEXTURE 4u
#define NVN_KIND_WINDOW 5u
#define NVN_KIND_SYNC 6u
#define NVN_KIND_CMDBUF 7u
#define NVN_KIND_TEXPOOL 8u  // descriptor identity: never a GPU address, a host pointer or a descriptor read

#define NVN_MAX_DEVICES 1u     // NVN has exactly one device, so one record, and a second Initialize is a re-init
#define NVN_MAX_POOLS 64u
#define NVN_MAX_BUFFERS 256u
#define NVN_MAX_TEXTURES 1024u  // the game streams textures; 1024 live textures is the bound this build keeps
#define NVN_MAX_WINDOWS 4u
#define NVN_MAX_SYNCS 64u
#define NVN_MAX_CMDBUFS 8u
#define NVN_MAX_TEXPOOLS 16u
#define NVN_MAX_TEXREGS 2048u  // the whole registration table; a full table is a failure, never a fake binding
#define NVN_MAX_VSTREAMS 16u  // NVN's vertex stream bound; a bind past it is refused and logged
#define NVN_MAX_WINDOW_TEX 8u
#define NVN_TEX_STAGES 6u  // reference exec.c:695 tex[6][32]; this is the array's first index, not a stage mask
#define NVN_TEX_SLOTS 32u
#define NVN_TEX_BINDINGS (NVN_TEX_STAGES * NVN_TEX_SLOTS)  // all 192 (stage, slot) bindings, never 16/32-truncated
#define NVN_DRAW_RING 64u  // the last draws kept for the record; the log prints 1 and every 1000th instead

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
    uint32_t pool, pool_guest;  // the memory-pool handle and its guest object identity
    uint64_t pool_id;           // the parent memory pool's host lifetime id at Initialize
    uint32_t offset;
    uint64_t address;
    // Owned linear source copy: transport only, not a CPU colour conversion or a soft-draw surface.  The
    // pointer/bytes pair is the allocation ownership; payload_valid is false while a write is staging and
    // after a failed write, even when the old allocation is retained.  Every field is guarded by g_lock.
    uint8_t *payload;
    uint64_t payload_bytes;      // exact malloc size and the charge against the global payload budget
    uint32_t payload_rowstride;  // width * bytes/block of the captured linear source
    bool payload_valid;
    bool payload_write_active;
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

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    uint32_t num, active, interval, next;
    uint32_t textures[NVN_MAX_WINDOW_TEX];  // the guest texture pointers the builder's array held, verbatim
    int32_t crop[4];
} NvnWindow;

typedef struct {
    bool used;
    uint32_t handle, guest;
    uint64_t id;
    bool signalled;
    uint32_t increments;  // nvnSyncIncrement calls; nothing outside this file ever waits on them
    uint32_t waits;       // nvnSyncWait calls
} NvnSync;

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
    uint64_t cmd_mem;  // guest address of the command memory the game lent us (recorded, never written)
    uint32_t cmd_mem_size;
    uint64_t ctrl_mem;
    uint32_t ctrl_mem_size;
    uint32_t callback, callback_data;  // the out-of-memory callback: recorded, never called (nothing is written)
    bool recording;
    uint32_t program;           // last bound program, as a handle
    // Texture bindings: one authoritative record per (stage, slot), replacing the single last-bound texture.
    // Each record keeps the complete opaque handle plus only the identity its registration could prove.  A zero
    // handle unbinds that slot alone; switching the current pool clears every binding's derived fields but keeps
    // the opaque handles so the full 6x32 state stays independent and inspectable.
    uint32_t texture_pool, texture_pool_guest;  // current pool handle and the guest object it named
    uint64_t texture_pool_id;                   // that pool's host lifetime id when selected
    NvnTextureBinding bindings[NVN_TEX_STAGES][NVN_TEX_SLOTS];
    uint32_t attribs;           // attribute count declared by the last BindVertexAttrib*
    uint64_t vb[NVN_MAX_VSTREAMS];
    uint32_t streams;  // how many vertex stream slots this buffer has bound
    uint32_t ib_addr, ib_format;
    int32_t viewport[4], scissor[4];
    bool viewport_set, scissor_set;
} NvnCmdBuf;

// The renderer-facing draw summary and texture identity are declared once in nvn_scene.h and aliased here, so
// the HLE producer and the native consumer cannot drift into two different layouts.  sizeof(NvnTexSnapshot)
// is 56 bytes on the 32-bit target, and the 64 * 192 * 56 = 688,128-byte ring budget is unchanged.
typedef mhgu_nvn_scene_draw NvnDraw;
typedef mhgu_nvn_scene_texture NvnTexSnapshot;

typedef char nvn_scene_draw_ring_matches[(MHGU_NVN_SCENE_DRAW_RING == NVN_DRAW_RING) ? 1 : -1];
typedef char nvn_scene_texture_capacity_matches[(MHGU_NVN_SCENE_TEXTURES_PER_DRAW == NVN_TEX_BINDINGS) ? 1 : -1];
typedef char nvn_scene_texture_size_matches[(sizeof(mhgu_nvn_scene_texture) == 56u) ? 1 : -1];

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_next_id = 1;  // the monotonically increasing debug id every record gets (1-based)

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
NVN_TABLE(NvnSync, syncs, NVN_MAX_SYNCS, NVN_KIND_SYNC, sync_of, sync_new)
NVN_TABLE(NvnCmdBuf, cmdbufs, NVN_MAX_CMDBUFS, NVN_KIND_CMDBUF, cmd_of, cmd_new)

// Texture-pool identity is kept outside the generic NVN_TABLE macro because Initialize must resolve an
// existing pool by its GUEST identity before taking a free slot: re-initializing the same guest object must
// not leave the old registrations under a second handle.  The lookup below never locks; every caller holds
// g_lock, and so every read and write of this new state is under that one lock.
static NvnTexPool g_texpools[NVN_MAX_TEXPOOLS];
static NvnTexRegistration g_texregs[NVN_MAX_TEXREGS];
static uint32_t g_texreg_refused;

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
static void cmdbuf_resolve_binding_locked(NvnCmdBuf *cb, NvnTextureBinding *b) {
    uint32_t id;
    NvnTexPool *pool;
    NvnTexRegistration *reg;
    NvnTexture *texture;
    NvnPool *descriptor_parent;
    uint64_t start = 0u;

    binding_clear_resolution_locked(b);
    if (b->handle == 0u) return;
    id = (uint32_t)b->handle & NVN_TEX_ID_MASK;
    pool = cb->texture_pool ? texpool_of(cb->texture_pool) : NULL;
    if (pool == NULL || cb->texture_pool_guest == 0u || pool->guest != cb->texture_pool_guest ||
        pool->id != cb->texture_pool_id)
        return;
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
    b->texture_tex = texture->handle;
    b->texture_guest = reg->texture_guest;
    b->texture_live_id = id;
    b->view_guest = reg->view_guest;
    b->texture_va = start;
    b->resolved = true;
    b->view_unapplied = reg->view_present;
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
        for (uint32_t j = 0; j < NVN_MAX_VSTREAMS; j++) cb->vb[j] = 0u;
        cb->streams = 0u;
        cb->ib_addr = 0u;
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
    FAM_DRAW,
    FAM_COUNT
} NvnFamily;

static const char *const g_family_name[FAM_COUNT] = {
    "bind", "device", "memory pool", "buffer", "texture", "window", "sync", "command buffer", "draw",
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

// A call this file could only record in words (the log), never in a field.  Counted under the lock so the report's
// figure is exact.
static void note_log_only(void) {
    pthread_mutex_lock(&g_lock);
    g_log_only++;
    pthread_mutex_unlock(&g_lock);
}

// A GPU address arriving as a 64-bit argument: this guest's addresses are 32-bit, so the high word must be 0.
// When it is not, the value is reported once instead of being silently truncated in the draw record.
static uint32_t gpu_addr(uint64_t addr, const char *what) {
    if (addr != (uint64_t)(uint32_t)addr && spend(&g_repeat, 16u))
        LOG("[nvn] %s: address %016llx has a non-zero high word; this port's GPU addresses are 32-bit guest "
            "addresses, so only the low word is recorded\n", what, (unsigned long long)addr);
    return (uint32_t)addr;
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

// The one shared stub every name without an implementation is bound to.  It learns WHICH name it was called for
// from c->pc: the dispatcher (runtime/dispatch.c) reads the slot at HLE_BASE + 16 * i and tail-calls the handler
// with pc untouched, so the fake address is still this call's identity here.  Logged once per name, out of the
// bounded table above; a fake address that is not one of ours is reported by number, also bounded.
static void nvn_unimplemented(Cpu *c) {
    char name[NVN_NAME_MAX];
    bool log_now = false, known = false;

    if (c->pc >= HLE_BASE)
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

// void nvnDeviceGetInteger(NVNdevice *, NVNdeviceInfo, int *): answered from the fixed driver table above.  The
// `which` value is checked, and an index past the table writes 0 exactly as the reference does; an unknown device
// handle is reported once but still answered, because the constants do not depend on the record.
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

HLE_FUNC("nvnMemoryPoolFinalize", nvn_memory_pool_finalize) {
    uint32_t guest = ARG(0), handle = 0u, pool_handle = 0u, child_guest[NVN_MAX_TEXPOOLS];
    uint32_t child_n = 0u;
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
    if (first)
        LOG("[nvn] nvnMemoryPoolFinalize(%08x): pool %u (debug id %llu) released; %u dependent texture "
            "pool(s) invalidated and every resolved cmdbuffer texture address cleared\n", (unsigned)guest,
            (unsigned)pool_handle, (unsigned long long)pool_id, (unsigned)child_n);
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
    uint64_t address = 0u, pool_id = 0u;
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
    pthread_mutex_lock(&g_lock);
    t = tex_of(texture_handle);
    if (t == NULL || !t->used || t->guest != texture_guest) {
        pthread_mutex_unlock(&g_lock);
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnTextureWriteTexels(%08x): no live texture handle there; no texture touched\n",
                (unsigned)texture_guest);
        RET(0u);
        return;
    }
    if (t->payload_write_active) {
        pthread_mutex_unlock(&g_lock);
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

    if (view_guest != 0u) {
        why = "non-NULL view";
        goto fail;
    }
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
    if (first || spend(&g_tex_write_refused, 8u))
        LOG("[nvn] nvnTextureWriteTexels(%08x, view %08x, region %08x, data %08x): refused (%s); texture %u "
            "(debug id %llu) payload is invalid until a supported write succeeds\n", (unsigned)texture_guest,
            (unsigned)view_guest, (unsigned)region_guest, (unsigned)data_guest, why != NULL ? why : "unknown",
            (unsigned)texture_handle, (unsigned long long)texture_id);
    RET(0u);
}

// ---- window ---------------------------------------------------------------------------------------------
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
    ST32(b, device);
    if (NVN_ONCE()) LOG("[nvn] nvnWindowBuilderSetDevice(%08x, device %08x)\n", (unsigned)b, (unsigned)device);
    RET(0u);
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
    ST32(b + 0x10u, num);
    ST32(b + 0x18u, textures);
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

// NVNboolean nvnWindowInitialize(NVNwindow *, const NVNwindowBuilder *): the texture list is copied out of the
// guest array with LD32, one 32-bit guest pointer per slot, bounded to NVN_MAX_WINDOW_TEX (the reference's bound).
HLE_FUNC("nvnWindowInitialize", nvn_window_initialize) {
    uint32_t guest = ARG(0), builder = ARG(1);
    NvnWindow *w;
    uint32_t i;

    tally(FAM_WINDOW);
    if (guest == 0u || builder == 0u) {
        if (NVN_ONCE()) LOG("[nvn] nvnWindowInitialize(%08x, %08x): null object or builder; answering false\n",
                            (unsigned)guest, (unsigned)builder);
        RET(0u);
        return;
    }
    w = win_new(guest);
    if (w == NULL) {
        if (NVN_ONCE()) LOG("[nvn] nvnWindowInitialize(%08x): all %u window records are in use; answering false\n",
                            (unsigned)guest, (unsigned)NVN_MAX_WINDOWS);
        RET(0u);
        return;
    }
    w->num = LD32(builder + 0x10u);
    if (w->num > NVN_MAX_WINDOW_TEX) w->num = NVN_MAX_WINDOW_TEX;
    w->interval = LD32(builder + 0x20u);
    w->active = LD32(builder + 0x24u) ? LD32(builder + 0x24u) : w->num;
    {
        uint32_t arr = LD32(builder + 0x18u);
        for (i = 0; i < w->num; i++) w->textures[i] = arr ? LD32(arr + 4u * i) : 0u;
    }
    publish(guest, w->handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowInitialize(%08x): window %u (debug id %llu) with %u texture(s), %u active, present "
            "interval %u; nothing is ever scanned out from here\n", (unsigned)guest, (unsigned)w->handle,
            (unsigned long long)w->id, (unsigned)w->num, (unsigned)w->active, (unsigned)w->interval);
    RET(1u);  // NVNboolean true
}

HLE_FUNC("nvnWindowSetNumActiveTextures", nvn_window_set_num_active_textures) {
    uint32_t guest = ARG(0), n = ARG(1);
    NvnWindow *w = guest ? win_of(LD32(guest)) : NULL;

    tally(FAM_WINDOW);
    if (w == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnWindowSetNumActiveTextures(%08x, %u): no live window handle there; nothing changed\n",
                (unsigned)guest, (unsigned)n);
        RET(0u);
        return;
    }
    w->active = n;
    if (NVN_ONCE()) LOG("[nvn] nvnWindowSetNumActiveTextures(%08x, %u)\n", (unsigned)guest, (unsigned)n);
    RET(0u);
}

// NVNwindowAcquireTextureResult nvnWindowAcquireTexture(NVNwindow *, NVNsync *, int *): the reference's own
// behaviour -- the sync the window signals is marked signalled, the slot index goes through the out parameter, the
// slot advances modulo the active count, and 0 is returned (NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS).  That slot
// index IS the number the reference hands the game; there is no other.
HLE_FUNC("nvnWindowAcquireTexture", nvn_window_acquire_texture) {
    uint32_t guest = ARG(0), sync = ARG(1), out = ARG(2);
    NvnWindow *w = guest ? win_of(LD32(guest)) : NULL;
    NvnSync *s = sync ? sync_of(LD32(sync)) : NULL;
    uint32_t adv, slot;

    tally(FAM_WINDOW);
    if (w == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnWindowAcquireTexture(%08x): no live window handle there; answering 0 without an index\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    if (s != NULL) s->signalled = true;
    else if (sync != 0u && spend(&g_bad_handle, 8u))
        LOG("[nvn] nvnWindowAcquireTexture(%08x): sync %08x is not a live sync handle; nothing signalled\n",
            (unsigned)guest, (unsigned)sync);
    adv = w->active ? w->active : 1u;
    slot = w->next;
    if (out == 0u) {
        if (NVN_ONCE())
            LOG("[nvn] nvnWindowAcquireTexture(%08x): null index out parameter; slot %u was not handed over, but "
                "the slot still advanced\n", (unsigned)guest, (unsigned)slot);
    } else {
        ST32(out, slot);
    }
    w->next = (slot + 1u) % adv;
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowAcquireTexture(%08x): slot %u %s, next %u (active %u of %u)\n", (unsigned)guest,
            (unsigned)slot, out ? "handed over" : "not handed over", (unsigned)w->next, (unsigned)w->active,
            (unsigned)w->num);
    if (w->active > w->num && spend(&g_repeat, 16u))
        LOG("[nvn] nvnWindowAcquireTexture: %u active texture(s) but only %u exist on this window\n",
            (unsigned)w->active, (unsigned)w->num);
    RET(0u);  // NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS
}

// void nvnWindowPresentTexture(NVNwindow *, int): not in the reference (it presents through
// nvnQueuePresentTexture -> backend_present).  There is no display path in this file: the renderer submits
// through src/platform/vita/native_gxm, not through here, so the call is recorded and counted and NOTHING is
// claimed to have reached a screen.
HLE_FUNC("nvnWindowPresentTexture", nvn_window_present_texture) {
    uint32_t guest = ARG(0), index = ARG(1);
    NvnWindow *w = guest ? win_of(LD32(guest)) : NULL;

    tally(FAM_WINDOW);
    if (w == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnWindowPresentTexture(%08x, %u): no live window handle there; nothing presented\n",
                (unsigned)guest, (unsigned)index);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowPresentTexture(%08x, slot %u): recorded; this build has no display path, so no frame "
            "reaches a screen from here\n", (unsigned)guest, (unsigned)index);
    // void in NVN, so nobody is supposed to read r0; it is left holding the slot index that was presented (the same
    // number nvnWindowAcquireTexture handed over) instead of a 0 that would say nothing either way.
    RET(index);
}

// void nvnWindowSetCrop(NVNwindow *, int, int, int, int): kept in the window record and nothing else -- a crop is
// applied by the display pipeline, which this build does not have.
HLE_FUNC("nvnWindowSetCrop", nvn_window_set_crop) {
    uint32_t guest = ARG(0);
    NvnWindow *w = guest ? win_of(LD32(guest)) : NULL;

    tally(FAM_WINDOW);
    if (w == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnWindowSetCrop(%08x): no live window handle there; nothing stored\n", (unsigned)guest);
        RET(0u);
        return;
    }
    w->crop[0] = (int32_t)ARG(1);
    w->crop[1] = (int32_t)ARG(2);
    w->crop[2] = (int32_t)ARG(3);
    w->crop[3] = (int32_t)ARG(4);
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowSetCrop(%08x, %d, %d, %d, %d)\n", (unsigned)guest, w->crop[0], w->crop[1], w->crop[2],
            w->crop[3]);
    RET(0u);
}

HLE_FUNC("nvnWindowFinalize", nvn_window_finalize) {
    uint32_t guest = ARG(0);
    NvnWindow *w = guest ? win_of(LD32(guest)) : NULL;

    tally(FAM_WINDOW);
    if (w == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnWindowFinalize(%08x): no live window handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    w->used = false;
    pthread_mutex_unlock(&g_lock);
    ST32(guest, 0u);
    if (NVN_ONCE())
        LOG("[nvn] nvnWindowFinalize(%08x): window %u (debug id %llu) released\n", (unsigned)guest,
            (unsigned)w->handle, (unsigned long long)w->id);
    RET(0u);
}

// ---- sync -----------------------------------------------------------------------------------------------
HLE_FUNC("nvnSyncInitialize", nvn_sync_initialize) {
    uint32_t guest = ARG(0);
    NvnSync *s;

    tally(FAM_SYNC);
    if (guest == 0u) {
        if (NVN_ONCE()) LOG("[nvn] nvnSyncInitialize(NULL): no object to initialize; answering false\n");
        RET(0u);
        return;
    }
    s = sync_new(guest);
    if (s == NULL) {
        if (NVN_ONCE()) LOG("[nvn] nvnSyncInitialize(%08x): all %u sync records are in use; answering false\n",
                            (unsigned)guest, (unsigned)NVN_MAX_SYNCS);
        RET(0u);
        return;
    }
    publish(guest, s->handle);
    if (NVN_ONCE())
        LOG("[nvn] nvnSyncInitialize(%08x): sync %u (debug id %llu), unsignalled; no GPU submission exists to "
            "signal it\n", (unsigned)guest, (unsigned)s->handle, (unsigned long long)s->id);
    RET(1u);  // NVNboolean true
}

HLE_FUNC("nvnSyncFinalize", nvn_sync_finalize) {
    uint32_t guest = ARG(0);
    NvnSync *s = guest ? sync_of(LD32(guest)) : NULL;

    tally(FAM_SYNC);
    if (s == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnSyncFinalize(%08x): no live sync handle there; nothing to release\n", (unsigned)guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    s->used = false;
    pthread_mutex_unlock(&g_lock);
    ST32(guest, 0u);
    if (NVN_ONCE()) LOG("[nvn] nvnSyncFinalize(%08x): sync %u released after %u increment(s)\n", (unsigned)guest,
                        (unsigned)s->handle, (unsigned)s->increments);
    RET(0u);
}

// NVNsyncWaitResult nvnSyncWait(NVNsync *, uint64_t): never blocks, and 0 -- what the reference returns -- says
// the wait was already signalled.  The 64-bit timeout is the second argument, so AAPCS puts it in the even/odd
// pair r2:r3 (r1 is padding); only the log uses it, because nothing here can time out: there is no GPU fence to
// wait for.
HLE_FUNC("nvnSyncWait", nvn_sync_wait) {
    uint32_t guest = ARG(0);
    uint64_t timeout = ((uint64_t)ARG(3) << 32) | ARG(2);
    NvnSync *s = guest ? sync_of(LD32(guest)) : NULL;

    tally(FAM_SYNC);
    if (s == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnSyncWait(%08x): no live sync handle there; answering 0 (already signalled) anyway, since "
                "this call never blocks\n", (unsigned)guest);
        RET(0u);
        return;
    }
    s->waits++;
    if (NVN_ONCE())
        LOG("[nvn] nvnSyncWait(%08x, timeout %llu): answered 0 (already signalled) without waiting; no fence "
            "exists here to wait on\n", (unsigned)guest, (unsigned long long)timeout);
    RET(0u);  // NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED, as the reference answers
}

// void nvnSyncIncrement(NVNsync *): not in the reference (which signals syncs from the queue and from window
// acquire).  Here it marks the record signalled and counts, which is all a sync can mean without a submission.
HLE_FUNC("nvnSyncIncrement", nvn_sync_increment) {
    uint32_t guest = ARG(0);
    NvnSync *s = guest ? sync_of(LD32(guest)) : NULL;

    tally(FAM_SYNC);
    if (s == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnSyncIncrement(%08x): no live sync handle there; nothing signalled\n", (unsigned)guest);
        RET(0u);
        return;
    }
    s->increments++;
    s->signalled = true;
    if (NVN_ONCE())
        LOG("[nvn] nvnSyncIncrement(%08x): sync %u marked signalled (increment %u); no submission was involved\n",
            (unsigned)guest, (unsigned)s->handle, (unsigned)s->increments);
    RET(0u);
}

// ---- command buffer and draw capture --------------------------------------------------------------------
// RECORDING IS CAPTURED HOST-SIDE, AND NOTHING IS ENCODED INTO THE GUEST'S COMMAND MEMORY.  The reference writes
// CmdRec records into the memory the game lends it, because it replays that stream through a real backend.  This
// build has no NVN backend to replay into: the renderer submits through src/platform/vita/native_gxm.h, which
// owns its own GXM context and command lists.  So the command memory is only LOOKED AT -- its address and size
// are recorded, no byte of it is read or written -- and the state that matters for the log (bindings, the draws)
// is kept here.  A guest that inspects its own command memory after EndRecording sees it untouched, which is
// honest: nothing was recorded into it.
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
        LOG("[nvn] nvnCommandBufferInitialize(%08x): command buffer %u (debug id %llu); recording is captured "
            "host-side\n", (unsigned)guest, (unsigned)cb->handle, (unsigned long long)cb->id);
    RET(1u);  // NVNboolean true
}

HLE_FUNC("nvnCommandBufferFinalize", nvn_command_buffer_finalize) {
    uint32_t guest = ARG(0);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferFinalize(%08x): no live command buffer handle there; nothing to release\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    pthread_mutex_lock(&g_lock);
    cb->used = false;
    pthread_mutex_unlock(&g_lock);
    ST32(guest, 0u);
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferFinalize(%08x): command buffer %u (debug id %llu) released\n", (unsigned)guest,
            (unsigned)cb->handle, (unsigned long long)cb->id);
    RET(0u);
}

// void nvnCommandBufferAddCommandMemory(NVNcommandBuffer *, const NVNmemoryPool *, ptrdiff_t, size_t): records
// where the game's command memory is.  Its address is the pool's storage plus the offset, the same rule the
// reference uses, so a later reader of this record sees the same address the reference would have written into.
HLE_FUNC("nvnCommandBufferAddCommandMemory", nvn_command_buffer_add_command_memory) {
    uint32_t guest = ARG(0), pool = ARG(1), offset = ARG(2), size = ARG(3);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    {
        NvnPool *p = pool ? pool_of(pool) : NULL;
        cb->cmd_mem = p != NULL ? p->storage + offset : 0u;
        cb->cmd_mem_size = size;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferAddCommandMemory(%08x, pool %08x, offset %u, size %u) -> command memory at "
            "%08x; not one byte of it is written\n", (unsigned)guest, (unsigned)pool, (unsigned)offset,
            (unsigned)size, (unsigned)cb->cmd_mem);
    RET(0u);
}

// void nvnCommandBufferAddControlMemory(NVNcommandBuffer *, void *, size_t): recorded only (the reference ignores
// it as well: its control memory is the game's, and it encodes nothing into it).
HLE_FUNC("nvnCommandBufferAddControlMemory", nvn_command_buffer_add_control_memory) {
    uint32_t guest = ARG(0), memory = ARG(1), size = ARG(2);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferAddControlMemory(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    cb->ctrl_mem = memory;
    cb->ctrl_mem_size = size;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferAddControlMemory(%08x, %08x, %u): recorded; this build writes no control "
            "stream\n", (unsigned)guest, (unsigned)memory, (unsigned)size);
    RET(0u);
}

// void nvnCommandBufferSetMemoryCallback(NVNcommandBuffer *, NVNcommandBufferMemoryCallback): recorded and NEVER
// called, because this file never runs out of command memory -- it writes nothing into it in the first place.  A
// callback that is stored but never invoked is stated here rather than left to be discovered.
HLE_FUNC("nvnCommandBufferSetMemoryCallback", nvn_command_buffer_set_memory_callback) {
    uint32_t guest = ARG(0), callback = ARG(1);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetMemoryCallback(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    cb->callback = callback;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetMemoryCallback(%08x, %08x): stored; it will never be called, because this "
            "build consumes no command memory\n", (unsigned)guest, (unsigned)callback);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetMemoryCallbackData", nvn_command_buffer_set_memory_callback_data) {
    uint32_t guest = ARG(0), data = ARG(1);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferSetMemoryCallbackData(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    cb->callback_data = data;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetMemoryCallbackData(%08x, %08x)\n", (unsigned)guest, (unsigned)data);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferBeginRecording", nvn_command_buffer_begin_recording) {
    uint32_t guest = ARG(0);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBeginRecording(%08x): no live command buffer handle there\n", (unsigned)guest);
        RET(0u);
        return;
    }
    cb->recording = true;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBeginRecording(%08x): recording is captured host-side; bindings are kept across "
            "recordings, as NVN keeps its state on the command buffer, not on the recording\n", (unsigned)guest);
    RET(0u);
}

// NVNcommandHandle nvnCommandBufferEndRecording(NVNcommandBuffer *): the reference returns the guest address of
// the list it recorded.  Nothing was recorded into guest memory here, so there is no list and the handle is 0 --
// stated in the log rather than filled with a plausible address that would replay as garbage.
HLE_FUNC("nvnCommandBufferEndRecording", nvn_command_buffer_end_recording) {
    uint32_t guest = ARG(0);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferEndRecording(%08x): no live command buffer handle there; answering a null "
                "command handle\n", (unsigned)guest);
        RET64(0u);
        return;
    }
    cb->recording = false;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferEndRecording(%08x): command handle 0 -- no command list exists in guest memory, "
            "so there is nothing a renderer could replay\n", (unsigned)guest);
    RET64(0u);
}

// void nvnCommandBufferClearColor(NVNcommandBuffer *, int, const float *, int): the four floats are read out of
// the guest array with LDF (the bridge's sized load, then a bit copy) and named in the log, so a clear that asks
// for something odd is visible.
HLE_FUNC("nvnCommandBufferClearColor", nvn_command_buffer_clear_color) {
    uint32_t guest = ARG(0), index = ARG(1), color = ARG(2), mask = ARG(3);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferClearColor(%08x): no live command buffer handle there; nothing recorded\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE()) {
        float r = color ? LDF(color) : 0.0f, g = color ? LDF(color + 4u) : 0.0f;
        float b = color ? LDF(color + 8u) : 0.0f, a = color ? LDF(color + 12u) : 0.0f;
        LOG("[nvn] nvnCommandBufferClearColor(%08x, index %u, mask %#x): colour %g %g %g %g%s\n", (unsigned)guest,
            (unsigned)index, (unsigned)mask, (double)r, (double)g, (double)b, (double)a,
            color ? "" : " (null colour array: read as zero)");
    }
    RET(0u);
}

// void nvnCommandBufferClearDepthStencil(NVNcommandBuffer *, float, int, int, int): the depth value is the call's
// only float argument, so AAPCS VFP-hard-float puts it in s0 and r1 carries the first integer argument, not a
// second float.
HLE_FUNC("nvnCommandBufferClearDepthStencil", nvn_command_buffer_clear_depth_stencil) {
    uint32_t guest = ARG(0), depth_mask = ARG(1), stencil = ARG(2), mask = ARG(3);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferClearDepthStencil(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferClearDepthStencil(%08x): depth %g, depth mask %d, stencil %d, stencil mask "
            "%#x\n", (unsigned)guest, (double)ARGF(0), (int32_t)depth_mask, (int32_t)stencil, (unsigned)mask);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetViewport", nvn_command_buffer_set_viewport) {
    uint32_t guest = ARG(0);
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
    cb->viewport[3] = (int32_t)ARG(4);
    cb->viewport_set = true;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetViewport(%08x, %d, %d, %d, %d)\n", (unsigned)guest, cb->viewport[0],
            cb->viewport[1], cb->viewport[2], cb->viewport[3]);
    RET(0u);
}

HLE_FUNC("nvnCommandBufferSetScissor", nvn_command_buffer_set_scissor) {
    uint32_t guest = ARG(0);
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
    cb->scissor[3] = (int32_t)ARG(4);
    cb->scissor_set = true;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferSetScissor(%08x, %d, %d, %d, %d)\n", (unsigned)guest, cb->scissor[0],
            cb->scissor[1], cb->scissor[2], cb->scissor[3]);
    RET(0u);
}

// void nvnCommandBufferBindVertexBuffer(NVNcommandBuffer *, int, NVNbufferAddress, size_t): the 64-bit address is
// the third argument, so AAPCS puts it in the even/odd pair r2:r3; the fourth argument then has no register left
// (AAPCS32 has only r0-r3) and is the first stack word.
HLE_FUNC("nvnCommandBufferBindVertexBuffer", nvn_command_buffer_bind_vertex_buffer) {
    uint32_t guest = ARG(0), index = ARG(1);
    uint64_t address = ARG64(2);
    uint32_t size = STK(0);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffer(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (index >= NVN_MAX_VSTREAMS) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffer: stream %u is past NVN's %u-stream bound; not recorded\n",
                (unsigned)index, (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    cb->vb[index] = gpu_addr(address, "nvnCommandBufferBindVertexBuffer");
    if (index + 1u > cb->streams) cb->streams = index + 1u;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindVertexBuffer(%08x, stream %u, address %08x, size %u)\n", (unsigned)guest,
            (unsigned)index, (unsigned)cb->vb[index], (unsigned)size);
    RET(0u);
}

// void nvnCommandBufferBindVertexBuffers(NVNcommandBuffer *, int, int, const NVNbufferRange *): NVNbufferRange is
// {u64 address, u64 size}, 16 bytes per stream, read out of the guest array with LD64.
HLE_FUNC("nvnCommandBufferBindVertexBuffers", nvn_command_buffer_bind_vertex_buffers) {
    uint32_t guest = ARG(0), first = ARG(1), count = ARG(2), ranges = ARG(3);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffers(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    if (first >= NVN_MAX_VSTREAMS) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexBuffers: first stream %u is past NVN's %u-stream bound; not "
                "recorded\n", (unsigned)first, (unsigned)NVN_MAX_VSTREAMS);
        RET(0u);
        return;
    }
    for (uint32_t i = 0; i < count && first + i < NVN_MAX_VSTREAMS; i++) {
        uint64_t addr = ranges ? LD64(ranges + 16u * i) : 0u;
        cb->vb[first + i] = gpu_addr(addr, "nvnCommandBufferBindVertexBuffers");
    }
    if (first + count > cb->streams) cb->streams = first + count > NVN_MAX_VSTREAMS ? NVN_MAX_VSTREAMS : first + count;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindVertexBuffers(%08x, first %u, count %u, ranges %08x): %u of %u stream(s) "
            "recorded\n", (unsigned)guest, (unsigned)first, (unsigned)count, (unsigned)ranges, (unsigned)cb->streams,
            (unsigned)count);
    RET(0u);
}

// void nvnCommandBufferBindVertexAttribFormat(NVNcommandBuffer *, int, const NVNvertexAttribFormat *): NOT in the
// reference -- this title's NVN passes per-attribute state through nvnCommandBufferBindVertexAttribState instead
// -- so the size of one NVNvertexAttribFormat is not something this file can read, and the array is not touched.
// What is recorded is the count, which is what the draw log reports as the declared attribute count.
HLE_FUNC("nvnCommandBufferBindVertexAttribFormat", nvn_command_buffer_bind_vertex_attrib_format) {
    uint32_t guest = ARG(0), count = ARG(1);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexAttribFormat(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    cb->attribs = count;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindVertexAttribFormat(%08x, %u attribute(s), %08x): the count is recorded; the "
            "reference has no such name, so NVNvertexAttribFormat's layout is not read here\n", (unsigned)guest,
            (unsigned)count, (unsigned)ARG(2));
    RET(0u);
}

// void nvnCommandBufferBindVertexAttribState(NVNcommandBuffer *, int, const NVNvertexAttribState *): the
// reference's name for the same job; its records are 4 bytes each (it copies count * 4 bytes), so the count is
// what this build records and the array is left in guest memory.
HLE_FUNC("nvnCommandBufferBindVertexAttribState", nvn_command_buffer_bind_vertex_attrib_state) {
    uint32_t guest = ARG(0), count = ARG(1), state = ARG(2);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    cb->attribs = count;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindVertexAttribState(%08x, %u attribute(s), %08x): count recorded (the "
            "reference copies %u byte(s) of state per call)\n", (unsigned)guest, (unsigned)count, (unsigned)state,
            (unsigned)(count * 4u));
    RET(0u);
}

// void nvnCommandBufferBindElementBuffer(NVNcommandBuffer *, NVNbufferAddress): not in the reference, which passes
// the index buffer per draw (DrawElements' fifth argument).  It is taken as one 64-bit address, which AAPCS puts
// in the even/odd pair r2:r3 after the command-buffer pointer (r1 padding), and recorded for the draw log.
HLE_FUNC("nvnCommandBufferBindElementBuffer", nvn_command_buffer_bind_element_buffer) {
    uint32_t guest = ARG(0);
    uint64_t address = ARG64(2);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindElementBuffer(%08x): no live command buffer handle there; nothing "
                "recorded\n", (unsigned)guest);
        RET(0u);
        return;
    }
    cb->ib_addr = gpu_addr(address, "nvnCommandBufferBindElementBuffer");
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindElementBuffer(%08x, %08x): recorded; the reference's DrawElements names its "
            "index buffer per draw, so this is the fallback for a draw that names none\n", (unsigned)guest,
            (unsigned)cb->ib_addr);
    RET(0u);
}

// void nvnCommandBufferBindProgram(NVNcommandBuffer *, NVNshaderStageBits, NVNprogram *): the program pointer is
// the third argument (the reference records x[1] = stage mask, x[2] = program) and is kept as the guest pointer it
// is; nothing here compiles or validates it.
HLE_FUNC("nvnCommandBufferBindProgram", nvn_command_buffer_bind_program) {
    uint32_t guest = ARG(0), stage_mask = ARG(1), program = ARG(2);
    NvnCmdBuf *cb = guest ? cmd_of(LD32(guest)) : NULL;

    tally(FAM_CMDBUF);
    if (cb == NULL) {
        if (spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindProgram(%08x): no live command buffer handle there; nothing recorded\n",
                (unsigned)guest);
        RET(0u);
        return;
    }
    cb->program = program;
    if (NVN_ONCE())
        LOG("[nvn] nvnCommandBufferBindProgram(%08x, stage mask %#x, program %08x): recorded, not compiled\n",
            (unsigned)guest, (unsigned)stage_mask, (unsigned)program);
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
        if (first || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTexture(%08x, stage %u, index %d, handle %016llx): stage must be "
                "0..%u and index 0..%u; nothing recorded\n", (unsigned)guest, (unsigned)stage, (int)index,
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
        if (first_call || spend(&g_bad_handle, 8u))
            LOG("[nvn] nvnCommandBufferBindTextures(%08x, stage %u, first %d, count %d): stage must be 0..%u "
                "and [first, first+count) must lie in 0..%u; nothing recorded\n", (unsigned)guest,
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
    RET(0u);
}

// ---- draws ----------------------------------------------------------------------------------------------
static NvnDraw g_draw_ring[NVN_DRAW_RING];
// Per-draw texture identities, one bounded array per ring slot and a count written in the same critical
// section.  A draw keeps only its non-zero active bindings, but each slot is sized for all 192, so there is no
// 16/32 truncation.  Resident bytes: 64 * 192 * sizeof(NvnTexSnapshot=56) = 688,128, plus 256 for counts and
// 512 for the sequence stamps; the ring overwrites the oldest draw as a whole.  Nothing is malloc'd per draw and
// no historical frame accumulates.
static NvnTexSnapshot g_draw_tex_ring[NVN_DRAW_RING][NVN_TEX_BINDINGS];
static uint32_t g_draw_tex_count[NVN_DRAW_RING];
static uint64_t g_draw_seq_ring[NVN_DRAW_RING];  // committed sequence stamped into this slot
static uint64_t g_draw_seq_newest;               // 0 before the first draw; sequences start at 1, never wrap
static uint32_t g_draw_next;  // ring cursor; the ring keeps the last NVN_DRAW_RING draws

// Every draw lands here: one bounded ring entry (with that draw's active binding snapshot), then a log line for
// the first draw and every 1000th.  The live command buffer is found from the CURRENT guest object word inside
// g_lock, never from a stale pointer captured outside it.  All per-draw snapshot data and its count are written
// under that one lock; only the log runs outside.  Changing the pool or re-registering later never rewrites a
// stored snapshot.
static void draw_note(const char *what, uint32_t cb_guest, bool use_bound_ib, NvnDraw *d) {
    uint32_t n = tally(FAM_DRAW);  // 1 for the first draw of the run
    uint32_t program = 0u, attribs = 0u, cb_streams = 0u, cb_ib = 0u, cb_vb0 = 0u;
    uint32_t snap_n = 0u, first_stage = 0u, first_slot = 0u, first_tex = 0u, first_guest = 0u;
    uint32_t first_live_id = 0u, first_view_guest = 0u, vb_n = 0u;
    uint64_t first_handle = 0u, first_va = 0u, first_epoch = 0u, first_upload = 0u;
    uint64_t vb_copy[NVN_MAX_VSTREAMS];
    int32_t vp_copy[4], sc_copy[4];
    bool first_resolved = false, first_view_unapplied = false, first_payload = false;
    bool vp_set = false, sc_set = false;
    bool cmd_read = false, have_cmd = false;
    uint32_t cmd_handle = 0u;

    memset(vb_copy, 0, sizeof vb_copy);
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
            cb_ib = cb->ib_addr;
            if (cb_streams != 0u) cb_vb0 = (uint32_t)cb->vb[0];
            if (use_bound_ib && d->ib_addr == 0u) d->ib_addr = cb_ib;
            d->vb_addr = cb_vb0;
            d->streams = cb_streams;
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
                    vb_copy[vb_n] = cb->vb[vb_n];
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
        LOG("[nvn]   draw 1 is captured host-side only: nothing is encoded into the guest's command memory, and the "
            "renderer submits through src/platform/vita/native_gxm rather than replaying this stream\n");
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
    draw_note("DrawArrays", guest, false, &d);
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
    draw_note("DrawElements", guest, true, &d);
    RET(0u);
}

// ---- native scene capture API -------------------------------------------------------------------------
// Exported for the future native renderer and declared in nvn_scene.h.  These are the real readers of the
// draw ring, so the ring arrays are live read/write state in a non-LTO whole-archive build; this is not a
// static getter and it relies on no LOG/volatile/used-attribute crutch.  Both functions copy under g_lock and
// never hand out a pointer into the mutable ring.  No blocking wait, timer or thread is introduced.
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

// Reads one captured linear WriteTexels payload.  The snapshot's epoch/revision and the live texture's parent
// lifetime are checked under the same lock as the byte copy; a mismatch is STALE_TEXTURE, never a fallback to
// the newest bytes.  A view-bearing or unresolved binding is UNSUPPORTED.  On CAPACITY only required_out is
// written; on success the full payload and metadata are written together.
mhgu_nvn_scene_status mhgu_nvn_scene_read_texture_payload(
    uint64_t requested_seq, uint32_t texture_index, mhgu_nvn_scene_texture_payload_info *info_out,
    void *dst, uint64_t capacity, uint64_t *required_out) {
    uint64_t newest, oldest, slot;
    mhgu_nvn_scene_status status;
    mhgu_nvn_scene_texture_payload_info info;
    const mhgu_nvn_scene_texture *snap;
    NvnTexture *t;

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
                if (!snap->resolved || snap->view_unapplied || snap->view_guest != 0u) {
                    status = MHGU_NVN_SCENE_UNSUPPORTED;
                } else if (!snap->payload_valid || snap->upload_revision == 0u ||
                           snap->texture_epoch == 0u) {
                    status = MHGU_NVN_SCENE_STALE_TEXTURE;
                } else {
                    t = tex_of(snap->texture_tex);
                    if (t == NULL || !t->used || t->guest != snap->texture_guest ||
                        t->id != snap->texture_epoch || !texture_parent_live_locked(t, NULL) ||
                        !t->payload_valid || t->payload_write_active ||
                        t->upload_revision != snap->upload_revision || t->payload == NULL ||
                        t->payload_bytes == 0u) {
                        status = MHGU_NVN_SCENE_STALE_TEXTURE;
                    } else {
                        info.format = t->format;
                        info.width = t->width;
                        info.height = t->height;
                        info.row_stride = t->payload_rowstride;
                        info.bytes = t->payload_bytes;
                        info.texture_epoch = t->id;
                        info.upload_revision = t->upload_revision;
                        *required_out = t->payload_bytes;
                        if (capacity < t->payload_bytes) {
                            status = MHGU_NVN_SCENE_CAPACITY;
                        } else if (dst == NULL) {
                            *required_out = 0u;
                            status = MHGU_NVN_SCENE_INVALID;
                        } else {
                            memcpy(dst, t->payload, (size_t)t->payload_bytes);
                            *info_out = info;
                            status = MHGU_NVN_SCENE_OK;
                        }
                    }
                }
            }
        }
    }
    pthread_mutex_unlock(&g_lock);
    return status;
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
