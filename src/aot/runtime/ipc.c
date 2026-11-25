// IPC message parsing / serialization and session management.
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "ipc.h"
#include "trace.h"

// ELF: the linker brackets the one real service section (SERVICE entries in ipc.h).
extern const ServiceDef __start_services[], __stop_services[];

// The guest TLS command buffer and this parser/encoder's explicit bound.  A declared user-buffer span above
// this bound is refused; it is never silently truncated to 0x100.
#define IPC_TLS_SIZE 0x100u
#define IPC_BUF_MAX  0x100u
#define IPC_MAX_BUFS 8

// The two bounded counters of the request trace below (ipc.c's own budget, not trace.c's per-name one).
static unsigned g_ipc_trace_in, g_ipc_trace_out;

static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, sizeof v); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, sizeof v); return v; }
static void wr16(uint8_t *p, uint16_t v) { memcpy(p, &v, sizeof v); }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof v); }

static uint64_t buf_addr(const uint8_t *p) {
    uint32_t w1 = rd32(p + 4), w2 = rd32(p + 8);
    return w1 | ((uint64_t)((w2 >> 28) & 0xFu) << 32) | ((uint64_t)((w2 >> 2) & 7u) << 36);
}

// A guest buffer must stay inside the 32-bit guest space, and its whole span must stay expressible
// by the u32 mhgu_aot_* API.  This runs while addr/size are still uint64, before any handler or cast.
static bool ipc_buf_valid(const IpcBuf *b) {
    return b->addr <= UINT32_MAX && b->size <= UINT32_MAX && b->size <= GUEST_SPACE - b->addr;
}

// ------------------------------------------------------------------ service references (g_klock)
static void service_ref_locked(Service *s) { s->refs++; }

static void service_ref(Service *s) {
    if (!s) return;
    pthread_mutex_lock(&g_klock);
    service_ref_locked(s);
    pthread_mutex_unlock(&g_klock);
}

static void service_release(Service *s) {
    bool last = false;
    int left;
    if (!s) return;
    pthread_mutex_lock(&g_klock);
    left = --s->refs;
    if (left < 0) {
        pthread_mutex_unlock(&g_klock);
        FATAL("ipc: service %s refcount underflow\n", s->name ? s->name : "?");
    }
    if (left == 0) last = true;
    pthread_mutex_unlock(&g_klock);
    if (last) {
        if (s->on_close) s->on_close(s);  // outside g_klock: a callback may enter the kernel again
        free((char *)s->name);
        free(s);
    }
}

Service *service_new(const char *name, ServiceHandler h, void *state) {
    Service *s = calloc(1, sizeof *s);
    char *copy;
    if (!s) FATAL("ipc: out of memory for a service\n");
    copy = strdup(name);
    if (!copy) {
        free(s);
        FATAL("ipc: out of memory for a service name\n");
    }
    s->name = copy;
    s->handler = h;
    s->state = state;
    return s;
}

Service *service_lookup(const char *name) {
    const ServiceDef *start = __start_services, *stop = __stop_services;
    if (!name) return NULL;
    __asm__("" : "+r"(start), "+r"(stop));
    for (const ServiceDef *d = start; d < stop; d++)
        if (d->name && !strcmp(d->name, name)) return service_new(name, d->handler, NULL);
    LOG("[ipc] no HLE implementation for service '%s'\n", name);
    return NULL;
}

void ipc_return_object(IpcResp *resp, Service *s) {
    if (!s) {
        resp->failed = true;
        return;
    }
    // Own this response's reference before the capacity decision: the failure path releases exactly
    // the reference it just took, never one borrowed from an active service.
    service_ref(s);
    if (resp->nobjects >= IPC_MAX_BUFS) {
        LOG("[ipc] too many response objects\n");
        service_release(s);
        resp->failed = true;
        return;
    }
    resp->objects[resp->nobjects++] = s;
}

bool ipc_return_shared_memory(IpcResp *resp, KSharedMem *s) {
    if (!resp || !s || resp->ncopy < 0 || resp->ncopy >= IPC_MAX_BUFS) return false;
    // One copy index carries at most one typed source: never stack a shared object and an event.
    if (resp->held_copy_sources[resp->ncopy] || resp->held_event_sources[resp->ncopy]) return false;
    kernel_retain_response_shared(s);
    // Temporary internal placeholder: the encoder allocates the real guest handle only after the
    // whole Need/shape check, so a 0 here is never written to the guest.
    resp->copy_handles[resp->ncopy] = 0u;
    resp->held_copy_sources[resp->ncopy] = s;
    resp->ncopy++;
    return true;
}

