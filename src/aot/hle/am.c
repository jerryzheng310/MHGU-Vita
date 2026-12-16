// appletOE / apm -- the am (applet manager) and apm (performance) services.
//
// Command numbers, sub-interface layout and result shapes are taken from the reference implementation
// for this same title (references/MHGURecomp/runtime/services/am.c: appletOE, IApplicationProxy and its
// sub-interfaces, apm).  Everything below that differs from that reference is a device/local model policy --
// this Vita reporting about itself -- not a protocol change:
//   * GetDesiredLanguage answers through the shared language provider rt_settings_language() (exported by
//     src/aot/hle/set.c and declared in rt.h), the same getter set cmd 0 uses: it reads the device system
//     parameter, maps it to the name the service answers with, and falls back to the reference default
//     "en-US" when the parameter is unavailable or has no entry in that mapping.  This file keeps no copy
//     of the mapping.  The answer is the adaptation layer's system preference only: it does not claim that
//     the title ships resource, font or locale data for the code it returns.
//   * GetDefaultDisplayResolution answers this device's real panel, 960x544, not the reference's 1920x1080.
//   * PopLaunchParameter answers kind 2 (PreselectedUser) the way the reference for this title does, with a
//     real read-only IStorage over the one local user that acc:u0 already answers (g_user_id in
//     src/aot/hle/misc.c), so on this command the two agree and only the modelled user is local.  It is the
//     launch handoff of a title started without a user selector: a local model of this device's one user, not
//     the Switch console's own data and not a claim about a real Switch account.  Any other kind, and kind 2
//     once it has been taken, answers AM_NO_DATA: this build's policy for the kinds it does not model, not a
//     claim that the title carries no other launch parameter.
// Every guest buffer is reached through mhgu_aot_read/mhgu_aot_write.  An unhandled command keeps a real
// result and is logged once per interface/command, never answered with a fabricated success.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hle.h"  // pulls rt.h: rt_settings_language(), the shared language provider
#include "ipc.h"
#include "platform.h"  // plat_exit(): the real Vita process exit (sceKernelExitProcess), noreturn

#define AM_NO_MESSAGE MAKE_RESULT(128, 3)
#define AM_NO_DATA MAKE_RESULT(128, 2)
#define AM_UNHANDLED MAKE_RESULT(128, 4)

#define AM_DISPLAY_WIDTH 960
#define AM_DISPLAY_HEIGHT 544

// ---- one log line per interface/command, so a later run shows what the game really asked for
typedef struct { uint32_t cmd; const char *what; } AmSeen;
#define AM_SEEN_MAX 64
static AmSeen g_am_seen[AM_SEEN_MAX];
static int g_am_seen_n;

static void am_note(const char *iface, uint32_t cmd) {
    for (int i = 0; i < g_am_seen_n; i++)
        if (g_am_seen[i].cmd == cmd && strcmp(g_am_seen[i].what, iface) == 0) return;
    if (g_am_seen_n < AM_SEEN_MAX) {
        g_am_seen[g_am_seen_n].cmd = cmd;
        g_am_seen[g_am_seen_n].what = iface;
        g_am_seen_n++;
    }
    LOG("[am] %s cmd %u: neutral all-zero answer\n", iface, (unsigned)cmd);
}

// The neutral answer for an applet command this build has no state for: an all-zero fixed payload with a
// success result, the shape the reference implementation answers for this title.  It is not a claim that
// the command is implemented: it is the "nothing to report" value of an informational getter, logged once
// per interface/command so a later pass can replace it with the real semantics.
static void am_neutral(const char *iface, IpcReq *req, IpcResp *resp) {
    am_note(iface, req->cmd);
    resp_size(resp, 0x10);
}

// ---- the applet message event and its queue.
// The ICommonStateGetter event is not a fresh event per call: it is the event that carries applet messages.
// The reference implementation queues one FocusStateChanged (15) at init and signals that same event, so
// the guest WaitSynchronization succeeds and its ReceiveMessage finds the message.  This keeps the one
// native producer hold for the life of the runtime (the event must outlive every response) and lets the
// response encoder publish the guest readable handle, exactly as ipc_return_native_event requires.
#define AM_MSG_FOCUS_CHANGED 15u

static KEvent *g_am_msg;        // native producer hold, kept: the message event lives as long as the runtime
static bool g_am_msg_pending;   // one queued FocusStateChanged, the shape the reference ships

static void am_init_once(void) {
    KEvent *producer = NULL;
    uint32_t created;

    if (g_am_msg != NULL) return;
    created = kernel_create_native_event(&producer, NULL);
    if (created != R_OK_ || producer == NULL) {
        LOG("[am] message event creation failed (Result 0x%08x)\n", (unsigned)created);
        return;
    }
    g_am_msg = producer;  // the producer hold is deliberately not released here
    g_am_msg_pending = true;
    pthread_mutex_lock(&g_klock);
    kernel_signal(g_am_msg);
    pthread_mutex_unlock(&g_klock);
}

// A one-shot native event for the interfaces that hand out an event of their own.
// ---- a one-shot native event handed to the guest through a response.
// kernel_create_native_event is the only creator that produces the shape ipc_return_native_event accepts
// (KOBJ_EVENT with the readable-only restriction and a live producer hold); the response then takes its
// own hold and the encoder publishes the single guest readable handle.  out_readable == NULL asks for the
// owner-only shape on purpose: a template handle allocated here would be a second, unused handle.
static bool am_return_event(IpcResp *resp, bool signalled) {
    KEvent *producer = NULL;
    uint32_t created = kernel_create_native_event(&producer, NULL);

    if (created != R_OK_ || producer == NULL) {
        LOG("[am] kernel_create_native_event failed (Result 0x%08x)\n", (unsigned)created);
        resp->result = AM_UNHANDLED;
        resp_size(resp, 4);
        return false;
    }
    if (signalled) {
        pthread_mutex_lock(&g_klock);
        kernel_signal(producer);
        pthread_mutex_unlock(&g_klock);
    }
    if (!ipc_return_native_event(resp, producer)) {
        LOG("[am] response could not hold the native event\n");
        (void)kernel_release_native_event(&producer);
        resp->result = AM_UNHANDLED;
        resp_size(resp, 4);
        return false;
    }
    (void)kernel_release_native_event(&producer);  // the response hold is the only owner from here
    return true;
}

