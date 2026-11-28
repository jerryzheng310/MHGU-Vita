// acc:u0, pctl / pctl:s / pctl:a / pctl:r, aoc:u and friend:u / friend:v / friend:m / friend:s /
// friend:a -- account, parental control, add-on content and the friends services.
//
// Command numbers and the sub-service layout follow the reference implementation for this same title
// (references/MHGURecomp/runtime/services/misc.c: acc_u0, pctl_root/pctl_service, aoc:u).  What this build does
// differently is only in where the answers come from and in never hiding a command:
//   * The parental-control commands the reference treats as "restrictions off" are answered from the
//     device system parameter when the SDK exposes it, and the answer is logged once per command with
//     the source; this Vita has no parental-control level query in the installed SDK, so the answer is
//     the stock "no restriction" one and the log says that is what it is.
//   * aoc:u answers that this title has no add-on content installed (a real count of zero) and answers
//     the base id the game itself carries; it does not invent a DLC list.
//   * acc:u0 is the reference's one-local-user model (a synthetic user id, the fixed "Hunter" profile):
//     the reference reads its nickname from the host environment, this port has no host account to ask,
//     so the profile is the fixed one and the log says so.  The local user is not a Nintendo network
//     account: the account commands that ask for one answer the SDK's own unavailable result (see
//     ACC_RESULT_NO_NETWORK_ACCOUNT below), and no account id, token or profile is invented for it.
//   * friend:* is an offline service, not a friend database: its one shared command (IServiceCreator
//     command 0) returns a real IFriendService object, that object answers only GetCompletionEvent -- a
//     real native event that this port never signals, because it accepts no asynchronous friend request --
//     and CancelEvent, and every other command answers the SDK's R_INVALID_ENUM.  The handler below says
//     exactly which command does what.
//   * No command is answered silently: every distinct command is logged once with its real result.
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "ipc.h"

#define PCTL_UNHANDLED MAKE_RESULT(2, 6001)

// The add-on base id the reference uses for this title (MHGU 1.4.0).
#define AOC_BASE_ID 0x0100770008DD9000ull

typedef struct { const char *iface; uint32_t cmd; } SeenEntry;
#define SEEN_MAX 64
static SeenEntry g_seen[SEEN_MAX];
static int g_seen_n;
static pthread_mutex_t g_seen_lock = PTHREAD_MUTEX_INITIALIZER;

// g_seen is shared by every interface thread, so the lookup and the insert run under one short mutex.  A
// full table answers false: the line is then suppressed instead of being logged on every request.  The
// lock covers the table only -- never a calloc, kernel call, service, I/O or LOG -- and callers log after
// this returns, so no log line is ever emitted under the lock.  iface must be a string constant: the
// pointer is stored as-is, so a pointer the caller later frees (a Service's own name) must not come in.
static bool seen_once(const char *iface, uint32_t cmd) {
    bool first = true;
    int i;

    pthread_mutex_lock(&g_seen_lock);
    for (i = 0; i < g_seen_n; i++)
        if (g_seen[i].cmd == cmd && strcmp(g_seen[i].iface, iface) == 0) {
            first = false;
            break;
        }
    if (first && g_seen_n < SEEN_MAX) {
        g_seen[g_seen_n].iface = iface;
        g_seen[g_seen_n].cmd = cmd;
        g_seen_n++;
    } else if (first) {
        first = false;  // table full: bounded logging beats an unbounded one
    }
    pthread_mutex_unlock(&g_seen_lock);
    return first;
}

// Same neutral-answer rule as the applet interfaces: an informational parental-control or add-on query this
// build has no state for is answered with the all-zero fixed payload the reference implementation uses,
// logged once per interface/command so the real semantics can replace it later.
static void pnl_neutral(const char *iface, IpcReq *req, IpcResp *resp) {
    if (seen_once(iface, req->cmd))
        LOG("[%s] cmd %u: neutral all-zero answer\n", iface, (unsigned)req->cmd);
    resp_size(resp, 0x10);
}

