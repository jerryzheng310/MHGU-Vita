/* Per-run 3DS kernel object table: real typed objects + handle ids.
 *
 * See kernel_objects.h for the contract.  Every function here validates its
 * arguments and the table's own magic before touching a slot, so a table that
 * was never created, was already destroyed, or belongs to another run cannot
 * be addressed by accident.
 */
#include "kernel_objects.h"

#include <stdlib.h>
#include <string.h>

#define KO_MAGIC 0x4b4f4254u /* 'KOBT' */
#define KO_HANDLE_FIRST 1u
#define KO_HANDLE_LAST 0xffffffffu

struct gr_kernel_objects {
    uint32_t magic;
    uint32_t capacity;
    uint32_t next_handle; /* last id issued (0 = none yet); ids are never reused */
    uint32_t created;
    uint32_t closed;
    gr_ko_object *slots; /* exactly `capacity` entries */
};

static int ko_valid(const gr_kernel_objects *objects)
{
    return objects != NULL && objects->magic == KO_MAGIC && objects->slots != NULL;
}

gr_kernel_objects *gr_kernel_objects_create(uint32_t capacity)
{
    gr_kernel_objects *objects;

    if (capacity == 0u || capacity > GR_KO_MAX_CAPACITY) {
        return NULL;
    }
    objects = (gr_kernel_objects *)calloc(1u, sizeof(*objects));
    if (objects == NULL) {
        return NULL;
    }
    objects->slots = (gr_ko_object *)calloc((size_t)capacity, sizeof(*objects->slots));
    if (objects->slots == NULL) {
        free(objects);
        return NULL;
    }
    objects->capacity = capacity;
    /* The stored value is the LAST issued id, so a fresh table holds the id just
     * before the first one and its first real allocation is exactly
     * KO_HANDLE_FIRST (1), never 2. */
    objects->next_handle = KO_HANDLE_FIRST - 1u;
    objects->magic = KO_MAGIC;
    return objects;
}

void gr_kernel_objects_destroy(gr_kernel_objects *objects)
{
    uint32_t i;

    if (!ko_valid(objects)) {
        return;
    }
    /* Teardown retires the objects that are still live.  They are counted as
     * closed before the storage disappears, so the counters stay consistent for
     * any report taken before the destroy. */
    for (i = 0u; i < objects->capacity; ++i) {
        if (objects->slots[i].used != 0u && objects->slots[i].live != 0u) {
            objects->slots[i].live = 0u;
            objects->closed += 1u;
        }
    }
    objects->magic = 0u;
    free(objects->slots);
    objects->slots = NULL;
    objects->capacity = 0u;
    free(objects);
}

uint32_t gr_kernel_objects_capacity(const gr_kernel_objects *objects)
{
    return ko_valid(objects) ? objects->capacity : 0u;
}

uint32_t gr_kernel_objects_live_count(const gr_kernel_objects *objects)
{
    uint32_t i;
    uint32_t live = 0u;

    if (!ko_valid(objects)) {
        return 0u;
    }
    for (i = 0u; i < objects->capacity; ++i) {
        if (objects->slots[i].used != 0u && objects->slots[i].live != 0u) {
            live += 1u;
        }
    }
    return live;
}

uint32_t gr_kernel_objects_created_count(const gr_kernel_objects *objects)
{
    return ko_valid(objects) ? objects->created : 0u;
}

uint32_t gr_kernel_objects_closed_count(const gr_kernel_objects *objects)
{
    return ko_valid(objects) ? objects->closed : 0u;
}

int gr_ko_handle_next(uint32_t current, uint32_t *next_out)
{
    if (next_out == NULL) {
        return 0;
    }
    /* Below the first id or at the last id: refuse instead of wrapping, so a
     * stale handle can never name a later object. */
    if (current < KO_HANDLE_FIRST || current >= KO_HANDLE_LAST) {
        return 0;
    }
    *next_out = current + 1u;
    return 1;
}

/* Maps the table's stored "last issued id" to the id this allocation may issue.
 * 0 means nothing has been issued yet; gr_ko_handle_next() refuses 0 as a
 * current id (0 is never handed out), so the empty table is mapped to the first
 * real id here.  Every real id still goes through gr_ko_handle_next(), which
 * keeps the sequence monotonic and fail-closed at the top of the id space. */