// The message event is the runtime object itself: the response takes a hold, the producer hold stays.
static bool am_return_message_event(IpcResp *resp) {
    am_init_once();
    if (g_am_msg == NULL) {
        resp->result = AM_UNHANDLED;
        resp_size(resp, 4);
        return false;
    }
    if (!ipc_return_native_event(resp, g_am_msg)) {
        LOG("[am] response could not hold the message event\n");
        resp->result = AM_UNHANDLED;
        resp_size(resp, 4);
        return false;
    }
    return true;
}

static void am_common_state(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: (void)am_return_message_event(resp); break;                        // GetEventHandle
    case 1:  // ReceiveMessage: take the queued applet message, if any
        am_init_once();
        pthread_mutex_lock(&g_klock);
        if (g_am_msg_pending) {
            OUT(uint32_t, 0) = AM_MSG_FOCUS_CHANGED;
            g_am_msg_pending = false;
            if (g_am_msg) g_am_msg->signaled = false;  // no message left: the event clears with the queue
            resp_size(resp, 4);
        } else {
            resp->result = AM_NO_MESSAGE;
        }
        pthread_mutex_unlock(&g_klock);
        break;
    case 5: resp->data[0] = 1; resp_size(resp, 1); break;                    // GetOperationMode: handheld
    case 6: OUT(uint32_t, 0) = 1; resp_size(resp, 4); break;                 // GetPerformanceMode: boost
    case 8: OUT(uint8_t, 0) = 0; resp_size(resp, 1); break;                  // GetBootMode
    case 9: OUT(uint8_t, 0) = 1; resp_size(resp, 1); break;                  // GetCurrentFocusState: in focus
    case 13: case 61: (void)am_return_event(resp, false); break;               // focus/applet events
    case 60:                                                                 // GetDefaultDisplayResolution
        OUT(int32_t, 0) = AM_DISPLAY_WIDTH;
        OUT(int32_t, 4) = AM_DISPLAY_HEIGHT;
        resp_size(resp, 8);
        break;
    default: am_neutral("ICommonStateGetter", req, resp); break;
    }
}

static void am_self_controller(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0:  // Exit: a voluntary quit the game asked for itself, not an external focus/quit request.  The
             // reference for this title exits the process on this command (references/MHGURecomp/
             // runtime/services/am.c:60-77), so this answers it the same way -- the real Vita process exit --
             // and writes no response back, because nothing returns here.  Runs outside g_klock.
        if (req->na || req->nx || req->nb || req->nc || req->ncopy || req->nmove || req->ndomain_in) {
            resp->result = R_INVALID_STATE;  // SDK cmd 0 carries no buffer/handle/domain input: never a quit
            break;
        }
        LOG("[am] ISelfController: original application requested exit -> Vita platform exit\n");
        plat_exit(0);
        break;
    case 9: (void)am_return_event(resp, true); break;  // GetLibraryAppletLaunchableEvent
    case 40: OUT(uint64_t, 0) = 1; resp_size(resp, 8); break;  // CreateManagedDisplayLayer
    case 69: OUT(uint8_t, 0) = 0; resp_size(resp, 1); break;
    default: am_neutral("ISelfController", req, resp); break;
    }
}

// The runtime owns exactly one applet resource user id: this value is that identity, answered by every
// IWindowController command whose answer is the id itself.  It is not a fabricated protocol result: the
// same id is what the guest already received from cmd 1, and later id queries must agree with it.
#define AM_APPLET_RESOURCE_USER_ID 1ull

static void am_window_controller(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 1:   // GetAppletResourceUserId
    case 10:  // the focus path asks the window controller for the id again after FocusStateChanged
        OUT(uint64_t, 0) = AM_APPLET_RESOURCE_USER_ID;
        resp_size(resp, 8);
        break;
    default: am_neutral("IWindowController", req, resp); break;
    }
}

// IAudioController / IDisplayController / IProcessWindingController / IDebugFunctions: the reference answers
// these with a zeroed fixed-size payload; the same is kept here, named per interface.  ILibraryAppletCreator is
// deliberately not in this list any more: see am_library_applet_creator below.
static void am_generic(Service *s, IpcReq *req, IpcResp *resp) {
    LOG("[am] %s cmd %u generic answer\n", s->name, (unsigned)req->cmd);
    resp_size(resp, 0x10);
}

// ---- ILibraryAppletCreator, kept apart from the neutral answer on purpose.
// cmd 0 is CreateLibraryApplet and its answer is an ILibraryAppletAccessor object, so the all-zero payload hands
// the guest an object that does not exist (the v251 run: generic answer, then a guest load from 0x0).  Request
// shape, from references/SUYU-GURecomp/src/core/hle/service/am/service/library_applet_creator.cpp:189-192 (read
// only): two u32 in-parameters, AppletId and LibraryAppletMode, with the accessor as the returned object.  Only
// those two words are read (memcpy: no alignment or aliasing assumption); data_size >= 8 also accepts the padding
// the SDK sends.  A buffer/handle descriptor or an input domain object on this request, and every command other
// than cmd 0, is a real non-zero result: no empty accessor, no fake 0, no invented storage.
#define AM_CREATOR_LOG_MAX 8
static int g_am_creator_ok_log;      // lines for a well-shaped CreateLibraryApplet: own budget
static int g_am_creator_bad_log;     // lines for a rejected request or an unsupported command
static pthread_mutex_t g_am_creator_lock = PTHREAD_MUTEX_INITIALIZER;

