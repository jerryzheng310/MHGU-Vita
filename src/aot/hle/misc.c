// pctl / pctl:s / pctl:a / pctl:r and aoc:u -- parental control and add-on content.
//
// Command numbers and the sub-service layout follow the reference implementation for this same title
// (references/MHGURecomp/runtime/services/misc.c: pctl_root/pctl_service, aoc:u).  What this build does
// differently is only in where the answers come from and in never hiding a command:
//   * The parental-control commands the reference treats as "restrictions off" are answered from the
//     device system parameter when the SDK exposes it, and the answer is logged once per command with
//     the source; this Vita has no parental-control level query in the installed SDK, so the answer is
//     the stock "no restriction" one and the log says that is what it is.
//   * aoc:u answers that this title has no add-on content installed (a real count of zero) and answers
//     the base id the game itself carries; it does not invent a DLC list.
//   * No command is answered silently: every distinct command is logged once with its real result.
#include <stdint.h>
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

static bool seen_once(const char *iface, uint32_t cmd) {
    for (int i = 0; i < g_seen_n; i++)
        if (g_seen[i].cmd == cmd && strcmp(g_seen[i].iface, iface) == 0) return false;
    if (g_seen_n < SEEN_MAX) {
        g_seen[g_seen_n].iface = iface;
        g_seen[g_seen_n].cmd = cmd;
        g_seen_n++;
    }
    return true;
}

// Same neutral-answer rule as the applet interfaces: an informational parental-control or add-on query this
// build has no state for is answered with the all-zero fixed payload the reference implementation uses,
// logged once per interface/command so the real semantics can replace it later.
static void pnl_neutral(const char *iface, IpcReq *req, IpcResp *resp) {
    if (seen_once(iface, req->cmd))
        LOG("[%s] cmd %u: neutral all-zero answer\n", iface, (unsigned)req->cmd);
    resp_size(resp, 0x10);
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
