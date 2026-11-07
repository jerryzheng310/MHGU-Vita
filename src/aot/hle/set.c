// set / set:sys -- nn::settings.
//
// The guest asks sm for "set" during its own start-up, and an unregistered service makes sm answer the
// service-domain result 0x1015, which this title turns into nn::diag::AbortImpl and a process exit.  What
// the guest actually sends is what matters: the first device run of this file showed `set` cmd 5 and then
// cmd 2, which are the language list and the language-code query, not the object-open commands the first
// version of this file guessed at.
//
// The command numbers and their semantics are the ones the reference implementation uses for this same
// title (references/MHGURecomp/runtime/services/misc.c, SERVICE("set", ...) and SERVICE("set:sys", ...)):
//   0 GetLanguageCode, 1 language list capped at 15, 2 language code of an index, 3 -> 15,
//   4 GetRegionCode, 5 language list, 6 -> NLANG, 8 -> 0.
// The reference reads its answers from the host locale (MHGU_LANG / MHGU_REGION).  This port has no host
// locale to ask, so it answers the values it is built for and says so once per command in the log.
//
// Buffer arguments are guest descriptors (b/c for out, a/x for in) whose addr and size stay guest
// addresses; every byte is written through ST8/ST32 and every read through LD32, exactly as ipc.h
// requires.  A missing or too-small buffer is a reported failure, never a write to guest address 0 --
// the previous version of this file read the payload instead of the descriptors, which is the shape of
// bug that turns into an st32 to 0.
#include <stdint.h>
#include <string.h>

#include "ipc.h"  // pulls kernel.h -> rt.h, which defines LOG and the ST8/LD32 bridge macros

typedef struct { const char *iface; uint32_t cmd; } SetSeen;
#define SET_SEEN_MAX 64
static SetSeen g_seen[SET_SEEN_MAX];
static int g_seen_n;

static bool set_once(const char *iface, uint32_t cmd) {
    for (int i = 0; i < g_seen_n; i++)
        if (g_seen[i].cmd == cmd && strcmp(g_seen[i].iface, iface) == 0) return false;
    if (g_seen_n < SET_SEEN_MAX) {
        g_seen[g_seen_n].iface = iface;
        g_seen[g_seen_n].cmd = cmd;
        g_seen_n++;
    }
    return true;
}

// The language table is the reference's, and it is the real Switch language order: the guest matches its
// own UI text against these codes.
static const char *const languages[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl",
                                        "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans",
                                        "zh-Hant", "pt-BR"};
#define NLANG ((int)(sizeof languages / sizeof *languages))

// The language and region this port presents: the same defaults the reference uses when nothing is
// configured (en-US, region 2 = Europe).
#define PORT_LANGUAGE "en-US"
#define PORT_REGION 2u

// Horizon language codes are the first eight bytes of the code string, little endian, zero padded.
static uint64_t lang_code(const char *s) {
    uint64_t v = 0;
    size_t n = strlen(s);
    if (n > 8) n = 8;
    memcpy(&v, s, n);
    return v;
}

// Fill an out buffer with 64-bit language codes, then report how many fit.  The count goes in the response
// payload (not into the buffer), which is what the guest's own reader expects.
static void language_list(IpcReq *req, IpcResp *resp, int max) {
    IpcBuf *b = out_buf(req, 0);
    int n = 0;
    if (b != NULL) {
        for (; n < max && n < NLANG && (uint64_t)(n + 1) * 8u <= b->size; n++) {
            uint64_t code = lang_code(languages[n]);
            for (unsigned k = 0; k < 8u; k++) ST8(b->addr + (uint32_t)n * 8u + k, (uint8_t)(code >> (8u * k)));
        }
    } else if (set_once("set", req->cmd)) {
        LOG("[set] cmd %u: no out buffer descriptor, the list cannot be written\n", (unsigned)req->cmd);
    }
    if (b != NULL && set_once("set", req->cmd | 0x80000000u))  // a distinct key for the success line
        LOG("[set] cmd %u (language list): %d of %d entries written\n", (unsigned)req->cmd, n, max);
    OUT(int32_t, 0) = n;
    resp_size(resp, 4);
}