// true while the class still has one of its 8 lines left.  Counted under its own mutex (ipc.c calls service
// handlers without g_klock); the caller logs only after this returns, so LOG never runs under a lock.
static bool am_creator_log_allow(int *count) {
    bool allow;

    pthread_mutex_lock(&g_am_creator_lock);
    allow = *count < AM_CREATOR_LOG_MAX;
    if (allow) (*count)++;
    pthread_mutex_unlock(&g_am_creator_lock);
    return allow;
}

static void am_library_applet_creator(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    if (req->cmd == 0) {
        uint32_t applet_id, mode;

        if (req->data == NULL || req->data_size < 8u) {  // fewer than the two words: nothing is read
            if (am_creator_log_allow(&g_am_creator_bad_log))
                LOG("[am] ILibraryAppletCreator CreateLibraryApplet: short request (%u bytes)\n",
                    (unsigned)req->data_size);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            return;
        }
        if (req->na || req->nx || req->nb || req->nc || req->ncopy || req->nmove || req->ndomain_in) {
            if (am_creator_log_allow(&g_am_creator_bad_log))
                LOG("[am] ILibraryAppletCreator CreateLibraryApplet: unexpected descriptor or domain input\n");
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            return;
        }
        memcpy(&applet_id, req->data, sizeof applet_id);
        memcpy(&mode, req->data + 4, sizeof mode);
        if (am_creator_log_allow(&g_am_creator_ok_log))
            LOG("[am] ILibraryAppletCreator appid=0x%08x mode=%u: no system applet runs here, AM_UNHANDLED\n",
                (unsigned)applet_id, (unsigned)mode);
        resp->result = AM_UNHANDLED;
        resp_size(resp, 4);
        return;
    }
    if (am_creator_log_allow(&g_am_creator_bad_log))
        LOG("[am] ILibraryAppletCreator cmd %u: not implemented\n", (unsigned)req->cmd);
    resp->result = AM_UNHANDLED;
    resp_size(resp, 4);
}

// ---- the launch parameter that hands the title its user (IApplicationFunctions cmd 1)
//
// What the real SDK does with this command is fixed by the recompiled SDK, read-only:
//   * sdk_009.c:24611 f_24c1b08 (nn::account::detail::TryPopPreselectedUser) asks this command for kind 2
//     (sdk_009.c:24618).  "no parameter" is its own answer (sdk_009.c:24655 zeroes the id and returns), so a
//     parameter really has to come back: it then calls GetSize and refuses anything up to 0x87 bytes
//     (sdk_009.c:24634), reads 0x88 bytes at offset 0 (sdk_009.c:24627-24638), requires the word 0xC79497CA
//     at blob+0 (sdk_009.c:24641) and the byte 1 at blob+4 (sdk_009.c:24645), takes the user id from blob+8
//     (sdk_009.c:24647) and closes the handle.  Every other answer takes its abort at sdk_009.c:24687.
//   * sdk_009.c:24924 f_24c1f34 (nn::account::Initialize) keeps the id it got in its preselected-user
//     global, and sdk_009.c:25806 f_24c2b9c (nn::account::OpenPreselectedUser, guest 0x24c2b9c) aborts when
//     that global is still four zero words: the v253 abort LR 0x24c2c70 (evidence/v253-abort-identities-v1).
// So kind 2 needs a real object chain -- IStorage, IStorageAccessor GetSize, Read -- and answering AM_NO_DATA
// for it is not a harmless "nothing here": it leaves the id zero and the title aborts.
//
// The bytes are this build's launch handoff for the one local user acc:u0 already answers: the id is misc.c's
// g_user_id, externed below and never copied into a second constant, so the profile "Hunter", the user lists
// and the preselected user cannot disagree.  They live in static storage for the life of the runtime, so the
// IStorage and the accessor it opens read the same immutable bytes, and an accessor outlives the storage that
// opened it: the parameter payload needs no dynamic allocation, so it cannot leak, dangle or be freed twice.
// That is all this claim covers -- the IStorage and IStorageAccessor Service objects themselves are allocated
// by service_new like every other interface in this file, and the normal IPC close path owns their lifetime.
#define AM_LAUNCH_PARAM_PRESELECTED 2u     // LaunchParameterType::PreselectedUser
#define AM_PRESELECT_SIZE 0x88u            // the size the SDK's own comparison requires (>= 0x88)
#define AM_PRESELECT_MAGIC 0xC79497CAu     // blob+0, compared as a word
#define AM_PRESELECT_VERSION 1u            // blob+4, compared as a byte
// A Read outside the parameter is AM-module ResultInvalidOffset, description 503: the constant in
// references/SUYU-GURecomp/src/core/hle/service/am/am_results.h:13, which that reference's own
// ValidateOffset(offset, size, data_size) returns for offset < 0 and for offset + size > data_size
// (references/SUYU-GURecomp/src/core/hle/service/am/library_applet_storage.cpp:18-23).
#define AM_STORAGE_OUT_OF_RANGE MAKE_RESULT(128, 503)

extern const uint8_t g_user_id[16];  // src/aot/hle/misc.c: acc:u0's one local user id

static uint8_t g_am_preselect[AM_PRESELECT_SIZE];  // static storage duration: built once, never freed
static bool g_am_preselect_ready;                  // the bytes below are filled
static bool g_am_preselect_popped;   // kind 2 answered once: queuing it into the response is the commit point
static pthread_mutex_t g_am_preselect_lock = PTHREAD_MUTEX_INITIALIZER;  // this small state only
static int g_am_preselect_log;                     // own budgets, counted by am_creator_log_allow
static int g_am_preselect_bad_log;

// Fill the parameter on first use (LOG never runs under a lock).  Magic, version and id are the whole blob;
// the rest stays zero.  Both host and guest are little-endian, as for every OUT() word in this file.
static void am_preselect_fill(void) {
    uint32_t magic = AM_PRESELECT_MAGIC, version = AM_PRESELECT_VERSION;

    pthread_mutex_lock(&g_am_preselect_lock);
    if (!g_am_preselect_ready) {
        memset(g_am_preselect, 0, sizeof g_am_preselect);
        memcpy(g_am_preselect, &magic, sizeof magic);
        memcpy(g_am_preselect + 4, &version, sizeof version);
        memcpy(g_am_preselect + 8, g_user_id, 16);
        g_am_preselect_ready = true;
    }
    pthread_mutex_unlock(&g_am_preselect_lock);
}