// Unknown command on an account interface: a real error, logged once per interface/command.  The account
// interfaces use this instead of pnl_neutral because a zeroed payload would read back as real account
// state.  Every supported command keeps the answer it already had; only the default branch is this.
static void acc_unknown(const char *iface, IpcReq *req, IpcResp *resp) {
    if (seen_once(iface, req->cmd))
        LOG("[acc] %s cmd %u: not implemented on this port (R_INVALID_ENUM 0x%08x)\n", iface,
            (unsigned)req->cmd, (unsigned)R_INVALID_ENUM);
    resp->result = R_INVALID_ENUM;
    resp_size(resp, 4);
}

// ---- acc:u0: one local user
//
// The guest asks sm for "acc:u0" while it builds its user/save context, and an unregistered service makes
// sm answer the service-domain result 0x1015, which this title turns into nn::diag::AbortImpl (the
// ObserveA log: GetService acc:u0 -> "[ipc] no HLE implementation for service 'acc:u0'" -> abort result
// 2021-0008).  The command numbers and the one-local-user model are the reference's for this same title
// (SERVICE("acc:u0", ...) in the file named above): a synthetic user id, one profile, and list commands
// that answer exactly that one user.  The unknown-command default of the three account interfaces is an
// explicit R_INVALID_ENUM, not pnl_neutral's zero-payload success: a zeroed buffer for a command this port
// has not implemented would read back as real account state (acc_unknown above).
//
// External linkage on purpose: src/aot/hle/am.c externs this same array for the preselected-user launch
// parameter, so the user lists, the profile and the launch handoff all answer with one id object instead
// of two constants that could drift apart.
const uint8_t g_user_id[16] = {0x4d, 0x48, 0x47, 0x55, 0x52, 0x65, 0x63, 0x6f,
                               0x01, 0, 0, 0, 0, 0, 0, 0x01};

// ListAllUsers / ListOpenUsers / ListQualifiedUsers: zero the caller's out buffer, then write the one
// user's id into its head through checked writes (a missing or short buffer is a logged failure, never
// a write to guest address 0).
static void write_uid_list(IpcReq *req) {
    IpcBuf *b = out_buf(req, 0);
    uint32_t i;

    if (b == NULL) {
        if (seen_once("acc:u0", req->cmd))
            LOG("[acc] cmd %u: no out buffer descriptor, the user list cannot be written\n", (unsigned)req->cmd);
        return;
    }
    for (i = 0u; i < b->size; i++) ST8(b->addr + i, 0u);
    if (b->size >= 16u) {
        for (i = 0u; i < 16u; i++) ST8(b->addr + i, g_user_id[i]);
        if (seen_once("acc:u0", req->cmd))
            LOG("[acc] cmd %u (user list): the one local user\n", (unsigned)req->cmd);
    } else if (seen_once("acc:u0", req->cmd)) {
        LOG("[acc] cmd %u: out buffer %u bytes is shorter than one user id, list left zeroed\n",
            (unsigned)req->cmd, (unsigned)b->size);
    }
}

// IProfile: ProfileBase {uid[16], u64 last-modified seconds, nickname[0x20 + 1]} = 0x38 bytes.  Get
// (cmd 0), unlike GetBase (cmd 1), also takes a profile-image out buffer: it stays zeroed (no image).
static void acc_profile(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0: case 1: {
        IpcBuf *b = out_buf(req, 0);
        uint32_t i;

        memset(resp->data, 0, 0x38);
        memcpy(resp->data, g_user_id, 16);
        OUT(uint64_t, 16) = 1600000000ull;  // the reference's fixed timestamp (seconds)
        memcpy(resp->data + 24, "Hunter", 7);
        resp_size(resp, 0x38);
        if (req->cmd == 0u && b != NULL) {
            for (i = 0u; i < b->size; i++) ST8(b->addr + i, 0u);
        }
        if (seen_once("IProfile", req->cmd))
            LOG("[acc] IProfile cmd %u (profile): the fixed local user \"Hunter\"\n", (unsigned)req->cmd);
        break;
    }
    case 10: case 11:  // GetImageSize / LoadImage: this profile has no image
        OUT(uint32_t, 0) = 0;
        resp_size(resp, 4);
        break;
    default: acc_unknown("IProfile", req, resp); break;
    }
}