bool ipc_return_native_event(IpcResp *resp, KEvent *ev) {
    if (!resp || !ev || resp->ncopy < 0 || resp->ncopy >= IPC_MAX_BUFS) return false;
    if (resp->held_copy_sources[resp->ncopy] || resp->held_event_sources[resp->ncopy]) return false;
    if (!kernel_retain_response_event(ev)) return false;  // wrong source: nothing retained, slot untouched
    // Same placeholder contract as the shared path: the encoder allocates the only Guest readable
    // handle after the Need/shape check, so a 0 here is never written to the guest.
    resp->copy_handles[resp->ncopy] = 0u;
    resp->held_event_sources[resp->ncopy] = ev;
    resp->ncopy++;
    return true;
}

// Every response exit runs this once over the whole fixed copy window, never over resp.ncopy: clear a
// typed slot before dropping its kernel hold, so a late error cannot release the same source twice, and
// a malformed or mixed response can neither miss a hold nor index past the arrays.  A slot carries at
// most one typed source, and a NULL slot releases nothing.
static void release_held_copy_sources(IpcResp *resp) {
    for (int i = 0; i < IPC_MAX_BUFS; i++) {
        KSharedMem *s = resp->held_copy_sources[i];
        KEvent *e = resp->held_event_sources[i];
        resp->held_copy_sources[i] = NULL;
        resp->held_event_sources[i] = NULL;
        if (s) kernel_release_response_shared(s);
        if (e) kernel_release_response_event(e);
    }
    resp->ncopy = 0;
}

static void release_objects(IpcResp *resp) {
    for (int i = 0; i < resp->nobjects; i++) service_release(resp->objects[i]);
    resp->nobjects = 0;
}

// The byte extent a successful response occupies in the declared buffer.  dom_objects < 0 means a
// non-domain response; otherwise it is the number of domain object IDs appended after the SFCO data.
static uint64_t response_need(int ncopy, int nmove_total, uint32_t data_size, int dom_objects) {
    uint32_t q_off = 8u;
    if (ncopy != 0 || nmove_total != 0) q_off += 4u + 4u * (uint32_t)(ncopy + nmove_total);
    uint32_t out_off = (q_off + 15u) & ~15u;
    if (dom_objects >= 0) out_off += 16u;
    return (uint64_t)out_off + 16u + data_size +
           (dom_objects > 0 ? 4u * (uint32_t)dom_objects : 0u);
}

// Close only the move handles this response created and never delivered.  The success path clears
// the tracking without closing anything, so pre-existing or already-delivered handles are untouched.
static void discard_fresh_handles(uint32_t *handles, int *n) {
    for (int i = 0; i < *n; i++) {
        if (!kernel_close_handle(handles[i]))
            LOG("[ipc] fresh response handle %x was already gone\n", handles[i]);
    }
    *n = 0;
}

// Remove exactly the domain object IDs this response published, then drop their service references
// outside g_klock.  An entry already closed by another request is not released twice.
static void discard_fresh_domain(Domain *d, Service **objs, uint32_t *ids, int *n) {
    Service *drop[IPC_MAX_BUFS];
    int ndrop = 0;
    if (!d || *n == 0) return;
    pthread_mutex_lock(&g_klock);
    for (int i = 0; i < *n; i++) {
        uint32_t id = ids[i];
        if (id < 256u && d->objs[id] == objs[i]) {
            d->objs[id] = NULL;
            drop[ndrop++] = objs[i];
        }
    }
    pthread_mutex_unlock(&g_klock);
    for (int i = 0; i < ndrop; i++) service_release(drop[i]);
    *n = 0;
}

static void discard_response_resources(Domain *d, uint32_t *handles, int *nh,
                                       Service **objs, uint32_t *ids, int *nd) {
    discard_fresh_handles(handles, nh);
    discard_fresh_domain(d, objs, ids, nd);
}