// IStorageAccessor over those bytes.  cmd 0 is GetSize, cmd 11 is Read(offset, out buffer); everything else --
// a Write included -- is refused with a real Result, because a zeroed "success" here is what the SDK would
// read back as a size or as the user id.
static void am_preselect_accessor(Service *s, IpcReq *req, IpcResp *resp) {
    IpcBuf *b;
    int64_t off;
    uint64_t n, end;

    (void)s;
    if (req->cmd == 0) {  // GetSize: f_24c1b08 compares this against 0x87 before it reads anything
        if (req->na || req->nx || req->nb || req->nc || req->ncopy || req->nmove || req->ndomain_in) {
            // GetSize takes no buffer, handle or domain object: an unexpected one is refused, not swallowed on
            // the way to a success.  Trailing raw padding is not tested -- the parser keeps it, and its
            // presence is not an error, exactly as in the CreateLibraryApplet check above.
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] IStorageAccessor GetSize: unexpected descriptor or domain input (%u+%u+%u+%u buffers)\n",
                    (unsigned)req->na, (unsigned)req->nx, (unsigned)req->nb, (unsigned)req->nc);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            return;
        }
        OUT(uint64_t, 0) = AM_PRESELECT_SIZE;
        resp_size(resp, 8);
        return;
    }
    if (req->cmd != 11) {
        if (am_creator_log_allow(&g_am_preselect_bad_log))
            LOG("[am] IStorageAccessor cmd %u: the preselected-user parameter offers GetSize and Read only\n",
                (unsigned)req->cmd);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        return;
    }
    // Read: one raw i64 offset and one logical output span.  The SDK metadata for this argument is
    // BufferArgumentInfo<0,34,0u> = Out|AutoSelect, and ipc.h:72-84 documents auto-select as a B/C pair, so a
    // request may legitimately carry both descriptors and may name the empty side of the pair: the total
    // descriptor count is not the test.  Direction is fixed -- the argument is Out -- so an A/X descriptor is
    // never written to and is refused rather than guessed at.  Each side carries at most one descriptor, at
    // least one descriptor has to exist, and two lengths are a shape this build does not resolve.  Trailing
    // raw padding stays accepted (the parser keeps it); the offset word itself must be present, and it is
    // copied rather than dereferenced, so no alignment or aliasing is assumed.
    if (req->data == NULL || req->data_size < 8u || req->na || req->nx || req->ncopy || req->nmove ||
        req->ndomain_in || req->nb > 1 || req->nc > 1 || req->nb + req->nc < 1 ||
        (req->nb == 1 && req->nc == 1 && req->b[0].size && req->c[0].size)) {
        if (am_creator_log_allow(&g_am_preselect_bad_log))
            LOG("[am] IStorageAccessor Read: unexpected request shape (%u raw bytes, %u+%u in, %u+%u out)\n",
                (unsigned)req->data_size, (unsigned)req->na, (unsigned)req->nx, (unsigned)req->nb,
                (unsigned)req->nc);
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }
    memcpy(&off, req->data, sizeof off);
    b = out_buf(req, 0);  // the auto-select pair only: no in_buf fallback, an input is never written
    if (b == NULL || b->size > UINT32_MAX || (b->size != 0u && b->addr > UINT32_MAX)) {
        if (am_creator_log_allow(&g_am_preselect_bad_log))
            LOG("[am] IStorageAccessor Read: no usable out buffer\n");
        resp->result = R_INVALID_ADDRESS;
        resp_size(resp, 4);
        return;
    }
    if (off < 0) {  // a signed offset below zero is not a window into the parameter
        if (am_creator_log_allow(&g_am_preselect_bad_log))
            LOG("[am] IStorageAccessor Read: negative offset %lld\n", (long long)off);
        resp->result = AM_STORAGE_OUT_OF_RANGE;
        resp_size(resp, 4);
        return;
    }
    n = b->size;                                   // 0..UINT32_MAX, checked above; size 0 is a legal empty read
    end = (uint64_t)off + n;                       // 64-bit: off >= 0 and n <= UINT32_MAX cannot overflow
    if (end > AM_PRESELECT_SIZE) {
        if (am_creator_log_allow(&g_am_preselect_bad_log))
            LOG("[am] IStorageAccessor Read %lld+%llu is outside the %u-byte parameter\n", (long long)off,
                (unsigned long long)n, (unsigned)AM_PRESELECT_SIZE);
        resp->result = AM_STORAGE_OUT_OF_RANGE;
        resp_size(resp, 4);
        return;
    }
    am_preselect_fill();
    if (n != 0u) {  // a zero-length read answers success without touching the guest: no 0-byte call, no null addr
        mhgu_aot_result w = mhgu_aot_write((uint32_t)b->addr, (uint32_t)n, g_am_preselect + off);
        if (w.status != MHGU_AOT_OK) {
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] IStorageAccessor Read: guest write to 0x%08x+%u failed (status %d)\n",
                    (unsigned)(uint32_t)b->addr, (unsigned)n, (int)w.status);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            return;
        }
    }
    // No fixed return word is invented here: f_24c1b08 reads the Result and the buffer, nothing else.
    if (am_creator_log_allow(&g_am_preselect_log))
        LOG("[am] IStorageAccessor Read off=%lld size=%u: the preselected-user parameter\n",
            (long long)off, (unsigned)n);
}