SERVICE("set", set) {
    (void)s;
    switch (req->cmd) {
    case 0:  // GetLanguageCode
        OUT(uint64_t, 0) = lang_code(PORT_LANGUAGE);
        resp_size(resp, 8);
        if (set_once("set", req->cmd)) LOG("[set] cmd 0 (language code): " PORT_LANGUAGE "\n");
        break;
    case 1:  // language list, capped as the reference caps it
        language_list(req, resp, 15);
        break;
    case 2: {  // language code of an index
        uint32_t i = IN(uint32_t, 0);
        OUT(uint64_t, 0) = i < (uint32_t)NLANG ? lang_code(languages[i]) : 0u;
        resp_size(resp, 8);
        if (set_once("set", req->cmd))
            LOG("[set] cmd 2 (language code of index %u): %s\n", (unsigned)i,
                i < (uint32_t)NLANG ? languages[i] : "out of range -> 0");
        break;
    }
    case 3:
        OUT(int32_t, 0) = 15;
        resp_size(resp, 4);
        if (set_once("set", req->cmd)) LOG("[set] cmd 3: 15\n");
        break;
    case 4:  // GetRegionCode
        OUT(uint32_t, 0) = PORT_REGION;
        resp_size(resp, 4);
        if (set_once("set", req->cmd)) LOG("[set] cmd 4 (region): %u\n", (unsigned)PORT_REGION);
        break;
    case 5:  // the full language list
        language_list(req, resp, NLANG);
        break;
    case 6:
        OUT(int32_t, 0) = NLANG;
        resp_size(resp, 4);
        if (set_once("set", req->cmd)) LOG("[set] cmd 6 (language count): %d\n", NLANG);
        break;
    case 8:
        OUT(uint8_t, 0) = 0;
        resp_size(resp, 1);
        if (set_once("set", req->cmd)) LOG("[set] cmd 8: 0\n");
        break;
    default:
        if (set_once("set", req->cmd)) LOG("[set] cmd %u: neutral all-zero answer\n", (unsigned)req->cmd);
        resp_size(resp, 0x10);
        break;
    }
}

SERVICE("set:sys", set_sys) {
    (void)s;
    switch (req->cmd) {
    case 3:
    case 4: {  // GetFirmwareVersion: a fixed 0x100-byte record, the shape the reference fills
        IpcBuf *b = out_buf(req, 0);
        if (b == NULL || b->size < 0x100u) {
            if (set_once("set:sys", req->cmd))
                LOG("[set:sys] cmd %u: firmware version needs a 0x100-byte out buffer\n", (unsigned)req->cmd);
            resp_size(resp, 0);
            break;
        }
        for (uint32_t i = 0; i < 0x100u; i++) ST8(b->addr + i, 0);
        // The version this port reports is its own: 1.0.0, not a Switch system version it cannot know.
        static const char *const ver = "1.0.0";
        static const char *const disp = "1.0.0-1.0";
        for (uint32_t i = 0; i <= 5u; i++) ST8(b->addr + 0x68u + i, (uint8_t)ver[i]);
        for (uint32_t i = 0; i <= 9u; i++) ST8(b->addr + 0x80u + i, (uint8_t)disp[i]);
        ST8(b->addr + 0u, 1);
        ST8(b->addr + 4u, 1);
        if (set_once("set:sys", req->cmd)) LOG("[set:sys] cmd %u (firmware): 1.0.0\n", (unsigned)req->cmd);
        break;
    }
    case 23:
        OUT(uint32_t, 0) = 1;
        resp_size(resp, 4);
        if (set_once("set:sys", req->cmd)) LOG("[set:sys] cmd 23: 1\n");
        break;
    default:
        if (set_once("set:sys", req->cmd))
            LOG("[set:sys] cmd %u: neutral all-zero answer\n", (unsigned)req->cmd);
        resp_size(resp, 0x10);
        break;
    }
}
