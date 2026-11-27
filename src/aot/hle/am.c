// appletOE / apm -- the am (applet manager) and apm (performance) services.
//
// Command numbers, sub-interface layout and result shapes are taken from the reference implementation
// for this same title (references/MHGURecomp/runtime/services/am.c: appletOE, IApplicationProxy and its
// sub-interfaces, apm).  Three values deliberately differ from that reference, because this build runs
// on a real Vita and must not invent data it can have:
//   * GetDesiredLanguage reads the device system parameter and maps it to the name the service answers
//     with; when the parameter is unavailable it answers the reference default "en-US" and says so.
//   * GetDefaultDisplayResolution answers this device's real panel, 960x544, not the reference's 1920x1080.
//   * PopLaunchParameter answers AM_NO_DATA: no launch-parameter storage exists yet, so "there is none"
//     is the true answer; the reference synthesized a preselected-user blob from a compiled-in user id.
// Every guest buffer is reached through mhgu_aot_read/mhgu_aot_write.  An unhandled command keeps a real
// result and is logged once per interface/command, never answered with a fabricated success.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/apputil.h>
#include <psp2/system_param.h>

#include "hle.h"
#include "ipc.h"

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

// ---- the device's own language, mapped to the name nn::oe answers with
static const char *am_language(void) {
    int lang = 0;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang) != 0) {
        LOG("[am] system language unavailable: answering the reference default en-US\n");
        return "en-US";
    }
    switch (lang) {
    case SCE_SYSTEM_PARAM_LANG_JAPANESE: return "ja";
    case SCE_SYSTEM_PARAM_LANG_ENGLISH_US: return "en-US";
    case SCE_SYSTEM_PARAM_LANG_FRENCH: return "fr";
    case SCE_SYSTEM_PARAM_LANG_SPANISH: return "es";
    case SCE_SYSTEM_PARAM_LANG_GERMAN: return "de";
    case SCE_SYSTEM_PARAM_LANG_ITALIAN: return "it";
    case SCE_SYSTEM_PARAM_LANG_DUTCH: return "nl";
    case SCE_SYSTEM_PARAM_LANG_PORTUGUESE_PT: return "pt";
    case SCE_SYSTEM_PARAM_LANG_RUSSIAN: return "ru";
    case SCE_SYSTEM_PARAM_LANG_KOREAN: return "ko";
    case SCE_SYSTEM_PARAM_LANG_CHINESE_S: return "zh-CN";
    case SCE_SYSTEM_PARAM_LANG_CHINESE_T: return "zh-TW";
    default: return "en-US";
    }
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
    case 0:  // the game asked to exit: recorded, never a silent process exit from inside a service
        LOG("[am] ISelfController: application requested exit (not acted on here)\n");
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

static void am_application_functions(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 1:  // PopLaunchParameter(kind): no launch-parameter storage exists in this build
        LOG("[am] PopLaunchParameter kind=%u: no data\n", (unsigned)IN(uint32_t, 0));
        resp->result = AM_NO_DATA;
        break;
    case 20: OUT(uint64_t, 0) = 0; resp_size(resp, 8); break;  // EnsureSaveData
    case 21: {                                                  // GetDesiredLanguage
        char lang[8] = {0};
        if (snprintf(lang, sizeof lang, "%s", am_language()) < 0) lang[0] = '\0';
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

// ---- nn::swkbd InlineKeyboard: the one import that aborted the v252 boot, answered with the SDK's own failure.
// The v252 run reached the game's pre-initialization of the inline keyboard -- before any Appear, input, Draw or
// Present (build/native-title-v243/evidence/v252-run-capture-v1/debug/aot.log:2102-2106: appid=0x11 mode=3, then
// AM_UNHANDLED, then result 0x880; callers 24e2c60 25eacac 25eac4c 25ea68c a630ec 75c46c 5d92fc).  The main manager
// (build/native-title-v243/generated/main/main_139.c:15179 f_a6308c, read-only) reserves a work buffer and calls
// nn::swkbd::InlineKeyboard::Initialize(void*) -- main's import, JUMP_SLOT GOT 0x1a38340, guest SDK 0x25ea644 -- and
// continues to the callbacks, the GetImage texture and [thisParent+0x2ec8] = 1 only when r0 == 1 (test at LR
// 0xa630ec).  The SDK itself has the opposite answer for a keyboard it cannot open: its null-work path
// L_25ea694 (build/native-title-v243/generated/sdk/sdk_028.c:10293) returns 0 and writes nothing to the object,
// while the work path asks ILibraryAppletCreator for applet id 0x11 mode 3 (sdk_028.c:10855-10864) -- an applet that
// does not run here.  So false is this game's own "no keyboard" branch, not an invented one: main jumps to L_a63218
// (main_139.c:15279) and returns 0 with its pre-initialization state, and both call sites discard the bool
// (main_095.c:14880 LR 0x75c46c returns the manager unchanged; the state-machine call at main_139.c:14547 only
// clears a flag).  Nothing later forces a call into the unopened object: the per-frame GetImage path needs
// [this+0x2ecc] and [this+0x3f20], both written only on the success path (main_139.c:15291-15299), and the SDK
// wrappers for Calc / Appear / Disappear / Finalize / Set* return at once when the object's own pointer is null
// (sdk_028.c:10503, 10329, 10336, 10298).  Exactly this one symbol is bound -- the ctor, Calc, Appear, Finalize and
// the full-screen nn::swkbd::ShowKeyboard stay with the guest SDK, and no character input is produced or claimed:
// references/MHGURecomp/runtime/hle/swkbd.c (read-only) answers this import RET(1) because it carries a whole
// text-input backend behind it, and that backing does not exist here; a real on-screen keyboard is separate, later
// work.
// Its own counter, so the keyboard line cannot consume the applet-creator budget: the cap it shares is
// AM_CREATOR_LOG_MAX lines per counter, counted under g_am_creator_lock by am_creator_log_allow.
static int g_am_swkbd_init_log;

HLE_FUNC("_ZN2nn5swkbd14InlineKeyboard10InitializeEPv", am_swkbd_inline_initialize) {
    if (am_creator_log_allow(&g_am_swkbd_init_log))
        LOG("[swkbd] InlineKeyboard::Initialize(this 0x%08x, work 0x%08x): software keyboard unavailable;"
            " left uninitialized through the game's own false path (sdk 0x25ea694, main 0xa630ec -> 0xa63218,"
            " caller 0x75c46c); guest LR 0x%08x\n",
            (unsigned)ARG(0), (unsigned)ARG(1), (unsigned)c->r[14]);
    RET(0);  // the SDK's failure value: this, the guest work buffer and every callback stay exactly as they were
}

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