// ------------------------------------------------------------------ domain references (g_klock)
static void domain_release(Domain *d) {
    Service *drop[256] = {0};
    int n = 0;
    bool last = false;
    int left;
    if (!d) return;
    pthread_mutex_lock(&g_klock);
    left = --d->refs;
    if (left < 0) {
        pthread_mutex_unlock(&g_klock);
        FATAL("ipc: domain refcount underflow\n");
    }
    if (left == 0) {
        last = true;
        for (int i = 0; i < 256; i++) {
            if (d->objs[i]) {
                drop[n++] = d->objs[i];
                d->objs[i] = NULL;
            }
        }
    }
    pthread_mutex_unlock(&g_klock);
    if (last) {
        for (int i = 0; i < n; i++) service_release(drop[i]);
        free(d);
    }
}

// ------------------------------------------------------------------ typed session lifecycle
static uint32_t session_new_owned(Service *svc, Domain *domain) {
    KSession *k = calloc(1, sizeof *k);
    if (!k) FATAL("ipc: out of memory for a session\n");
    k->obj.type = KOBJ_SESSION;
    k->svc = svc;
    k->domain = domain;
    return kernel_new_handle(&k->obj);
}

static uint32_t session_new(Service *svc) {
    service_ref(svc);
    return session_new_owned(svc, NULL);
}

static void session_drop_refs(KSession *s) {
    Domain *d = NULL;
    Service *svc = NULL;
    pthread_mutex_lock(&g_klock);
    s->released = true;
    if (s->obj.holds == 0 && (s->domain || s->svc)) {
        d = s->domain;
        svc = s->svc;
        s->domain = NULL;
        s->svc = NULL;
    }
    pthread_mutex_unlock(&g_klock);
    if (d) domain_release(d);
    if (svc) service_release(svc);
}

// Called by kernel.c only when the last guest handle and every request hold are gone, and always after
// g_klock is released.  Service/Domain callbacks run here or in service_release, never under g_klock.
void ipc_session_release(KObject *o) {
    KSession *s;
    if (!o || o->type != KOBJ_SESSION) FATAL("ipc_session_release: not a session\n");
    s = (KSession *)o;
    pthread_mutex_lock(&g_klock);
    if (s->obj.refs != 0 || s->obj.holds != 0) {
        pthread_mutex_unlock(&g_klock);
        FATAL("ipc_session_release: live session\n");
    }
    pthread_mutex_unlock(&g_klock);
    session_drop_refs(s);
    free(s);
}

uint32_t ipc_connect_named_port(const char *name) {
    Service *svc;
    if (!name) return 0;
    svc = service_lookup(name);  // the SERVICE section is the only source of real named ports here
    if (!svc) {
        LOG("[ipc] ConnectToNamedPort('%s') has no HLE service\n", name);
        return 0;
    }
    return session_new(svc);
}

