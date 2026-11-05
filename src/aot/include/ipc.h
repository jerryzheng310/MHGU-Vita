// HIPC / CMIF message handling for HLE services.
#pragma once
#include "kernel.h"

typedef struct {
    uint64_t addr, size;  // guest address (32-bit process: fits in 32 bits)
} IpcBuf;

typedef struct IpcReq {
    uint32_t type;      // 4 = request, 5 = control, 2 = close, 6/7 = with context
    uint32_t cmd;
    const uint8_t *data;  // payload after the SFCI header
    uint32_t data_size;
    uint64_t pid;
    uint32_t copy_handles[8], move_handles[8];
    int ncopy, nmove;
    IpcBuf x[8], a[8], b[8], c[8];
    int nx, na, nb, nc;
    uint32_t domain_obj;
    uint32_t domain_in_objs[8];
    int ndomain_in;
} IpcReq;

typedef struct Service Service;

typedef struct IpcResp {
    uint32_t result;
    uint8_t data[0x200];
    uint32_t data_size;
    uint32_t copy_handles[8], move_handles[8];
    int ncopy, nmove;
    // Native-only source holds for copy descriptors (not part of the guest wire format).  A non-NULL
    // entry in either parallel array is a real object this response keeps alive until the encoder
    // exports a fresh guest handle or every failure path releases it; one copy index carries at most
    // one typed source (shared map or native event), and copy_handles[] stays a temporary placeholder.
    KSharedMem *held_copy_sources[8];
    KEvent *held_event_sources[8];
    Service *objects[8];
    int nobjects;
    bool failed;  // malformed request or response encode failure: no legal SFCO response
} IpcResp;

typedef void (*ServiceHandler)(Service *s, IpcReq *req, IpcResp *resp);

struct Service {
    const char *name;
    ServiceHandler handler;
    void *state;
    int refs;
    void (*on_close)(Service *s);
};

typedef struct {
    Service *objs[256];
    int refs;  // sessions sharing this domain; last release drops every objs[] reference
} Domain;

typedef struct {
    KObject obj;
    Service *svc;
    Domain *domain;
    bool released;  // a close request was seen; svc/domain drop is deferred until holds are gone
} KSession;

// payload helpers
#define IN(type, off) (*(const type *)(req->data + (off)))
#define OUT(type, off) (*(type *)(resp->data + (off)))
static inline void resp_size(IpcResp *resp, uint32_t n) { if (n > resp->data_size) resp->data_size = n; }

// Buffers may be sent as a pair (auto-select): use whichever one is non-empty.  Their addr/size stay guest
// addresses: a handler copies through mhgu_aot_read/write or an explicit borrow, never BUFP/G2H.
static inline IpcBuf *out_buf(IpcReq *req, int i) {
    if (i < req->nb && req->b[i].size) return &req->b[i];
    if (i < req->nc && req->c[i].size) return &req->c[i];
    return i < req->nb ? &req->b[i] : i < req->nc ? &req->c[i] : NULL;
}
static inline IpcBuf *in_buf(IpcReq *req, int i) {
    if (i < req->na && req->a[i].size) return &req->a[i];
    if (i < req->nx && req->x[i].size) return &req->x[i];
    return i < req->na ? &req->a[i] : i < req->nx ? &req->x[i] : NULL;
}

Service *service_new(const char *name, ServiceHandler h, void *state);
Service *service_lookup(const char *name);
void ipc_return_object(IpcResp *resp, Service *s);
/* Native response copy descriptor for a shared object the handler already owns: capacity-check first,
 * take one kernel response hold, and append a temporary copy slot whose guest handle is allocated only
 * by the encoder after the Need/shape check.  false: full response or NULL, nothing was retained. */
bool ipc_return_shared_memory(IpcResp *resp, KSharedMem *s);
/* The typed event counterpart: resp/ev are required and the caller must still own a real producer or
 * live hold on ev; capacity and slot-type are checked before one kernel response hold is taken, and the
 * slot carries the KEvent* itself - never a numeric readable handle and never a KSharedMem cast.  The
 * encoder publishes the one fresh Guest readable handle after its own Need/shape check.  false: full
 * response, NULL, a non-native-readable event, an object with no live hold, or an occupied copy slot,
 * and nothing was retained. */
bool ipc_return_native_event(IpcResp *resp, KEvent *ev);
int ipc_handle_request(Cpu *c, uint32_t handle);
int ipc_handle_request_buffer(Cpu *c, uint32_t handle, uint32_t guest, uint32_t size);

typedef struct { const char *name; ServiceHandler handler; } ServiceDef;
#define SVC_CAT2(a, b) a##b
#define SVC_CAT(a, b) SVC_CAT2(a, b)
#if defined(__ELF__)
#define SERVICE_SECTION "services"  // ELF: the section ipc.c brackets with __start/__stop
#else
#define SERVICE_SECTION ".svc$m"  // between the .svc$a / .svc$z markers in runtime/ipc.c
#endif
#define SERVICE(sname, fn)                                                                  \
    static void fn(Service *s, IpcReq *req, IpcResp *resp);                                 \
    __attribute__((used, section(SERVICE_SECTION))) static const ServiceDef                 \
        SVC_CAT(svc_def_, __LINE__) = {sname, fn};                                          \
    static void fn(Service *s, IpcReq *req, IpcResp *resp)