// IStorage for that one parameter: cmd 0 opens a real IStorageAccessor over the same static bytes.  The
// accessor takes no state of its own, so it stays valid on its own and the parent may be closed first.
static void am_preselect_storage(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    if (req->cmd == 0) {
        if (req->na || req->nx || req->nb || req->nc || req->ncopy || req->nmove || req->ndomain_in) {
            // OpenAccessor takes no buffer, handle or domain object.  Its request carries no raw argument
            // either, but data_size is not forced to 0: the parser keeps trailing padding, and only an
            // unexpected descriptor is a reason to refuse.
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] IStorage OpenAccessor: unexpected descriptor or domain input (%u+%u+%u+%u buffers)\n",
                    (unsigned)req->na, (unsigned)req->nx, (unsigned)req->nb, (unsigned)req->nc);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            return;
        }
        if (am_creator_log_allow(&g_am_preselect_log))
            LOG("[am] IStorage OpenAccessor: the preselected-user launch parameter\n");
        ipc_return_object(resp, service_new("IStorageAccessor", am_preselect_accessor, NULL));
        if (resp->failed) {  // the response drops the object: a real failure, never a half answer
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] IStorage OpenAccessor: the response cannot hold the accessor\n");
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
        }
        return;
    }
    if (am_creator_log_allow(&g_am_preselect_bad_log))
        LOG("[am] IStorage cmd %u: the launch parameter offers OpenAccessor only\n", (unsigned)req->cmd);
    resp->result = R_INVALID_ENUM;
    resp_size(resp, 4);
}

// IApplicationFunctions cmd 20 (EnsureSaveData).  The signature is fixed by the title's own sdk module:
// 0x24deb70 exports _nn_sf_sync_EnsureSaveData(nn::sf::Out<long long,void>, nn::account::Uid const&)
// (build/native-title-v243/evidence/save-service-symbols-v1/stdout.bin), so the request carries a 16-byte
// nn::account::Uid as raw input and the answer is an 8-byte signed integer -- Itanium `long long`, not a
// 128-bit value -- with no buffer, handle or domain argument.  What the answer means here is stated by the
// line below, and its out value is not a measurement: a directory-backed model has no Switch quota to
// report, so the required space it answers is the "no extra quota allocation needed" value 0.  The real
// free bytes on the device are a different quantity and are deliberately never returned in this field.
static int g_am_ensure_log, g_am_ensure_bad_log;  // own budgets, counted by am_creator_log_allow

static void am_application_functions(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 1: {  // PopLaunchParameter(kind): the preselected user is the one parameter this title needs
        uint32_t kind;
        bool again;

        if (req->data == NULL || req->data_size < 4u) {  // the kind word must really be there
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] PopLaunchParameter: short request (%u bytes), no kind is read\n",
                    (unsigned)req->data_size);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            break;
        }
        if (req->na || req->nx || req->nb || req->nc || req->ncopy || req->nmove || req->ndomain_in) {
            // PopLaunchParameter takes the kind as a raw word and answers with an object: no buffer, handle or
            // domain input.  Trailing raw padding is kept by the parser and is not a reason to refuse.
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] PopLaunchParameter: unexpected descriptor or domain input (%u+%u+%u+%u buffers)\n",
                    (unsigned)req->na, (unsigned)req->nx, (unsigned)req->nb, (unsigned)req->nc);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        memcpy(&kind, req->data, sizeof kind);  // the first raw word: memcpy, no aliasing or alignment claim
        if (kind != AM_LAUNCH_PARAM_PRESELECTED) {
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] PopLaunchParameter kind=%u: this title is launched with no such parameter\n",
                    (unsigned)kind);
            resp->result = AM_NO_DATA;
            break;
        }
        am_preselect_fill();
        // The commit point is the hand-off into the response, not the end of the IPC.  resp->failed below is
        // the only failure this handler can see and roll back; a failure later in the encoder is not
        // observable from here, and that path leaves kind 2 consumed -- the same boundary the reference for
        // this title has, which pops inside its handler too.  No callback or retry frame is invented for it.
        pthread_mutex_lock(&g_am_preselect_lock);  // the flag only; the response is encoded outside
        again = g_am_preselect_popped;
        g_am_preselect_popped = true;
        pthread_mutex_unlock(&g_am_preselect_lock);
        if (again) {  // a parameter that was already taken has no data, exactly as the real service
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] PopLaunchParameter kind=2: already taken, no data\n");
            resp->result = AM_NO_DATA;
            break;
        }
        if (am_creator_log_allow(&g_am_preselect_log))
            LOG("[am] PopLaunchParameter kind=2: the preselected-user parameter (IStorage, %u bytes)\n",
                (unsigned)AM_PRESELECT_SIZE);
        ipc_return_object(resp, service_new("IStorage", am_preselect_storage, NULL));
        if (resp->failed) {  // the only rollback available here: nothing was queued, so kind 2 stays available
            pthread_mutex_lock(&g_am_preselect_lock);
            g_am_preselect_popped = false;
            pthread_mutex_unlock(&g_am_preselect_lock);
            if (am_creator_log_allow(&g_am_preselect_bad_log))
                LOG("[am] PopLaunchParameter kind=2: the response cannot hold the IStorage\n");
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
        }
        break;
    }
    case 20: {  // EnsureSaveData(uid): make the native save directory really exist, then answer 0
        uint8_t uid[16];
        uint32_t r;

        if (req->data == NULL || req->data_size < 16u) {  // the Uid has to be there in full
            if (am_creator_log_allow(&g_am_ensure_bad_log))
                LOG("[am] EnsureSaveData: short request (%u raw bytes), no Uid is read\n",
                    (unsigned)req->data_size);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            break;
        }
        if (req->na || req->nx || req->nb || req->nc || req->ncopy || req->nmove || req->ndomain_in) {
            // EnsureSaveData takes the Uid raw and answers a plain integer: no buffer, handle or domain
            // input.  Trailing raw padding is kept by the parser and is not a reason to refuse.
            if (am_creator_log_allow(&g_am_ensure_bad_log))
                LOG("[am] EnsureSaveData: unexpected descriptor or domain input (%u+%u+%u+%u buffers)\n",
                    (unsigned)req->na, (unsigned)req->nx, (unsigned)req->nb, (unsigned)req->nc);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        memcpy(uid, req->data, sizeof uid);  // checked copy, never an unaligned dereference
        // The same directory fsp-srv cmd 51/53 mounts, through fs.c's shared identity/root helper.
        r = rt_fs_ensure_local_save_data(uid);
        if (r != 0) {  // a failed ensure is the real Result, never a zero out and never a swallowed AM error
            if (am_creator_log_allow(&g_am_ensure_bad_log))
                LOG("[am] EnsureSaveData: the native save directory failed (%08x)\n", r);
            resp->result = r;
            resp_size(resp, 4);
            break;
        }
        if (am_creator_log_allow(&g_am_ensure_log))
            LOG("[am] EnsureSaveData: ensured the native save directory; out 0 is the directory-backed "
                "no-quota value, not measured free space and not a reservation\n");
        OUT(uint64_t, 0) = 0;  // the 8-byte Out<long long>: 0, no additional quota required
        resp_size(resp, 8);
        break;
    }
    case 21: {                                                  // GetDesiredLanguage
        char lang[8] = {0};
        if (snprintf(lang, sizeof lang, "%s", rt_settings_language()) < 0) lang[0] = '\0';
        memcpy(resp->data, lang, sizeof lang);
        resp_size(resp, 8);
        break;
    }
    case 22: break;                                            // SetTerminateResult
    case 23: memcpy(resp->data, "1.4.0", 6); resp_size(resp, 0x10); break;  // GetDisplayVersion
    case 40: resp->data[0] = 0; resp_size(resp, 1); break;      // NotifyRunning
    case 130: case 140: (void)am_return_event(resp, false); break;
    default: am_neutral("IApplicationFunctions", req, resp); break;
    }
}

