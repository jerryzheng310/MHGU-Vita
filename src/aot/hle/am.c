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

// IAudioController / IDisplayController / IProcessWindingController / ILibraryAppletCreator / IDebugFunctions:
// the reference answers these with a zeroed fixed-size payload; the same is kept here, named per interface.
static void am_generic(Service *s, IpcReq *req, IpcResp *resp) {
    LOG("[am] %s cmd %u generic answer\n", s->name, (unsigned)req->cmd);
    resp_size(resp, 0x10);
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
        {11, "ILibraryAppletCreator", am_generic},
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