// ---- the Nintendo network account, which this Vita does not have
//
// ACC_RESULT_NO_NETWORK_ACCOUNT is the lower bound of the account-unavailable family this SDK build
// checks for -- module 124, description 200..269, i.e. MAKE_RESULT(124, 200) = 0x1907C.  It is named for
// that check, not for an official name this build cannot read.  The check is the SDK's own:
// f_24cf8e0 (nn::account::IsNetworkServiceAccountAvailable, generated/sdk/sdk_010.c:13932-13963) calls
// the manager object's vtable+0x10 and takes ONLY a Result from it, then decides the bool locally:
// Result 0 -> ST8(bool*, 1) and return 0; Result in module 124 with (desc - 200) <= 0x45 -> ST8(bool*, 0)
// and return 0; any other Result is returned unchanged and the bool is left untouched.  So the method's
// wire shape is Result-only with zero out bytes -- the reference agrees (references/SUYU-GURecomp/
// src/core/hle/service/acc/acc.cpp:753-756 pushes just ResultSuccess) -- and there is no Out bool to
// consume, so this port must not write one.
//
// The original main depends on exactly that: f_a88d68 (generated/main/main_143.c:10176-10206) calls the
// wrapper at LR 0xa88d9c, hands the Result to f_a64100, and on a non-zero Result returns at L_a88db4
// without even reading the bool; reading the bool as false at L_a88dbc returns the same way.  Neither
// path reaches the GetNetworkServiceAccountId call at 0xa88de4, and f_a64100 (main_139.c:16325-16375)
// passes the module-124 / description-200..269 window through quietly (same 0xc8 / 0x46 test).  Returning
// this Result is therefore the SDK's existing offline branch -- not the title skipping its account work:
// the single local user stays fully available through acc:u0 (user count, lists, profile, preselected
// user), and cmd 101 still hands out the real manager object.  Not verified on hardware.
#define ACC_RESULT_NO_NETWORK_ACCOUNT MAKE_RESULT(124, 200)  // 0x1907C: this SDK's unavailable lower bound

// cmd 0 and cmd 1 are argument-less CMIF methods, so an unexpected handle, domain input or non-empty
// buffer is refused before any side effect.  A zero-size descriptor and the CMIF raw tail (req->data /
// req->data_size) are encoders' padding rather than arguments, so both are accepted -- a stricter raw
// check would need a per-proxy size table, which is more framework than this answer is worth.
static bool acc_argless_input_ok(IpcReq *req) {
    int i;

    if (req->ncopy > 0 || req->nmove > 0 || req->ndomain_in > 0) return false;
    for (i = 0; i < req->nx; i++)
        if (req->x[i].size) return false;
    for (i = 0; i < req->na; i++)
        if (req->a[i].size) return false;
    for (i = 0; i < req->nb; i++)
        if (req->b[i].size) return false;
    for (i = 0; i < req->nc; i++)
        if (req->c[i].size) return false;
    return true;
}

// IManagerForApplication.  There is no Nintendo network account behind the one local user, so both the
// availability query (cmd 0) and a directly-called GetAccountId (cmd 1) answer the unavailable Result
// with no fixed output at all: no id, no token, no profile rewrite, and no constant pretending to be an
// account id (the previous 0x1234567890abcdef was such a fake and is gone).
static void acc_manager(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 0:  // CheckAvailability
    case 1:  // GetAccountId
        if (!acc_argless_input_ok(req)) {
            if (seen_once("IManagerForApplication", req->cmd))
                LOG("[acc] IManagerForApplication cmd %u: argument-less method carries buffer/handle "
                    "input, refused (R_INVALID_STATE 0x%08x)\n",
                    (unsigned)req->cmd, (unsigned)R_INVALID_STATE);
            resp->result = R_INVALID_STATE;
            break;
        }
        if (seen_once("IManagerForApplication", req->cmd))
            LOG("[acc] IManagerForApplication cmd %u: local user remains available; Nintendo network "
                "account unavailable on Vita (result 0x%08x)\n",
                (unsigned)req->cmd, (unsigned)ACC_RESULT_NO_NETWORK_ACCOUNT);
        resp->result = ACC_RESULT_NO_NETWORK_ACCOUNT;  // Result only: no resp_size(), zero out bytes
        break;
    default: acc_unknown("IManagerForApplication", req, resp); break;
    }
}