static int ko_table_next_handle(uint32_t last_issued, uint32_t *next_out)
{
    if (last_issued == 0u) {
        if (next_out == NULL) {
            return 0;
        }
        *next_out = KO_HANDLE_FIRST;
        return 1;
    }
    return gr_ko_handle_next(last_issued, next_out);
}

void gr_ko_arbiter_plan_init(gr_ko_arbiter_plan *plan)
{
    if (plan == NULL) {
        return;
    }
    memset(plan, 0, sizeof(*plan));
}

/* PURE prepare: reads the table and writes only *plan_out.  No slot byte and no
 * counter changes, so a rejected answer has nothing to undo. */
gr_status gr_kernel_objects_prepare_arbiter(const gr_kernel_objects *objects, uint32_t create_pc,
                                            int create_pc_known, gr_ko_arbiter_plan *plan_out)
{
    uint32_t slot;
    uint32_t handle;

    if (plan_out == NULL) {
        return GR_E_INVALID_ARG;
    }
    gr_ko_arbiter_plan_init(plan_out);
    if (!ko_valid(objects)) {
        return GR_E_INVALID_ARG;
    }
    for (slot = 0u; slot < objects->capacity; ++slot) {
        if (objects->slots[slot].used == 0u) {
            break;
        }
    }
    if (slot == objects->capacity) {
        /* Full: fail closed before anything is reserved. */
        return GR_E_BACKEND_FAULT;
    }
    if (!ko_table_next_handle(objects->next_handle, &handle)) {
        /* Id space exhausted: never reissue an id a stale close could target. */
        return GR_E_BACKEND_FAULT;
    }
    plan_out->owner = objects;
    plan_out->slot = slot;
    plan_out->handle = handle;
    plan_out->create_pc = create_pc;
    plan_out->create_pc_known = (create_pc_known != 0) ? 1u : 0u;
    plan_out->prepared = 1u;
    return GR_OK;
}

/* Atomic commit: every check runs before the first write to the table, and the
 * writes themselves cannot fail, so the whole object appears or nothing does. */
gr_status gr_kernel_objects_commit_arbiter(gr_kernel_objects *objects, gr_ko_arbiter_plan *plan,
                                           uint32_t *handle_out)
{
    uint32_t handle;
    gr_ko_object *object;

    if (handle_out == NULL || plan == NULL) {
        return GR_E_INVALID_ARG;
    }
    *handle_out = GR_KO_HANDLE_INVALID;
    if (plan->prepared == 0u) {
        return GR_E_INVALID_ARG;
    }
    /* One plan, at most one commit attempt: a stale plan is never retried. */
    plan->prepared = 0u;
    if (!ko_valid(objects)) {
        return GR_E_INVALID_ARG;
    }
    if (plan->owner != objects) {
        /* Owner mismatch: a plan prepared on another run's table never
         * allocates into this one. */
        return GR_E_INVALID_ARG;
    }
    if (plan->slot >= objects->capacity) {
        return GR_E_BACKEND_FAULT;
    }
    if (objects->slots[plan->slot].used != 0u) {
        /* The planned slot was taken after the prepare: refuse instead of
         * overwriting a live object record. */
        return GR_E_BACKEND_FAULT;
    }
    if (!ko_table_next_handle(objects->next_handle, &handle) || handle != plan->handle) {
        /* The id sequence moved after the prepare: the planned id can no longer
         * be issued, and reissuing it would alias a stale handle. */
        return GR_E_BACKEND_FAULT;
    }
    object = &objects->slots[plan->slot];
    memset(object, 0, sizeof(*object));
    object->kind = GR_KO_KIND_ADDRESS_ARBITER;
    object->handle = plan->handle;
    object->create_pc = plan->create_pc;
    object->create_pc_known = plan->create_pc_known;
    object->used = 1u;
    object->live = 1u;
    object->registered_ranges = 0u; /* born with no registered range */
    objects->next_handle = plan->handle;
    objects->created += 1u;
    *handle_out = plan->handle;
    return GR_OK;
}

