/* The compat-kernel "srv:" endpoint table and owned virtual-PID realm.
 *
 * See srv_endpoint.h for the contract.  Nothing here allocates, nothing here
 * writes guest memory, and nothing here answers a question it could not resolve
 * against its own records: an unknown name, a dead endpoint, a foreign process
 * generation or an unpublished reply ledger is a refusal, never a default.
 */
#include "srv_endpoint.h"

/* The typed object bank this endpoint's ClientSessions really live in.  It is a
 * sibling of this file (the same precedent is hle_bridge.c, which includes
 * kernel_objects.h directly), and the capacity bound below is the bank's OWN
 * limit: an endpoint may never out-grow the table that has to hold its sessions.
 * No new accessor and no local copy of that limit is invented here. */
#include "kernel_objects.h"

#include <string.h>

/* One name is compared at its OWN width: the exact five bytes of GR_SRV_NAME
 * including the terminator.  A prefix match is not a match, so `srv:pm` cannot
 * resolve to this endpoint and this endpoint cannot swallow `srv:` plus junk. */
static int srv_name_equal(const char *a, const char *b)
{
    uint32_t i;

    if (a == NULL || b == NULL) {
        return 0;
    }
    for (i = 0u; i < GR_SRV_NAME_BYTES; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    /* The name must END at the fifth byte: a sixth non-NUL character means the
     * caller named a different (longer) port. */
    return a[GR_SRV_NAME_BYTES - 1u] == '\0' ? 1 : 0;
}

static int realm_valid(const gr_srv_pid_realm *realm)
{
    return realm != NULL && realm->magic == GR_SRV_REALM_MAGIC;
}

int gr_srv_context_valid(const gr_srv_context *ctx)
{
    if (ctx == NULL || ctx->magic != GR_SRV_CONTEXT_MAGIC) {
        return 0;
    }
    return ctx->map != NULL && ctx->owner != NULL && ctx->owner_generation != 0u;
}

void gr_srv_context_init(gr_srv_context *ctx, const gr_map *map, const void *owner,
                         uint32_t owner_generation, uint32_t init_seed)
{
    if (ctx == NULL) {
        return;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->magic = GR_SRV_CONTEXT_MAGIC;
    ctx->map = map;
    ctx->owner = owner;
    ctx->owner_generation = owner_generation;
    /* Frozen, independent init seed.  The caller derived it from its own verified
     * facts; this layer never recomputes it from the process generation, so a
     * revalidation has a second, non-derivable copy of "which service lifetime is
     * this" to compare against. */
    ctx->init_seed = init_seed;
    ctx->next_endpoint_id = 1u;
    ctx->realm.magic = GR_SRV_REALM_MAGIC;
    ctx->realm.process_generation = owner_generation;
    /* The explicit compatibility policy: the FIRST pid of a realm is 1.  Not the
     * harness's 16, not the program id, not the host pid, not the ownership
     * generation itself. */
    ctx->realm.first_pid = GR_SRV_PID_FIRST;
    ctx->realm.allocated = 0u;
    ctx->realm.pid = GR_SRV_PID_NONE;
    ctx->realm.next_pid = GR_SRV_PID_FIRST;
    ctx->realm.live = 1u;
}

void gr_srv_context_fini(gr_srv_context *ctx)
{
    uint32_t i;

    if (ctx == NULL || ctx->magic != GR_SRV_CONTEXT_MAGIC) {
        return;
    }
    for (i = 0u; i < GR_SRV_ENDPOINT_MAX; ++i) {
        ctx->endpoints[i].live = 0u;
        ctx->endpoints[i].used = 0u;
        ctx->endpoints[i].ops = NULL;
        ctx->endpoints[i].active_sessions = 0u;
    }
    ctx->realm.live = 0u;
    ctx->realm.allocated = 0u;
    ctx->realm.pid = GR_SRV_PID_NONE;
    /* The ledger and the kernel mask belong to the session, which calls this
     * BEFORE it releases them: dropping a pointer is not freeing a buffer. */
    ctx->ledger = NULL;
    ctx->kernel_mask = NULL;
    ctx->ready = 0u;
    ctx->magic = 0u;
}

gr_status gr_srv_publish_reply(gr_srv_context *ctx, gr_map_kernel_reply_ledger *ledger,
                               uint8_t *kernel_mask)
{
    if (!gr_srv_context_valid(ctx)) {
        return GR_E_INVALID_ARG;
    }
    if (ledger == NULL || kernel_mask == NULL) {
        /* No reply ledger means no atomic 8-byte reply can be accounted for, so
         * the service must stay un-ready rather than reply through nothing. */
        return GR_E_INVALID_ARG;
    }
    if (ctx->ledger != NULL) {
        return GR_E_INVALID_ARG; /* published once, at process-creation time */
    }
    if (!gr_map_kernel_reply_ledger_live(ledger)) {
        return GR_E_INVALID_ARG;
    }
    /* The ledger must account for THIS address space and THIS authority, so a
     * borrowed ledger from another session can never carry this realm's reply. */
    /* The ledger's public binding fields are read directly: guest_map.h exposes
     * them and offers no accessor, so inventing one here (or casting the
     * comparison to hide a mismatch) would be a fake API, not a fix. */
    if (ledger->map != ctx->map || ledger->owner != ctx->owner ||
        ledger->owner_generation != ctx->owner_generation) {
        return GR_E_INVALID_ARG;
    }
    if (!realm_valid(&ctx->realm) || ctx->realm.live == 0u) {
        return GR_E_BACKEND_FAULT;
    }
    if (ctx->realm.allocated != 0u) {
        return GR_E_INVALID_ARG; /* this realm already owns its PID */
    }
    if (ctx->realm.next_pid > GR_SRV_PID_LAST) {
        return GR_E_BACKEND_FAULT; /* no wrap, no reuse: refuse instead */
    }
    ctx->ledger = ledger;
    ctx->kernel_mask = kernel_mask;
    ctx->realm.pid = ctx->realm.next_pid;
    ctx->realm.next_pid += 1u;
    ctx->realm.allocated = 1u;
    ctx->ready = 1u;
    return GR_OK;
}

gr_status gr_srv_register_endpoint(gr_srv_context *ctx, const gr_srv_endpoint_ops *ops,
                                   uint32_t *id_out)
{
    uint32_t i;
    gr_srv_endpoint *slot = NULL;

    if (id_out != NULL) {
        *id_out = GR_SRV_ENDPOINT_INVALID;
    }
    if (!gr_srv_context_valid(ctx) || id_out == NULL) {
        return GR_E_INVALID_ARG;
    }
    ctx->register_attempts += 1u;
    if (ops == NULL || ops->magic != GR_SRV_OPS_MAGIC || ops->cmd1 == NULL ||
        !srv_name_equal(ops->name, GR_SRV_NAME)) {
        ctx->register_refused += 1u;
        return GR_E_INVALID_ARG;
    }
    if (ctx->next_endpoint_id == 0u) {
        ctx->register_refused += 1u;
        return GR_E_BACKEND_FAULT; /* id space exhausted: never reissue an id */
    }
    for (i = 0u; i < GR_SRV_ENDPOINT_MAX; ++i) {
        const gr_srv_endpoint *existing = &ctx->endpoints[i];

        if (existing->used != 0u && existing->live != 0u && existing->ops == ops) {
            ctx->register_refused += 1u;
            return GR_E_INVALID_ARG; /* the same handler is already registered */
        }
        if (existing->used != 0u && existing->live != 0u &&
            srv_name_equal(existing->ops != NULL ? existing->ops->name : NULL, ops->name)) {
            ctx->register_refused += 1u;
            return GR_E_INVALID_ARG; /* one port name, one endpoint */
        }
        if (slot == NULL && existing->used == 0u) {
            slot = &ctx->endpoints[i];
        }
    }
    if (slot == NULL) {
        ctx->register_refused += 1u;
        return GR_E_BACKEND_FAULT; /* bounded table: full is a refusal, not a resize */
    }
    memset(slot, 0, sizeof(*slot));
    slot->id = ctx->next_endpoint_id;
    slot->ops = ops;
    slot->used = 1u;
    slot->live = 1u;
    ctx->next_endpoint_id += 1u;
    ctx->endpoint_count += 1u;
    *id_out = slot->id;
    return GR_OK;
}

gr_status gr_srv_unregister_endpoint(gr_srv_context *ctx, uint32_t id)
{
    uint32_t i;

    if (!gr_srv_context_valid(ctx) || id == GR_SRV_ENDPOINT_INVALID) {
        return GR_E_INVALID_ARG;
    }
    for (i = 0u; i < GR_SRV_ENDPOINT_MAX; ++i) {
        gr_srv_endpoint *endpoint = &ctx->endpoints[i];

        if (endpoint->used == 0u || endpoint->id != id) {
            continue;
        }
        if (endpoint->live == 0u) {
            return GR_E_INVALID_ARG; /* already retired: explicit refusal */
        }
        if (endpoint->active_sessions != 0u) {
            /* A live ClientSession still names this endpoint.  Retiring the
             * endpoint under it would leave a handle pointing at nothing, so the
             * owner must close the session first. */
            return GR_E_BACKEND_FAULT;
        }
        endpoint->live = 0u;
        endpoint->used = 0u; /* slot reusable; the endpoint id itself is not */
        return GR_OK;
    }
    return GR_E_INVALID_ARG;
}

const gr_srv_endpoint *gr_srv_find_endpoint(const gr_srv_context *ctx, uint32_t id)
{
    uint32_t i;

    if (!gr_srv_context_valid(ctx) || id == GR_SRV_ENDPOINT_INVALID) {
        return NULL;
    }
    for (i = 0u; i < GR_SRV_ENDPOINT_MAX; ++i) {
        const gr_srv_endpoint *endpoint = &ctx->endpoints[i];

        if (endpoint->used != 0u && endpoint->live != 0u && endpoint->id == id) {
            return endpoint;
        }
    }
    return NULL;
}

const gr_srv_endpoint *gr_srv_endpoint_by_name(const gr_srv_context *ctx, const char *name)
{
    uint32_t i;

    if (!gr_srv_context_valid(ctx) || !srv_name_equal(name, GR_SRV_NAME)) {
        return NULL;
    }
    for (i = 0u; i < GR_SRV_ENDPOINT_MAX; ++i) {
        const gr_srv_endpoint *endpoint = &ctx->endpoints[i];

        if (endpoint->used != 0u && endpoint->live != 0u && endpoint->ops != NULL &&
            srv_name_equal(endpoint->ops->name, name)) {
            return endpoint;
        }
    }
    return NULL;
}

gr_status gr_srv_read_port_name(const gr_map *map, uint32_t va, uint8_t bytes_out[5],
                                uint8_t *matched)
{
    uint8_t bytes[GR_SRV_NAME_BYTES];
    uint32_t i;

    if (matched != NULL) {
        *matched = 0u;
    }
    if (map == NULL || bytes_out == NULL || matched == NULL) {
        return GR_E_INVALID_ARG;
    }
    /* Exactly the five bytes of the name, each through the map's own knownness
     * rule.  No host-pointer dereference, no scan for a terminator "somewhere
     * later", and no partial answer when a byte is unreadable. */
    for (i = 0u; i < GR_SRV_NAME_BYTES; ++i) {
        if (gr_map_read_u8(map, va + i, &bytes[i]) != GR_OK) {
            return GR_E_MAP_UNKNOWN;
        }
    }
    for (i = 0u; i < GR_SRV_NAME_BYTES; ++i) {
        bytes_out[i] = bytes[i];
    }
    *matched = (bytes[0] == (uint8_t)'s' && bytes[1] == (uint8_t)'r' &&
                bytes[2] == (uint8_t)'v' && bytes[3] == (uint8_t)':' && bytes[4] == 0u)
        ? 1u
        : 0u;
    return GR_OK;
}

int gr_srv_pid_of(const gr_srv_context *ctx, uint32_t process_generation, uint32_t *pid_out)
{
    if (pid_out != NULL) {
        *pid_out = GR_SRV_PID_NONE;
    }
    if (!gr_srv_context_valid(ctx) || pid_out == NULL) {
        return 0;
    }
    if (!realm_valid(&ctx->realm) || ctx->realm.live == 0u || ctx->realm.allocated == 0u) {
        return 0;
    }
    /* The realm belongs to exactly one process lifetime.  A generation that moved
     * is a different process and refuses instead of handing out "the old value". */
    if (ctx->realm.process_generation != process_generation ||
        ctx->owner_generation != process_generation) {
        return 0;
    }
    if (ctx->realm.pid == GR_SRV_PID_NONE || ctx->realm.pid < ctx->realm.first_pid) {
        return 0;
    }
    *pid_out = ctx->realm.pid;
    return 1;
}

int gr_srv_pid_matches(const gr_srv_context *ctx, uint32_t process_generation, uint32_t pid)
{
    uint32_t owned = GR_SRV_PID_NONE;

    if (!gr_srv_pid_of(ctx, process_generation, &owned)) {
        return 0;
    }
    return owned == pid ? 1 : 0;
}

int gr_srv_endpoint_can_bind(const gr_srv_context *ctx, uint32_t id)
{
    const gr_srv_endpoint *endpoint = gr_srv_find_endpoint(ctx, id);

    if (endpoint == NULL) {
        return 0;
    }
    if (endpoint->active_sessions >= GR_KO_MAX_CAPACITY) {
        /* The object bank this session uses is itself bounded by GR_KO_MAX_CAPACITY;
         * an endpoint may never out-grow the bank that has to hold its sessions. */
        return 0;
    }
    return ctx->ready != 0u ? 1 : 0;
}

void gr_srv_endpoint_note_bound(gr_srv_context *ctx, uint32_t id)
{
    uint32_t i;

    for (i = 0u; i < GR_SRV_ENDPOINT_MAX; ++i) {
        if (ctx->endpoints[i].used != 0u && ctx->endpoints[i].live != 0u &&
            ctx->endpoints[i].id == id) {
            ctx->endpoints[i].active_sessions += 1u;
            return;
        }
    }
}

void gr_srv_endpoint_note_release(gr_srv_context *ctx, uint32_t id)
{
    uint32_t i;

    for (i = 0u; i < GR_SRV_ENDPOINT_MAX; ++i) {
        if (ctx->endpoints[i].used != 0u && ctx->endpoints[i].id == id) {
            if (ctx->endpoints[i].active_sessions != 0u) {
                ctx->endpoints[i].active_sessions -= 1u;
            }
            return;
        }
    }
}

void gr_srv_endpoint_note_call(gr_srv_context *ctx, uint32_t id)
{
    uint32_t i;

    for (i = 0u; i < GR_SRV_ENDPOINT_MAX; ++i) {
        if (ctx->endpoints[i].used != 0u && ctx->endpoints[i].live != 0u &&
            ctx->endpoints[i].id == id) {
            ctx->endpoints[i].calls += 1u;
            return;
        }
    }
}

gr_status gr_srv_handle_cmd1(const gr_srv_context *ctx, const gr_srv_endpoint *endpoint,
                             uint32_t header, uint32_t descriptor, uint32_t caller_pid,
                             uint32_t packet[3], uint32_t *command_out)
{
    if (!gr_srv_context_valid(ctx) || packet == NULL || command_out == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (endpoint == NULL || endpoint->used == 0u || endpoint->live == 0u || endpoint->ops == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (endpoint->ops->magic != GR_SRV_OPS_MAGIC || endpoint->ops->cmd1 == NULL) {
        return GR_E_BACKEND_FAULT;
    }
    /* The handler is the registered object itself, and its own context is its own
     * address, so a substituted table cannot answer for this endpoint. */
    return endpoint->ops->cmd1(endpoint->ops, header, descriptor, caller_pid, packet,
                               command_out);
}

gr_status gr_srv_sm_cmd1(const void *handler_context, uint32_t header, uint32_t descriptor,
                         uint32_t caller_pid, uint32_t packet[3], uint32_t *command_out)
{
    if (handler_context != (const void *)&gr_srv_sm_endpoint_ops) {
        return GR_E_INVALID_ARG;
    }
    if (packet == NULL || command_out == NULL) {
        return GR_E_INVALID_ARG;
    }
    /* The handler re-checks the packet it was handed.  The adapter checked it too,
     * but "the caller must have validated it" is not a fact this function has. */
    if (header != GR_SRV_PACKET_HEADER || descriptor != GR_SRV_PACKET_DESCRIPTOR) {
        return GR_E_INVALID_ARG;
    }
    if (caller_pid == GR_SRV_PID_NONE) {
        return GR_E_INVALID_ARG;
    }
    /* The server-side packet: the two client words plus the CALLER'S OWN virtual
     * PID.  The host process id never appears here. */
    packet[0] = header;
    packet[1] = descriptor;
    packet[2] = caller_pid;
    *command_out = GR_SRV_CMD_REGISTER_CLIENT;
    return GR_OK;
}

const gr_srv_endpoint_ops gr_srv_sm_endpoint_ops = {
    GR_SRV_OPS_MAGIC,
    GR_SRV_NAME,
    GR_SRV_CMD_REGISTER_CLIENT,
    gr_srv_sm_cmd1,
};