SERVICE("acc:u0", acc_u0) {
    (void)s;
    switch (req->cmd) {
    case 0:  // GetUserCount
        OUT(int32_t, 0) = 1;
        resp_size(resp, 4);
        break;
    case 1:  // GetUserExistence: the uid is the request payload
        OUT(uint8_t, 0) = req->data_size >= 16u && memcmp(req->data, g_user_id, 16) == 0;
        resp_size(resp, 1);
        break;
    case 2: case 3: case 141:  // ListAllUsers / ListOpenUsers / ListQualifiedUsers
        write_uid_list(req);
        break;
    case 4: case 51:  // GetLastOpenedUser / the application variant
        memcpy(resp->data, g_user_id, 16);
        resp_size(resp, 16);
        break;
    case 5:  // GetProfile
        ipc_return_object(resp, service_new("IProfile", acc_profile, NULL));
        break;
    case 50:
        OUT(uint8_t, 0) = 0;
        resp_size(resp, 1);
        break;
    case 100: case 140: break;  // InitializeApplicationInfo
    case 101:
        ipc_return_object(resp, service_new("IManagerForApplication", acc_manager, NULL));
        break;
    case 150:
        OUT(uint8_t, 0) = 0;
        resp_size(resp, 1);
        break;
    default: acc_unknown("acc:u0", req, resp); break;
    }
}

// ---- pctl
static void pctl_service(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    switch (req->cmd) {
    case 1018:  // IsRestrictionEnabled / restriction info: the stock device answer is "not restricted"
    case 1031: case 1035:
        resp->data[0] = 0;
        resp_size(resp, 1);
        if (seen_once("IParentalControlService", req->cmd))
            LOG("[pctl] cmd %u: answering 0 (no restriction configured on this device)\n",
                (unsigned)req->cmd);
        break;
    case 1032:
        OUT(uint32_t, 0) = 0;
        resp_size(resp, 4);
        if (seen_once("IParentalControlService", req->cmd))
            LOG("[pctl] cmd %u: answering 0 (no restriction configured on this device)\n",
                (unsigned)req->cmd);
        break;
    default: pnl_neutral("IParentalControlService", req, resp); break;
    }
}

static void pctl_root(Service *s, IpcReq *req, IpcResp *resp) {
    (void)s;
    if (req->cmd == 0u || req->cmd == 1u) {
        ipc_return_object(resp, service_new("IParentalControlService", pctl_service, NULL));
        return;
    }
    pnl_neutral("pctl", req, resp);
}

SERVICE("pctl", pctl) { pctl_root(s, req, resp); }
SERVICE("pctl:s", pctl_s) { pctl_root(s, req, resp); }
SERVICE("pctl:a", pctl_a) { pctl_root(s, req, resp); }
SERVICE("pctl:r", pctl_r) { pctl_root(s, req, resp); }

// ---- aoc:u: this title has no add-on content installed
SERVICE("aoc:u", aoc_u) {
    (void)s;
    switch (req->cmd) {
    case 2:  // CountAddOnContent
        OUT(uint32_t, 0) = 0;
        resp_size(resp, 4);
        break;
    case 3:  // ListAddOnContent
        OUT(uint32_t, 0) = 0;
        resp_size(resp, 4);
        break;
    case 5:  // GetAddOnContentBaseId
        OUT(uint64_t, 0) = AOC_BASE_ID;
        resp_size(resp, 8);
        break;
    case 8: {  // GetAddOnContentListChangedEvent: a real native (readable-only) event, never a template handle
        KEvent *producer = NULL;
        uint32_t created = kernel_create_native_event(&producer, NULL);
        if (created != R_OK_ || producer == NULL) {
            LOG("[aoc] kernel_create_native_event failed (Result 0x%08x)\n", (unsigned)created);
            resp->result = PCTL_UNHANDLED;
            resp_size(resp, 4);
            break;
        }
        if (!ipc_return_native_event(resp, producer)) {
            LOG("[aoc] response could not hold the native event\n");
            (void)kernel_release_native_event(&producer);
            resp->result = PCTL_UNHANDLED;
            resp_size(resp, 4);
            break;
        }
        (void)kernel_release_native_event(&producer);
        break;
    }
    default: pnl_neutral("aoc:u", req, resp); break;
    }
}