// ------------------------------------------------------------------ sm:
SERVICE("sm:", sm_handler) {
    // SM result domain, not Kernel R_NOT_FOUND (0xF201): that value blocks the original SDK's
    // conditional fallback, which accepts only (Result & 0x3fffff) == 0x1015 for this
    // service-not-registered result; any other non-zero result aborts.
    enum { SM_RESULT_SERVICE_NOT_REGISTERED = 0x1015u };
    (void)s;
    switch (req->cmd) {
    case 0: break;  // RegisterClient
    case 1: {  // GetServiceHandle(name)
        char name[9] = {0};
        if (req->data_size < 8) {
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        memcpy(name, req->data, 8);
        LOG("[sm] GetService %s\n", name);
        Service *target = service_lookup(name);
        if (!target) {
            resp->result = SM_RESULT_SERVICE_NOT_REGISTERED;  // valid SFCO service error, not a transport failure
            resp_size(resp, 4);
            break;
        }
        ipc_return_object(resp, target);
        break;
    }
    default:
        LOG("[sm] unknown cmd %u\n", req->cmd);
        resp->result = R_INVALID_ENUM;  // valid SFCO service error, never a default success
        resp_size(resp, 4);
    }
}

int ipc_handle_request(Cpu *c, uint32_t handle) {
    return ipc_handle_request_buffer(c, handle, c->tpidruro, IPC_TLS_SIZE);
}

int ipc_handle_request_buffer(Cpu *c, uint32_t handle, uint32_t guest, uint32_t size) {
    KObject *o;
    KSession *sess;
    IpcReq req = {0};
    IpcResp resp = {0};
    _Alignas(16) uint32_t msg[IPC_BUF_MAX / 4];
    uint8_t *msg8 = (uint8_t *)msg;
    int fail_result = R_INVALID_STATE;
    // Copy duplicates plus move handles: 8 copy + 8 move descriptors is the shape-checked maximum.
    uint32_t fresh_handles[2 * IPC_MAX_BUFS] = {0};
    int nfresh_handles = 0;
    Service *fresh_domain_objs[IPC_MAX_BUFS] = {0};
    uint32_t fresh_domain_ids[IPC_MAX_BUFS] = {0};
    int nfresh_domain = 0;

    (void)c;
    if (size < 16u || size > IPC_BUF_MAX || (size & 3u) != 0u) {
        LOG("[ipc] declared buffer size %x outside [0x10,0x%x] or unaligned\n", size, IPC_BUF_MAX);
        return R_INVALID_STATE;
    }
    memset(msg, 0, sizeof msg);
    mhgu_aot_result rr = mhgu_aot_read(guest, size, msg);
    if (rr.status != MHGU_AOT_OK) {
        LOG("[ipc] read %08x+%x failed: status %d platform %d\n", guest, size, (int)rr.status, rr.platform_error);
        return R_INVALID_ADDRESS;
    }

    o = kernel_session_acquire(handle);  // lookup + hold are atomic under g_klock
    if (!o) {
        LOG("[ipc] SendSyncRequest on bad handle %x\n", handle);
        return R_INVALID_HANDLE;
    }
    sess = (KSession *)o;
    pthread_mutex_lock(&g_klock);
    bool released = sess->released;
    Domain *dom_ptr = sess->domain;
    pthread_mutex_unlock(&g_klock);
    if (released) {
        kernel_session_release(o);
        return R_INVALID_HANDLE;
    }

    req.type = msg[0] & 0xFFFFu;
    if (req.type == 2u) {  // close request: release native refs when no request holds them; handle close frees
        session_drop_refs(sess);
        kernel_session_release(o);
        return R_OK_;
    }
    if (req.type != 4u && req.type != 5u && req.type != 6u && req.type != 7u) {
        LOG("[ipc] message type %u\n", req.type);
        fail_result = R_INVALID_STATE;
        goto fail;
    }

    int nx = (int)((msg[0] >> 16) & 0xFu), na = (int)((msg[0] >> 20) & 0xFu);
    int nb = (int)((msg[0] >> 24) & 0xFu);
    int nw = (int)((msg[0] >> 28) & 0xFu);
    uint32_t raw_words = msg[1] & 0x3FFu;
    uint32_t cflags = (msg[1] >> 10) & 0xFu;
    uint32_t off = 8u;

    if (nx > IPC_MAX_BUFS || na > IPC_MAX_BUFS || nb > IPC_MAX_BUFS) goto fail;
    if (nw != 0) {  // no W consumer in this slice: never skip the descriptors silently
        LOG("[ipc] unsupported raw W descriptors: nW=%d\n", nw);
        fail_result = R_INVALID_STATE;
        goto fail;
    }
    if (msg[1] & 0x80000000u) {
        uint32_t hd;
        if ((uint64_t)off + 4u > size) goto fail;
        hd = rd32(msg8 + off);
        off += 4u;
        if (hd & 1u) {
            // The eight bytes are consumed, but the guest's value is only a ClientProcessId
            // placeholder.  The trusted request PID is the kernel's single guest identity.
            if ((uint64_t)off + 8u > size) goto fail;
            req.pid = KERNEL_GUEST_PROCESS_ID;
            off += 8u;
        }
        req.ncopy = (int)((hd >> 1) & 0xFu);
        req.nmove = (int)((hd >> 5) & 0xFu);
        if (req.ncopy > IPC_MAX_BUFS || req.nmove > IPC_MAX_BUFS) goto fail;
        if ((uint64_t)off + 4u * (uint32_t)(req.ncopy + req.nmove) > size) goto fail;
        for (int i = 0; i < req.ncopy; i++) {
            req.copy_handles[i] = rd32(msg8 + off);
            off += 4u;
        }
        for (int i = 0; i < req.nmove; i++) {
            req.move_handles[i] = rd32(msg8 + off);
            off += 4u;
        }
    }
    if ((uint64_t)off + 8u * (uint32_t)nx > size) goto fail;
    for (int i = 0; i < nx; i++) {
        uint32_t w0 = rd32(msg8 + off), w1 = rd32(msg8 + off + 4u);
        req.x[i].addr = w1 | ((uint64_t)((w0 >> 12) & 0xFu) << 32) | ((uint64_t)((w0 >> 6) & 7u) << 36);
        req.x[i].size = w0 >> 16;
        if (!ipc_buf_valid(&req.x[i])) goto fail;
        off += 8u;
    }
    req.nx = nx;
    if ((uint64_t)off + 12u * (uint32_t)(na + nb) > size) goto fail;
    for (int i = 0; i < na; i++) {
        req.a[i].size = (uint64_t)rd32(msg8 + off) | ((uint64_t)((rd32(msg8 + off + 8u) >> 24) & 0xFu) << 32);
        req.a[i].addr = buf_addr(msg8 + off);
        if (!ipc_buf_valid(&req.a[i])) goto fail;
        off += 12u;
    }
    req.na = na;
    for (int i = 0; i < nb; i++) {
        req.b[i].size = (uint64_t)rd32(msg8 + off) | ((uint64_t)((rd32(msg8 + off + 8u) >> 24) & 0xFu) << 32);
        req.b[i].addr = buf_addr(msg8 + off);
        if (!ipc_buf_valid(&req.b[i])) goto fail;
        off += 12u;
    }
    req.nb = nb;

    uint32_t raw_off = off;
    uint64_t raw_end = (uint64_t)raw_off + (uint64_t)raw_words * 4u;
    uint32_t aligned_off = (uint32_t)(((uint64_t)raw_off + 15u) & ~15ull);
    if (raw_end > size) goto fail;
    if ((uint64_t)aligned_off > raw_end) goto fail;  // front alignment padding is inside the raw window
    if (cflags >= 2u) {
        int ncd = cflags == 2u ? 1 : (int)cflags - 2;
        if (ncd > IPC_MAX_BUFS) goto fail;
        if (raw_end + 8u * (uint64_t)ncd > size) goto fail;
        uint32_t cdesc_off = (uint32_t)raw_end;  // C descriptors stay at the real raw window end
        for (int i = 0; i < ncd; i++) {
            uint32_t a = rd32(msg8 + cdesc_off + 8u * (uint32_t)i);
            uint32_t b = rd32(msg8 + cdesc_off + 8u * (uint32_t)i + 4u);
            req.c[i].addr = a | ((uint64_t)(b & 0xFFFFu) << 32);
            req.c[i].size = b >> 16;
            if (!ipc_buf_valid(&req.c[i])) goto fail;
        }
        req.nc = ncd;
    }

    uint32_t payload_off = aligned_off;
    uint64_t cmif_end = raw_end;
    bool dom = false;
    Service *target = NULL;
    if (req.type == 4u || req.type == 6u) {
        if (dom_ptr) {
            dom = true;
            uint8_t dcmd;
            uint8_t nin;
            uint16_t dsize;
            if ((uint64_t)payload_off + 16u > raw_end) goto fail;
            dcmd = msg8[payload_off];
            nin = msg8[payload_off + 1u];
            dsize = rd16(msg8 + payload_off + 2u);
            req.domain_obj = rd32(msg8 + payload_off + 4u);
            if (nin > IPC_MAX_BUFS) goto fail;
            if ((uint64_t)payload_off + 16u + dsize + 4u * (uint32_t)nin > raw_end) goto fail;
            if (dcmd == 2u) {  // close one domain object
                Service *so = NULL;
                bool ok = false;
                pthread_mutex_lock(&g_klock);
                if (!sess->released && sess->domain == dom_ptr && req.domain_obj < 256u) {
                    so = dom_ptr->objs[req.domain_obj];
                    dom_ptr->objs[req.domain_obj] = NULL;
                    ok = true;
                }
                pthread_mutex_unlock(&g_klock);
                if (so) service_release(so);
                if (!ok) {
                    resp.result = R_INVALID_HANDLE;
                    resp_size(&resp, 4);
                }
                goto write_response;
            }
            cmif_end = (uint64_t)payload_off + 16u + dsize;
            req.ndomain_in = (int)nin;
            for (int i = 0; i < req.ndomain_in; i++)
                req.domain_in_objs[i] = rd32(msg8 + payload_off + 16u + dsize + 4u * (uint32_t)i);
            payload_off += 16u;
        }
        if ((uint64_t)payload_off + 16u > cmif_end) goto fail;
        if (memcmp(msg8 + payload_off, "SFCI", 4) != 0) {
            LOG("[ipc] bad SFCI magic on %s\n", (sess->svc && sess->svc->name) ? sess->svc->name : "?");
            goto fail;
        }
        req.cmd = rd32(msg8 + payload_off + 8u);
        req.data = msg8 + payload_off + 16u;
        // Data begins after the front padding and the 16-byte CMIF header (32 with a DomainHeader).
        // A domain request's data ends at DomainHeader + 16 + dsize: the nin input IDs stored after
        // that point are not service data.  A plain request ends at the raw window end, never the
        // padded declared buffer size.
        req.data_size = (uint32_t)(cmif_end - ((uint64_t)payload_off + 16u));
        pthread_mutex_lock(&g_klock);
        if (sess->released || (dom && sess->domain != dom_ptr)) {
            pthread_mutex_unlock(&g_klock);
            fail_result = R_INVALID_HANDLE;
            goto fail;
        }
        if (dom) {
            target = req.domain_obj < 256u ? dom_ptr->objs[req.domain_obj] : NULL;
        } else {
            target = sess->svc;
        }
        if (target) service_ref_locked(target);
        pthread_mutex_unlock(&g_klock);
        if (!target) {
            LOG("[ipc] domain object %u missing\n", req.domain_obj);
            fail_result = R_INVALID_HANDLE;
            goto fail;
        }
        if (ENV("MHGU_TRACE_IPC")) LOG("[ipc] %s cmd %u\n", target->name, req.cmd);
        // Bounded trace: which service/cmd entered and whether the handler returned.  A request whose
        // enter has no exit is the request the guest never got an answer for.
        if (g_ipc_trace_in < 240u) {
            g_ipc_trace_in++;
            trace_event("ipc %s cmd %u enter", target->name, req.cmd);
        }
        target->handler(target, &req, &resp);
        if (g_ipc_trace_out < 240u) {
            g_ipc_trace_out++;
            trace_event("ipc %s cmd %u exit", target->name, req.cmd);
        }
        service_release(target);
    } else {
        if ((uint64_t)payload_off + 12u > raw_end) goto fail;
        req.cmd = rd32(msg8 + payload_off + 8u);
        switch (req.cmd) {
        case 0: {  // ConvertCurrentObjectToDomain
            if (response_need(0, 0, 4, -1) > size) {
                LOG("[ipc] domain conversion response does not fit declared buffer %x\n", size);
                goto fail;  // before calloc or any session/domain state change
            }
            Domain *d = calloc(1, sizeof *d);
            if (!d) {
                resp.failed = true;
                break;
            }
            d->refs = 1;
            pthread_mutex_lock(&g_klock);
            if (sess->released || sess->domain || !sess->svc) {
                pthread_mutex_unlock(&g_klock);
                free(d);
                resp.result = R_INVALID_STATE;
                resp_size(&resp, 4);
                break;
            }
            sess->domain = d;
            d->objs[1] = sess->svc;
            service_ref_locked(sess->svc);
            pthread_mutex_unlock(&g_klock);
            wr32(resp.data, 1);
            resp_size(&resp, 4);
            break;
        }
        case 2: case 4: {  // CloneCurrentObject(Ex)
            Domain *d;
            Service *svc;
            uint32_t nh;
            if (resp.nmove >= IPC_MAX_BUFS) {
                resp.result = R_OUT_OF_RESOURCE;
                resp_size(&resp, 4);
                break;
            }
            if (response_need(resp.ncopy, resp.nmove + 1, resp.data_size, -1) > size) {
                LOG("[ipc] clone response does not fit declared buffer %x\n", size);
                goto fail;  // before any session or reference is created for the clone
            }
            pthread_mutex_lock(&g_klock);
            if (sess->released || !sess->svc) {
                pthread_mutex_unlock(&g_klock);
                resp.result = R_INVALID_HANDLE;
                resp_size(&resp, 4);
                break;
            }
            d = sess->domain;
            svc = sess->svc;
            if (d) d->refs++;
            service_ref_locked(svc);
            pthread_mutex_unlock(&g_klock);
            nh = session_new_owned(svc, d);
            fresh_handles[nfresh_handles++] = nh;
            resp.move_handles[resp.nmove++] = nh;
            break;
        }
        case 3:  // QueryPointerBufferSize
            wr16(resp.data, 0x8000);
            resp_size(&resp, 4);
            break;
        default:
            LOG("[ipc] control cmd %u\n", req.cmd);
            resp.result = R_INVALID_ENUM;
            resp_size(&resp, 4);
        }
    }

write_response:;
    if (resp.failed) {
        release_objects(&resp);
        discard_response_resources(dom_ptr, fresh_handles, &nfresh_handles,
                                   fresh_domain_objs, fresh_domain_ids, &nfresh_domain);
        release_held_copy_sources(&resp);
        kernel_session_release(o);
        return R_INVALID_STATE;
    }
    if (resp.ncopy > IPC_MAX_BUFS || resp.nmove > IPC_MAX_BUFS || resp.nobjects > IPC_MAX_BUFS ||
        resp.data_size > sizeof resp.data) {
        LOG("[ipc] response shape out of bounds\n");
        fail_result = R_INVALID_STATE;
        goto fail;
    }
    int out_objects = dom ? resp.nobjects : 0;
    int move_total = resp.nmove + (dom ? 0 : resp.nobjects);
    if (move_total > IPC_MAX_BUFS) {
        LOG("[ipc] too many move handles\n");
        fail_result = R_OUT_OF_RESOURCE;
        goto fail;
    }
    uint64_t payload_words = 4u + (resp.data_size + 3u) / 4u;
    if (dom) payload_words += 4u + (uint32_t)out_objects;
    uint64_t raw_size64 = payload_words + 4u;
    if (raw_size64 > 0x3FFu) {
        LOG("[ipc] response raw size %llu exceeds HIPC field\n", (unsigned long long)raw_size64);
        fail_result = R_INVALID_STATE;
        goto fail;
    }
    int has_handles = resp.ncopy || move_total;
    uint64_t need = response_need(resp.ncopy, move_total, resp.data_size, dom ? out_objects : -1);
    if (need > size) {
        LOG("[ipc] response %llu bytes does not fit declared buffer %x\n", (unsigned long long)need, size);
        fail_result = R_INVALID_STATE;
        goto fail;
    }

    uint32_t domain_out[8] = {0};
    if (dom) {
        int ids[8];
        pthread_mutex_lock(&g_klock);
        if (sess->released || sess->domain != dom_ptr) {
            pthread_mutex_unlock(&g_klock);
            fail_result = R_INVALID_HANDLE;
            goto fail;
        }
        for (int i = 0; i < out_objects; i++) {
            int id = 1;
            for (;;) {
                bool used = false;
                if (id >= 256) {
                    pthread_mutex_unlock(&g_klock);
                    LOG("[ipc] domain object table full\n");
                    fail_result = R_OUT_OF_RESOURCE;
                    goto fail;
                }
                for (int j = 0; j < i; j++) if (ids[j] == id) used = true;
                if (!used && !dom_ptr->objs[id]) break;
                id++;
            }
            ids[i] = id;
        }
        for (int i = 0; i < out_objects; i++) {
            dom_ptr->objs[ids[i]] = resp.objects[i];
            domain_out[i] = (uint32_t)ids[i];
            fresh_domain_ids[i] = (uint32_t)ids[i];
            fresh_domain_objs[i] = resp.objects[i];
        }
        nfresh_domain = out_objects;
        pthread_mutex_unlock(&g_klock);
        resp.nobjects = 0;
    } else if (resp.nobjects != 0) {
        for (int i = 0; i < resp.nobjects; i++) {
            Service *obj = resp.objects[i];
            uint32_t nh;
            resp.objects[i] = NULL;
            nh = session_new_owned(obj, NULL);
            fresh_handles[nfresh_handles++] = nh;
            resp.move_handles[resp.nmove++] = nh;
        }
        resp.nobjects = 0;
    }

    /* Copy descriptors name a response-held native event, a response-held native shared object, or a
     * legacy numeric shared handle the service holds.  After the whole response shape and Need are known
     * to fit, give the guest its own reference: a held source exports a fresh guest handle from that same
     * object (capacity was checked above, so no copy exists before this point), while the legacy path
     * keeps kernel_duplicate_handle.  A slot with both typed sources is an illegal double source and
     * fails without picking a type for it; neither typed pointer is ever cast to the other.  Only this
     * response's value changes; the copy descriptor opcode and the source are untouched.  A failure takes
     * the common fail path, which reclaims the copies made so far plus any just-published domain objects
     * and releases the response holds once, before anything is written to the guest. */
    for (int i = 0; i < resp.ncopy; i++) {
        uint32_t dup = 0;
        uint32_t dr;
        if (resp.held_copy_sources[i] != NULL && resp.held_event_sources[i] != NULL) {
            LOG("[ipc] copy slot %d names both a shared object and an event\n", i);
            fail_result = R_INVALID_STATE;  // illegal double source: no type is guessed
            goto fail;
        }
        if (resp.held_event_sources[i] != NULL)
            dr = kernel_allocate_guest_handle_from_held_event(resp.held_event_sources[i], &dup);
        else if (resp.held_copy_sources[i] != NULL)
            dr = kernel_allocate_guest_handle_from_held_shared(resp.held_copy_sources[i], &dup);
        else
            dr = kernel_duplicate_handle(resp.copy_handles[i], &dup);
        if (dr != R_OK_) {
            LOG("[ipc] copy descriptor %x export failed: %x\n", resp.copy_handles[i], dr);
            fail_result = (int)dr;  // the specific KernelResult: a non-zero transport failure
            goto fail;
        }
        resp.copy_handles[i] = dup;
        fresh_handles[nfresh_handles++] = dup;
    }

    memset(msg, 0, size);
    uint32_t *w = msg;
    int ndomain_out = dom ? out_objects : 0;
    uint32_t raw_size = (uint32_t)raw_size64;
    w[0] = 0;
    w[1] = raw_size | (has_handles ? 0x80000000u : 0u);
    uint32_t q = 8u;
    if (has_handles) {
        wr32(msg8 + q, (uint32_t)((resp.ncopy << 1) | (move_total << 5)));
        q += 4u;
        for (int i = 0; i < resp.ncopy; i++) {
            wr32(msg8 + q, resp.copy_handles[i]);
            q += 4u;
        }
        for (int i = 0; i < move_total; i++) {
            wr32(msg8 + q, resp.move_handles[i]);
            q += 4u;
        }
    }
    uint32_t out = (q + 15u) & ~15u;
    if (dom) {
        wr32(msg8 + out, (uint32_t)ndomain_out);
        out += 16u;
    }
    memcpy(msg8 + out, "SFCO", 4);
    wr32(msg8 + out + 4u, 0);
    wr32(msg8 + out + 8u, resp.result);
    wr32(msg8 + out + 12u, 0);
    memcpy(msg8 + out + 16u, resp.data, resp.data_size);
    if (dom) {
        uint32_t data_words = (resp.data_size + 3u) / 4u;
        for (int i = 0; i < ndomain_out; i++)
            wr32(msg8 + out + 16u + 4u * data_words + 4u * (uint32_t)i, domain_out[i]);
    }
    rr = mhgu_aot_write(guest, size, msg);
    if (rr.status != MHGU_AOT_OK) {
        LOG("[ipc] write %08x+%x failed: status %d platform %d\n", guest, size, (int)rr.status, rr.platform_error);
        // A failed write delivers nothing: close only the fresh handles/IDs created for it.  The
        // possibly partial guest bytes are not rolled back and the response is invalid.
        discard_response_resources(dom_ptr, fresh_handles, &nfresh_handles,
                                   fresh_domain_objs, fresh_domain_ids, &nfresh_domain);
        release_held_copy_sources(&resp);
        kernel_session_release(o);
        return R_INVALID_ADDRESS;
    }
    // The response is delivered: these new handles/IDs are now the guest's, so nothing is closed.
    // The response holds end here; the fresh guest refs keep each exported shared object alive.
    nfresh_handles = 0;
    nfresh_domain = 0;
    release_held_copy_sources(&resp);
    kernel_session_release(o);
    return R_OK_;

fail:
    release_objects(&resp);
    discard_response_resources(dom_ptr, fresh_handles, &nfresh_handles,
                               fresh_domain_objs, fresh_domain_ids, &nfresh_domain);
    release_held_copy_sources(&resp);
    kernel_session_release(o);
    return fail_result;
}
