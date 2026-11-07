// lm -- nn::lm (LogManager): the Guest's own log output path.
//
// Semantics are taken from the reference implementation for this same title
// (references/MHGURecomp/runtime/services/am.c, "lm (guest log output)"): the service has one command,
// 0, which returns an lm:ILogger object; the logger has one command, 0, which carries one log packet.
// A packet holds a 0x18-byte header followed by repeated [key][len][text] fields; the keys the reference
// prints are 2, 4, 5, 6 and 7, joined with " | " on one line.
//
// Only the transport shell is ours: the Guest packet is copied out with mhgu_aot_read into a bounded
// stack buffer and every len is checked against the real end of that copy, so no Guest pointer is ever
// dereferenced and a malformed packet stops the scan instead of reading past it.  Nothing is answered
// with a fabricated success: an unknown command keeps a non-zero result and says so once.
#include <stdint.h>
#include <string.h>

#include "hle.h"
#include "ipc.h"

// A log packet is a diagnostic, not a data transfer: the copy is bounded, and a longer packet is read up
// to the bound so the visible prefix still reaches the console.
#define LM_PACKET_MAX 4096u
#define LM_HEADER_SIZE 0x18u
#define LM_TEXT_MAX 1024u
// lm_result: the same shape as the other service-local results, module 2xx is not claimed here; the
// reference service answered nothing for an unknown command, this one reports an explicit invalid state.
#define LM_INVALID_ARG MAKE_RESULT(2, 6001)

static void lm_logger(Service *s, IpcReq *req, IpcResp *resp) {
    uint8_t packet[LM_PACKET_MAX];
    char line[LM_TEXT_MAX];
    IpcBuf *b;
    uint32_t want;
    size_t used = 0;
    mhgu_aot_result r;

    (void)s;
    if (req->cmd != 0u) {
        LOG("[lm] ILogger cmd %u unsupported\n", (unsigned)req->cmd);
        resp->result = R_INVALID_STATE;
        resp_size(resp, 4);
        return;
    }
    b = in_buf(req, 0);
    if (b == NULL || b->size == 0u || b->addr > UINT32_MAX) return;
    want = (b->size > LM_PACKET_MAX) ? LM_PACKET_MAX : (uint32_t)b->size;
    r = mhgu_aot_read((uint32_t)b->addr, want, packet);
    if (r.status != MHGU_AOT_OK) {
        LOG("[lm] packet read %08x+%x failed: status %d platform %d\n", (unsigned)b->addr, want,
            (int)r.status, r.platform_error);
        return;
    }
    if (want <= LM_HEADER_SIZE) return;

    line[0] = '\0';
    for (uint32_t p = LM_HEADER_SIZE; p + 2u <= want;) {
        uint8_t key = packet[p], len = packet[p + 1u];
        p += 2u;
        if (len > want - p) break;  // a field that would pass the real end of the copy stops the scan
        if (key == 2u || key == 4u || key == 5u || key == 6u || key == 7u) {
            const char *text = (const char *)(packet + p);
            size_t room = (used + 3u < sizeof line) ? (sizeof line - used - 3u) : 0u;
            size_t take = (len < room) ? len : room;
            if (take > 0u) {
                if (used > 0u) {
                    memcpy(line + used, " | ", 3);
                    used += 3;
                }
                memcpy(line + used, text, take);
                used += take;
                line[used] = '\0';
            }
        }
        p += len;
    }
    if (used > 0u) LOG("[lm] %s\n", line);
}

SERVICE("lm", lm) {
    (void)s;
    if (req->cmd == 0u) {
        ipc_return_object(resp, service_new("lm:ILogger", lm_logger, NULL));
        return;
    }
    LOG("[lm] cmd %u unsupported\n", (unsigned)req->cmd);
    resp->result = R_INVALID_STATE;
    resp_size(resp, 4);
}