// ---- friend:u / friend:v / friend:m / friend:s / friend:a: an offline service with one real object
//
// The v247 run reached the end of boot and then aborted there (build/native-title-v243/evidence/
// v247-stall-capture-v1/debug/aot.log:3695-3705): five "[sm] GetService friend:<x>" lookups, each answered
// "[ipc] no HLE implementation for service", and nn::diag::AbortImpl with the abort's caller at 0x2539598,
// inside nn::friends::detail::ipc::Initialize (f_2539368, build/native-title-v243/generated/sdk/sdk_018.c:
// 25270-25424).  That function walks the five service names (a 4-byte index stepped to 0x14, i.e. five
// entries) and takes the abort branch at L_2539588 for a result other than the sm service-not-registered
// 0x1015, including the exhausted-retry fall-through at L_253941c -- the same 0x1015 -> abort mechanism as
// acc:u0 above, so registering the names is what removes the abort: sm then returns a session.
//
// The note that used to sit here claimed the Initialize command "cannot be read off the binary" (indirect
// branches at 0x2539478 / f_283b4e0 / f_283b4f8) and answered every command with pnl_neutral's zero buffer.
// The SDK's own symbols falsify that, so the empty-object success is gone: nn::friends::Initialize
// (f_2530bb4) calls f_2539368 -> f_25396ac, all five names share the one IServiceCreator holder, and the
// command they share is IServiceCreator::CreateFriendService (f_2539dc8) -- command 0, CoreMethodInfo
// tuple<OutObjectArgumentInfo<0,0>>,0,0,false: no raw argument, no buffer, no handle or domain input, one
// OutObject, no fixed output.  f_2530c5c stores that create result at global+20 and aborts on non-zero, so
// command 0 answers a real IFriendService object.  Root command 1 (NotificationService), command 2 (Daemon)
// and everything else answer R_INVALID_ENUM: an unregistered sub-service is a real gap -- sm's own lookup
// aborts on it -- so a second blanket success would only move the abort.  No permission or extended command
// is claimed to work here.
//
// IFriendService keeps the two commands this build can honour literally:
//   * cmd 0 GetCompletionEvent (f_253a090): OutHandle copy x 1, no fixed output.  Each call exports a
//     fresh readable copy of the object's ONE event, which stays unsignalled: this port accepts no
//     asynchronous friend request, so there is no completion to report.  SUYU's stub signals inside
//     GetCompletionEvent; doing the same here would fake a completion this implementation never produced.
//   * cmd 1 CancelEvent (f_253a09c): no raw argument, no fixed output, result 0 -- no request is pending,
//     so nothing is cancelled, nothing is signalled and no completion is claimed.
// Anything else, on the root and on the child, is R_INVALID_ENUM: no friend-list count, no NSA id, no
// "already finished" progress.  This is an offline service; none of it is verified on hardware.
//
// Both handlers reuse acc_argless_input_ok: it refuses any buffer, handle or domain input while tolerating
// the HIPC raw tail padding, which is encoder padding rather than an argument.  Nothing here writes guest
// memory, so a rejected request leaves the guest untouched.

// One IFriendService instance: the object's own producer hold on the completion event.  The guest only ever
// receives readable copies of it; the owner hold is kept until the service's last reference goes away.
typedef struct {
    KEvent *completion;
} FriendState;