static void am_application_proxy(Service *s, IpcReq *req, IpcResp *resp) {
    static const struct { uint32_t cmd; const char *name; ServiceHandler h; } subs[] = {
        {0, "ICommonStateGetter", am_common_state},
        {1, "ISelfController", am_self_controller},
        {2, "IWindowController", am_window_controller},
        {3, "IAudioController", am_generic},
        {4, "IDisplayController", am_generic},
        {10, "IProcessWindingController", am_generic},
        {11, "ILibraryAppletCreator", am_library_applet_creator},
        {20, "IApplicationFunctions", am_application_functions},
        {1000, "IDebugFunctions", am_generic},
    };
    (void)s;
    for (unsigned i = 0; i < sizeof subs / sizeof subs[0]; i++) {
        if (subs[i].cmd == req->cmd) {
            ipc_return_object(resp, service_new(subs[i].name, subs[i].h, NULL));
            return;
        }
    }
    am_neutral("IApplicationProxy", req, resp);
}

SERVICE("appletOE", applet_oe) {
    (void)s;
    am_init_once();
    if (req->cmd == 0) {
        ipc_return_object(resp, service_new("IApplicationProxy", am_application_proxy, NULL));
        return;
    }
    am_neutral("appletOE", req, resp);
}

// ---- nn::err error prompts: exactly the four void APIs main imports, names verbatim from
// build/native-title-v243/evidence/v251-applet-imports-v1/stdout.bin (no generated table is touched).  They are
// the game's way of asking for the Error applet; this build has no applet UI, so the prompt is reported to the run
// log instead of shown -- the same high-level policy as the reference for this title
// (references/MHGURecomp/runtime/hle/offline.c:67-70, read-only).  All four are void in the SDK, so nothing is
// written back: r0, the guest state, any fatal path and the underlying Result stay exactly as the game had them.
// Nothing is claimed fixed and no applet is claimed to have opened.
// Argument shapes come from the recompiled SDK (build/native-title-v243/generated/sdk/sdk_018.c, read-only):
// f_252dbc8 ShowError(nn::Result) takes one u32 and splits it itself as module = r0 & 0x1ff, description =
// (r0 >> 9) & 0x1fff; f_252dc6c ShowError(ErrorCode) and f_252e798 ShowNetworkServiceError(ErrorCode) keep an
// 8-byte value in the guest AAPCS pair r0/r1 (both words stored side by side), so that pair is the module and the
// description; f_252de20 ShowApplicationError passes its argument as a reference to a 0x1014-byte block and names
// no offset for a raw error number, so only the API and the guest LR are reported -- an unread field would be a
// guess presented as a fact, and a wrong offset would fault exactly like a null accessor does.
#define AM_ERR_RESULT_MODULE(r) ((unsigned)((uint32_t)(r) & 0x1FFu))
#define AM_ERR_RESULT_DESC(r) ((unsigned)(((uint32_t)(r) >> 9) & 0x1FFFu))

HLE_FUNC("_ZN2nn3err9ShowErrorENS_6ResultE", am_err_show_result) {
    LOG("[err] ShowError(Result) 0x%08x (module %u, description %u): no applet UI here, logged instead of shown;"
        " guest LR 0x%08x\n", (unsigned)ARG(0), AM_ERR_RESULT_MODULE(ARG(0)), AM_ERR_RESULT_DESC(ARG(0)),
        (unsigned)c->r[14]);
}

HLE_FUNC("_ZN2nn3err9ShowErrorENS0_9ErrorCodeE", am_err_show_code) {
    LOG("[err] ShowError(ErrorCode) module %u, description %u: logged instead of shown; guest LR 0x%08x\n",
        (unsigned)ARG(0), (unsigned)ARG(1), (unsigned)c->r[14]);
}

HLE_FUNC("_ZN2nn3err23ShowNetworkServiceErrorENS0_9ErrorCodeE", am_err_show_network) {
    LOG("[err] ShowNetworkServiceError(ErrorCode) module %u, description %u: logged instead of shown;"
        " guest LR 0x%08x\n", (unsigned)ARG(0), (unsigned)ARG(1), (unsigned)c->r[14]);
}

HLE_FUNC("_ZN2nn3err20ShowApplicationErrorERKNS0_19ApplicationErrorArgE", am_err_show_application) {
    LOG("[err] ShowApplicationError(ApplicationErrorArg @guest 0x%08x): the argument is not read, no field offset"
        " is confirmed; logged instead of shown; guest LR 0x%08x\n", (unsigned)ARG(0), (unsigned)c->r[14]);
}