gr_status gr_kernel_objects_allocate_arbiter(gr_kernel_objects *objects, uint32_t create_pc,
                                             int create_pc_known, uint32_t *handle_out)
{
    gr_ko_arbiter_plan plan;
    gr_status status;

    if (handle_out == NULL) {
        return GR_E_INVALID_ARG;
    }
    *handle_out = GR_KO_HANDLE_INVALID;
    status = gr_kernel_objects_prepare_arbiter(objects, create_pc, create_pc_known, &plan);
    if (status != GR_OK) {
        return status;
    }
    return gr_kernel_objects_commit_arbiter(objects, &plan, handle_out);
}

gr_status gr_kernel_objects_lookup(const gr_kernel_objects *objects, uint32_t handle,
                                   gr_ko_kind kind, const gr_ko_object **out)
{
    uint32_t i;

    if (out != NULL) {
        *out = NULL;
    }
    if (out == NULL || !ko_valid(objects) || handle == GR_KO_HANDLE_INVALID) {
        return GR_E_INVALID_ARG;
    }
    for (i = 0u; i < objects->capacity; ++i) {
        const gr_ko_object *object = &objects->slots[i];

        if (object->used == 0u || object->live == 0u || object->handle != handle) {
            continue;
        }
        if (object->kind != kind) {
            /* A live handle of another type is still not the requested object. */
            return GR_E_INVALID_ARG;
        }
        *out = object;
        return GR_OK;
    }
    /* Unknown, already closed or stale: never an arbitrary object. */
    return GR_E_INVALID_ARG;
}

gr_status gr_kernel_objects_close(gr_kernel_objects *objects, uint32_t handle)
{
    uint32_t i;

    if (!ko_valid(objects) || handle == GR_KO_HANDLE_INVALID) {
        return GR_E_INVALID_ARG;
    }
    for (i = 0u; i < objects->capacity; ++i) {
        gr_ko_object *object = &objects->slots[i];

        if (object->used == 0u || object->live == 0u || object->handle != handle) {
            continue;
        }
        object->live = 0u;
        object->used = 0u; /* slot reusable; the handle id itself is not */
        objects->closed += 1u;
        return GR_OK;
    }
    /* Double close or stale handle: explicit refusal, no state change. */
    return GR_E_INVALID_ARG;
}

/* Folds one 32-bit field as four independent byte steps, so the result depends
 * on the field's value and not on the machine's byte order, on struct padding
 * or on where the table happens to live in memory. */
static uint32_t ko_fingerprint_u32(uint32_t hash, uint32_t value)
{
    uint32_t i;

    for (i = 0u; i < 4u; ++i) {
        hash ^= (value >> (8u * i)) & 0xffu;
        hash *= 0x01000193u;
    }
    return hash;
}

/* Folds one 8-bit field the same way; the field is hashed at its own width so
 * its real bits are never normalised away. */
static uint32_t ko_fingerprint_u8(uint32_t hash, uint8_t value)
{
    hash ^= (uint32_t)value;
    hash *= 0x01000193u;
    return hash;
}

uint32_t gr_kernel_objects_fingerprint(const gr_kernel_objects *objects)
{
    uint32_t hash = 0x811c9dc5u; /* FNV-1a 32-bit offset basis */
    uint32_t i;

    if (!ko_valid(objects)) {
        return 0u;
    }
    hash = ko_fingerprint_u32(hash, objects->magic);
    hash = ko_fingerprint_u32(hash, objects->capacity);
    hash = ko_fingerprint_u32(hash, objects->next_handle);
    hash = ko_fingerprint_u32(hash, objects->created);
    hash = ko_fingerprint_u32(hash, objects->closed);
    for (i = 0u; i < objects->capacity; ++i) {
        const gr_ko_object *object = &objects->slots[i];

        hash = ko_fingerprint_u32(hash, (uint32_t)object->kind);
        hash = ko_fingerprint_u32(hash, object->handle);
        hash = ko_fingerprint_u32(hash, object->create_pc);
        hash = ko_fingerprint_u8(hash, object->create_pc_known);
        hash = ko_fingerprint_u8(hash, object->used);
        hash = ko_fingerprint_u8(hash, object->live);
        hash = ko_fingerprint_u8(hash, object->reserved0);
        hash = ko_fingerprint_u32(hash, object->registered_ranges);
    }
    /* 0 is reserved for "no usable table", so a real observation is never 0. */
    return hash != 0u ? hash : 0x811c9dc5u;
}