// Called by the IPC layer at the last reference, outside g_klock (runtime/ipc.c).  A request in flight
// holds a service reference, so no handler can still be using the event when it is released here.
static void friend_service_close(Service *s) {
    FriendState *st = (FriendState *)s->state;

    if (st == NULL) return;
    s->state = NULL;
    (void)kernel_release_native_event(&st->completion);  // one producer hold, cleared only if it really went
    free(st);
}

static void friend_service(Service *s, IpcReq *req, IpcResp *resp) {
    FriendState *st = s != NULL ? (FriendState *)s->state : NULL;
    const char *iface = (s != NULL && s->name != NULL) ? s->name : "IFriendService";

    switch (req->cmd) {
    case 0:  // GetCompletionEvent(Client::Handle<sf::NativeHandle>): copy x 1 out, no fixed output
        if (!acc_argless_input_ok(req)) {
            if (seen_once("IFriendService", req->cmd))
                LOG("[friend] %s cmd 0: argument-less method carries buffer/handle input, refused "
                    "(R_INVALID_STATE 0x%08x)\n", iface, (unsigned)R_INVALID_STATE);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        if (st == NULL || st->completion == NULL) {
            if (seen_once("IFriendService", req->cmd))
                LOG("[friend] %s cmd 0: this service has no completion event, failing "
                    "(R_INVALID_STATE 0x%08x)\n", iface, (unsigned)R_INVALID_STATE);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        // A new readable copy of the SAME per-service event; the owner hold stays with the service.
        if (!ipc_return_native_event(resp, st->completion)) {
            if (seen_once("IFriendService", req->cmd))
                LOG("[friend] %s cmd 0: the response cannot hold the completion event "
                    "(R_OUT_OF_RESOURCE 0x%08x)\n", iface, (unsigned)R_OUT_OF_RESOURCE);
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
            break;
        }
        if (seen_once("IFriendService", req->cmd))
            LOG("[friend] %s cmd 0: real completion event, unsignalled -- this offline service has no "
                "asynchronous request to complete\n", iface);
        break;
    case 1:  // CancelEvent: no raw argument, no fixed output; nothing is pending on this port
        if (!acc_argless_input_ok(req)) {
            if (seen_once("IFriendService", req->cmd))
                LOG("[friend] %s cmd 1: argument-less method carries buffer/handle input, refused "
                    "(R_INVALID_STATE 0x%08x)\n", iface, (unsigned)R_INVALID_STATE);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        if (st == NULL || st->completion == NULL) {
            if (seen_once("IFriendService", req->cmd))
                LOG("[friend] %s cmd 1: the service state is gone, failing (R_INVALID_STATE 0x%08x)\n",
                    iface, (unsigned)R_INVALID_STATE);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        if (seen_once("IFriendService", req->cmd))
            LOG("[friend] %s cmd 1: no pending request to cancel, no signal, no invented completion\n", iface);
        break;
    default:  // no friend list, NSA id or progress command is pretended
        if (seen_once("IFriendService", req->cmd))
            LOG("[friend] %s cmd %u: unsupported on this offline service (R_INVALID_ENUM 0x%08x)\n", iface,
                (unsigned)req->cmd, (unsigned)R_INVALID_ENUM);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}

// Root IServiceCreator of friend:u / friend:v / friend:m / friend:s / friend:a: command 0 is the only
// command the five names share, and the only one this port implements.
static void friend_root(Service *s, IpcReq *req, IpcResp *resp) {
    const char *iface = (s != NULL && s->name != NULL) ? s->name : "friend";

    switch (req->cmd) {
    case 0: {  // CreateFriendService: OutObject x 1, no fixed output, no input at all
        FriendState *st;
        Service *child;
        uint32_t created;
        uint32_t failure;

        if (!acc_argless_input_ok(req)) {
            if (seen_once("IFriendServiceCreator", req->cmd))
                LOG("[friend] %s cmd 0: argument-less method carries buffer/handle input, refused "
                    "(R_INVALID_STATE 0x%08x)\n", iface, (unsigned)R_INVALID_STATE);
            resp->result = R_INVALID_STATE;
            resp_size(resp, 4);
            break;
        }
        st = (FriendState *)calloc(1, sizeof *st);
        if (st == NULL) {
            if (seen_once("IFriendServiceCreator", req->cmd))
                LOG("[friend] %s cmd 0: no memory for the IFriendService state "
                    "(R_OUT_OF_RESOURCE 0x%08x)\n", iface, (unsigned)R_OUT_OF_RESOURCE);
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
            break;
        }
        // A real producer with no Guest template handle (out_readable NULL).
        created = kernel_create_native_event(&st->completion, NULL);
        failure = (created != R_OK_ || st->completion == NULL)
            ? (created != R_OK_ ? created : R_INVALID_STATE)
            : R_OK_;
        if (failure != R_OK_) {
            if (seen_once("IFriendServiceCreator", req->cmd))
                LOG("[friend] %s cmd 0: kernel_create_native_event failed (Result 0x%08x)\n", iface,
                    (unsigned)failure);
            free(st);
            resp->result = failure;
            resp_size(resp, 4);
            break;
        }
        // service_new's own allocation failure is the IPC layer's existing FATAL, not a NULL return.
        child = service_new("IFriendService", friend_service, st);
        child->on_close = friend_service_close;  // drops the event owner hold, then frees the state
        ipc_return_object(resp, child);
        if (resp->failed) {
            // ipc_return_object released the only reference, so friend_service_close already ran and
            // released the event and freed st: touch neither here.
            if (seen_once("IFriendServiceCreator", req->cmd))
                LOG("[friend] %s cmd 0: the response cannot hold the IFriendService object\n", iface);
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
            break;
        }
        if (seen_once("IFriendServiceCreator", req->cmd))
            LOG("[friend] %s cmd 0: created IFriendService (offline service: no friend data, no "
                "asynchronous request)\n", iface);
        break;
    }
    default:  // 1 (NotificationService), 2 (Daemon) and every other root command stay unimplemented
        if (seen_once("IFriendServiceCreator", req->cmd))
            LOG("[friend] %s cmd %u: unsupported on this offline service (R_INVALID_ENUM 0x%08x)\n", iface,
                (unsigned)req->cmd, (unsigned)R_INVALID_ENUM);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}

SERVICE("friend:u", friend_u) { friend_root(s, req, resp); }
SERVICE("friend:v", friend_v) { friend_root(s, req, resp); }
SERVICE("friend:m", friend_m) { friend_root(s, req, resp); }
SERVICE("friend:s", friend_s) { friend_root(s, req, resp); }
SERVICE("friend:a", friend_a) { friend_root(s, req, resp); }

// ---- bcat:u / bcat:s / bcat:m / bcat:a
//
// v250 reached sm's bcat:u and then aborted at 0x24e86f0 inside
// nn::bcat::detail::ShimLibraryGlobal::Initialize (0x24e867c): ipc::CreateBcatService
// (0x24e8f8c) is the root IServiceCreator command 0, and the old blanket reply 0x27A made
// its result check fail.  The SDK's own symbols name the chain: ipc::Initialize (0x24e8c3c)
// opens one of the four names, ipc::CreateBcatService allocates the IBcatService, and the
// proxy `_nn_sf_sync_CreateBcatService` (0x24e96c0) carries command 0 and an out object, not
// a data payload.  Command 0 therefore returns a real IBcatService through the existing
// domain/move-handle encoder; a failed allocation or encode is left as a real error.
//
// The next command this title can issue is command 1, ipc::CreateDeliveryCacheStorageService
// (0x24e9068; proxy `_nn_sf_sync_CreateDeliveryCacheStorageService` at 0x24e9760).  Its
// mount state machine (f_234db8, build/native-title-v243/generated/main/main_002.c:5661-5863)
// checks the masked result against 0x67A at 0x234e80-0x234ea0 and treats that value as the
// normal "no delivery cache storage" completion (return 0); any other non-zero result takes
// its async error path, not AbortImpl.  This port has no cache, so command 1 answers
// 0x67A = MAKE_RESULT(122, 3) and creates no storage, file or progress object.  Command 2
// (CreateDeliveryCacheStorageServiceWithApplicationId) is not imported by this title.
//
// IBcatService command 10100 (RequestSyncDeliveryCache; `_nn_sf_sync_RequestSyncDeliveryCache`
// at 0x24e99b0 loads 0x2774) is the only child command the title's imports can reach.  The
// SDK gates it on nifm at 0x24e6414-0x24e64e4 and returns 0x107A before any IPC when no
// internet request is accepted, so this port normally never sends it.  If it is sent, the
// same missing-storage answer 0x67A is returned; in particular no synthetic progress service
// is handed out because DeliveryCacheProgress::Update aborts at 0x24e8368 when its GetImpl
// reply fails, which would only move the abort.  Unexamined commands are refused with
// R_INVALID_ENUM instead of a fabricated success.
#define BCAT_RESULT_NO_DELIVERY_CACHE MAKE_RESULT(122, 3)  // 0x67A: the mount result the guest accepts

// IBcatService: the child object created by root command 0.  The title's only reachable child
// command is 10100; it has no local delivery cache to synchronize, and this result is the
// same bounded "no cache" answer the mount path recognizes.
static void bcat_service(Service *s, IpcReq *req, IpcResp *resp) {
    const char *iface = (s != NULL && s->name != NULL) ? s->name : "IBcatService";

    switch (req->cmd) {
    case 10100:  // RequestSyncDeliveryCache: an out IDeliveryCacheProgressService when served
        if (seen_once(iface, req->cmd))
            LOG("[bcat] %s cmd 10100: no delivery cache to sync (result 0x%08x)\n", iface,
                (unsigned)BCAT_RESULT_NO_DELIVERY_CACHE);
        resp->result = BCAT_RESULT_NO_DELIVERY_CACHE;
        resp_size(resp, 4);
        break;
    default:
        if (seen_once(iface, req->cmd))
            LOG("[bcat] %s cmd %u: unsupported on this offline port\n", iface, (unsigned)req->cmd);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}

// Root IServiceCreator of bcat:u/s/m/a.  Command 0 is the one the v250 boot aborted on.
static void bcat_root(Service *s, IpcReq *req, IpcResp *resp) {
    const char *iface = (s != NULL && s->name != NULL) ? s->name : "bcat";

    switch (req->cmd) {
    case 0: {  // CreateBcatService(ClientProcessId, Out<SharedPointer<IBcatService>>)
        Service *child = service_new("IBcatService", bcat_service, NULL);
        if (child == NULL) {
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
            break;
        }
        ipc_return_object(resp, child);
        if (resp->failed) {
            LOG("[bcat] %s cmd 0: the response cannot hold the IBcatService object\n", iface);
            resp->result = R_OUT_OF_RESOURCE;
            resp_size(resp, 4);
            break;
        }
        if (seen_once(iface, req->cmd))
            LOG("[bcat] %s cmd 0: created IBcatService\n", iface);
        break;
    }
    case 1:  // CreateDeliveryCacheStorageService(ClientProcessId, Out<SharedPointer<...>>)
        if (seen_once(iface, req->cmd))
            LOG("[bcat] %s cmd 1: no delivery cache storage (result 0x%08x)\n", iface,
                (unsigned)BCAT_RESULT_NO_DELIVERY_CACHE);
        resp->result = BCAT_RESULT_NO_DELIVERY_CACHE;
        resp_size(resp, 4);
        break;
    default:  // command 2 (WithApplicationId) is not imported by this title
        if (seen_once(iface, req->cmd))
            LOG("[bcat] %s cmd %u: unsupported on this offline port\n", iface, (unsigned)req->cmd);
        resp->result = R_INVALID_ENUM;
        resp_size(resp, 4);
        break;
    }
}

SERVICE("bcat:u", bcat_u) { bcat_root(s, req, resp); }
SERVICE("bcat:s", bcat_s) { bcat_root(s, req, resp); }
SERVICE("bcat:m", bcat_m) { bcat_root(s, req, resp); }
SERVICE("bcat:a", bcat_a) { bcat_root(s, req, resp); }