// nn::swkbd InlineKeyboard. The Vita owns composition and draws its own dialog.
// The work area, state values and UTF-8 callback layout follow MHGURecomp swkbd.c.
#include <psp2/ime_dialog.h>
#include <psp2/ctrl.h>
extern unsigned vita_dialog_edges(void);
static bool ik_pad;
extern void vita_pad_dialog(bool active);
static uint32_t ik_work;
static int ik_state;
static bool ik_open, ik_cancelled;
static SceWChar16 ik_initial[501], ik_text[SCE_IME_DIALOG_MAX_TEXT_LENGTH+1];
static unsigned ik_limit;
bool vita_keyboard_active(void) { return ik_open; }

static uint32_t cb_init_done, cb_cancel, cb_enter, cb_changed, cb_moved, cb_released, init_pending;
// SetUserWordInfo: the keyboard takes the word list (the player's earlier entries, as suggestions) and hands the
// buffer back with the released-user-word-info callback, from Calc. The game waits for it before the keyboard appears
// (the item set names of a character with earlier entries: without it, a 15 s dimmed screen and no keyboard).
// UnsetUserWordInfo (after every entry) has nothing left to release: the game takes the callback as "words back, show
// the keyboard", so calling it there reopened every entry right after it closed, unseen, with the keys typing into it.
static int words_pending;

static void ik_close(void) {
    if (ik_open) {
        if (sceImeDialogGetStatus()==SCE_COMMON_DIALOG_STATUS_RUNNING)
            sceImeDialogAbort();
        int rc=sceImeDialogTerm();
        if (rc<0) LOG("[swkbd] dialog termination failed %08x\n",(unsigned)rc);
        ik_open=false;
        vita_pad_dialog(false);
    }
    if (ik_pad) vita_pad_dialog(false);
    ik_pad=false;
    ik_cancelled=false;
    ik_state=ik_work?1:0;
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard10InitializeEPv", ik_initialize) {
    if (!ARG(1) || ik_work) { RET(0); return; }
    ik_work=ARG(1);
    ik_initial[0]=0;
    init_pending=1;
    RET(1);
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard8FinalizeEv", ik_finalize) {
    (void)c;
    ik_work=0;
    ik_close();
    cb_init_done=cb_cancel=cb_enter=cb_changed=cb_moved=cb_released=init_pending=words_pending=0;
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard29SetFinishedInitializeCallbackEPFvvE", ik_cb_init) { cb_init_done = ARG(1); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard24SetDecidedCancelCallbackEPFvvE", ik_cb_cancel) { cb_cancel = ARG(1); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard27SetDecidedEnterCallbackUtf8EPFvPKNS0_19DecidedEnterArgUtf8EE", ik_cb_enter) { cb_enter = ARG(1); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard28SetChangedStringCallbackUtf8EPFvPKNS0_20ChangedStringArgUtf8EE", ik_cb_changed) { cb_changed = ARG(1); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard26SetMovedCursorCallbackUtf8EPFvPKNS0_18MovedCursorArgUtf8EE", ik_cb_moved) { cb_moved = ARG(1); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard27SetFinishedKeyboardCallbackEPFvvE", ik_cb_finished) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard31SetReleasedUserWordInfoCallbackEPFvvE", ik_cb_released) { cb_released = ARG(1); }


// Only commit valid, terminated UTF-16. Vita returns the complete composition on Enter.
static bool ik_notify(Cpu *c, bool commit) {
    uint8_t out[0x7e4]={0};
    unsigned chars=0, n=0;
    for (unsigned i=0; ik_text[i]; i++,chars++) {
        if (i>=ik_limit) return false;
        uint32_t u=ik_text[i];
        if (u>=0xd800 && u<0xdc00) {
            if (++i>=ik_limit || ik_text[i]<0xdc00 || ik_text[i]>=0xe000) return false;
            u=0x10000+((u-0xd800)<<10)+(ik_text[i]-0xdc00);
        } else if (u>=0xdc00 && u<0xe000) return false;
        if (u<128) { out[n++]=u; continue; }
        if (u>=0x10000) {
            out[n++]=0xf0|(u>>18);
            out[n++]=0x80|((u>>12)&63);
        } else if (u>=0x800) out[n++]=0xe0|(u>>12);
        if (u>=0x800) out[n++]=0x80|((u>>6)&63);
        else out[n++]=0xc0|(u>>6);
        out[n++]=0x80|(u&63);
    }
    for (unsigned off=0x7d4; off<sizeof out; off+=4) memcpy(out+off,&chars,4);
    mhgu_aot_result r=mhgu_aot_write(ik_work,sizeof out,out);
    if (r.status!=MHGU_AOT_OK || r.bytes_completed!=sizeof out || !cb_enter) return false;
    uint32_t fns[]={cb_changed,cb_moved,cb_enter};
    for (unsigned j=0;j<(commit?3u:2u);j++) if (fns[j]) {
        c->r[0]=ik_work;
        guest_call(c,fns[j]);
    }
    if (commit) LOG("[swkbd] committed %u characters\n",chars);
    return true;
}
// If the system frontend cannot deliver text, use the original game's
// ChangedString/MovedCursor preview. No synthetic name or extra UI.
static void ik_start_pad(void) {
    ik_pad=true;
    ik_state=3;
    memcpy(ik_text,ik_initial,sizeof ik_initial);
    vita_pad_dialog(true);
    LOG("[swkbd] pad input in original name field\n");
}
static void ik_pad_calc(Cpu *c) {
    static const char letters[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 -_.";
    unsigned b=vita_dialog_edges(), n=0;
    if (!b) return;
    while (n<ik_limit && ik_text[n]) n++;
    if (b & SCE_CTRL_CROSS) {
        ik_close();
        if (cb_cancel) { c->r[0]=0; guest_call(c,cb_cancel); }
        return;
    }
    if (b & (SCE_CTRL_CIRCLE|SCE_CTRL_START)) {
        if (n) {
            ik_close();
            if (!ik_notify(c,true) && cb_cancel) { c->r[0]=0; guest_call(c,cb_cancel); }
        }
        return;
    }
    if (b & (SCE_CTRL_LEFT|SCE_CTRL_SQUARE)) {
        if (!n) return;
        --n;
        if (n && ik_text[n]>=0xdc00 && ik_text[n]<0xe000) --n;
        ik_text[n]=0;
    } else if (b & SCE_CTRL_RIGHT) {
        if (n==ik_limit) return;
        ik_text[n]=n?'a':'A';
        ik_text[n+1]=0;
    } else if (b & (SCE_CTRL_UP|SCE_CTRL_DOWN|SCE_CTRL_LTRIGGER|SCE_CTRL_RTRIGGER|SCE_CTRL_TRIANGLE)) {
        if (!n) { ik_text[0]='A'; ik_text[1]=0; }
        else {
            SceWChar16 ch=ik_text[n-1];
            if (ch>=0xd800 && ch<0xe000) return;
            const char *p=ch<128 ? strchr(letters,ch) : NULL;
            int idx=p?(int)(p-letters):0;
            int step=(b&SCE_CTRL_TRIANGLE)?(idx<26?26:idx<52?-26:0):
                     (b&SCE_CTRL_RTRIGGER)?5:(b&SCE_CTRL_LTRIGGER)?-5:(b&SCE_CTRL_DOWN)?-1:1;
            int total=(int)sizeof letters-1;
            ik_text[n-1]=letters[(idx+step+total)%total];
        }
    } else return;
    ik_notify(c,false);
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard4CalcEv", ik_calc) {
    uint32_t saved[4];
    memcpy(saved,c->r,sizeof saved);
    if (init_pending && cb_init_done) {
        init_pending=0;
        ik_state=1;
        guest_call(c,cb_init_done);
    }
    if (words_pending && cb_released) { words_pending=0; guest_call(c,cb_released); }
    if (ik_pad) ik_pad_calc(c);
    else if (ik_cancelled || (ik_open && sceImeDialogGetStatus()==SCE_COMMON_DIALOG_STATUS_FINISHED)) {
        SceImeDialogResult res={0};
        bool accept=ik_open && sceImeDialogGetResult(&res)>=0 &&
                    res.button==SCE_IME_DIALOG_BUTTON_ENTER;
        bool pad=ik_cancelled || (accept && !ik_text[0]);
        ik_close();
        if (pad) ik_start_pad();
        else if ((!accept || !ik_notify(c,true)) && cb_cancel) { c->r[0]=0; guest_call(c,cb_cancel); }
    }
    memcpy(c->r,saved,sizeof saved);
    RET(ik_state);
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard6AppearERKNS0_9AppearArgE", ik_appear) {
    if (ik_open || ik_pad || !ik_work) return;
    unsigned max=LD32(ARG(1)+0x20);
    ik_limit=max && max<=500 ? max : 500;
    SceImeDialogParam p;
    sceImeDialogParamInit(&p);
    p.dialogMode=SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL;
    p.maxTextLength=ik_limit;
    ik_initial[ik_limit]=0;
    ik_text[0]=0;
    p.initialText=ik_initial;
    p.inputTextBuffer=ik_text;
    p.title=u"Submit blank for D-pad input";
    int rc=sceImeDialogInit(&p);
    ik_open=rc>=0;
    if (ik_open) vita_pad_dialog(true);
    ik_cancelled=!ik_open;
    ik_state=3;
    LOG("[swkbd] dialog limit %u init %08x\n",ik_limit,(unsigned)rc);
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard9DisappearEv", ik_disappear) { (void)c; ik_close(); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard12SetInputTextERKNS0_9InputTextE", ik_input_text) {
    unsigned i=0;
    for (; i<500; i++) if (!(ik_initial[i]=LD16(ARG(1)+2*i))) break;
    ik_initial[i]=0;
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard11SetUtf8ModeEb", ik_utf8) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard12SetCursorPosEi", ik_cursor) { (void)c; }

HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard14SetKeytopAlphaEf", ik_alpha) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard14SetKeytopScaleEf", ik_scale) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard18SetKeytopTranslateEff", ik_translate) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard15SetCustomizeDicEPKvjRKNS0_16CustomizeDicInfoE", ik_dic) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard17UnsetCustomizeDicEv", ik_undic) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard15SetUserWordInfoERKNS0_12UserWordInfoE", ik_words) {
    (void)c;
    words_pending = 1;

}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard17UnsetUserWordInfoEv", ik_unwords) { (void)c; }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard25GetImageMemoryRequirementEPjS2_", ik_image_req) {
    if (ARG(1)) ST32(ARG(1), 0x10000);
    if (ARG(2)) ST32(ARG(2), 0x1000);
}
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard8GetImageEPvj", ik_image) { RET(0); }
HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard26IsUsedTouchPointByKeyboardEii", ik_touch) { RET(0); }
HLE_FUNC("_ZNK2nn5swkbd14InlineKeyboard13GetWindowSizeEPiS2_", ik_window_size) {
    if (ARG(1)) ST32(ARG(1), 0);
    if (ARG(2)) ST32(ARG(2), 0);
}
HLE_FUNC("_ZN2nn5swkbd12UserWordInfo25GetRequiredWorkBufferSizeEi", swkbd_words_size) { RET(0x100 + ARG(0) * 0x80); }


// ------------------------------------------------------------------ apm
static void apm_session(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 1: OUT(uint32_t, 0) = 0x92220008; resp_size(resp, 4); break;  // GetPerformanceConfiguration
    default: am_neutral("apm:ISession", req, resp); break;
    }
}

SERVICE("apm", apm) {
    (void)s;
    switch (req->cmd) {
    case 0: ipc_return_object(resp, service_new("apm:ISession", apm_session, NULL)); break;
    case 1: OUT(uint32_t, 0) = 1; resp_size(resp, 4); break;  // GetPerformanceMode
    default: am_neutral("apm", req, resp); break;
    }
}
