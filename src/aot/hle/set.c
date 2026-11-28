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
// locale to ask: the current language comes from the real Vita system parameter, through the provider this
// file exports (rt_settings_language(), the same one am cmd 21 answers with).  What is built in stays
// built in: cmd 2 converts the index the guest sends, and cmd 1/5/3/6 expose the Switch protocol's own
// language table -- a capability table of the codes nn::settings names, not a claim that this Vita system
// software renders that language or that the title ships data for it.  The region (cmd 4) and the set:sys
// firmware record stay this port's fixed values; a real region/firmware mapping is not part of this round.
//
// Buffer arguments are guest descriptors (b/c for out, a/x for in) whose addr and size stay guest
// addresses.  The language list is filled in a stack array and handed over by ONE checked mhgu_aot_write
// copy; the previous version looped ST8 one byte at a time over the whole 144-byte answer.  The byte-wise
// ST8 writes that remain here are exactly what ipc.h requires.  A missing or invalid buffer descriptor is
// a reported failure, never a write to guest address 0; a legal buffer that is merely short is truncated to
// its capacity and answers the reduced count, and a list of zero entries performs no write at all -- the
// partial-answer semantics of a short buffer are unchanged from the previous version.  What that version
// really got wrong is reading the payload instead of the descriptors, the shape of bug that turns into an
// st32 to 0.
#include <pthread.h>  // used directly here: g_set_lock and g_lang_log_lock, not only the one kernel.h pulls in
#include <stdint.h>
#include <string.h>

#include <psp2/apputil.h>       // sceAppUtilSystemParamGetInt: the real device language (boot ran AppUtilInit)
#include <psp2/system_param.h>  // SCE_SYSTEM_PARAM_ID_LANG and the SCE_SYSTEM_PARAM_LANG_* values

#include "ipc.h"  // pulls kernel.h -> rt.h: LOG, the ST8/LD32 bridge macros, the checked copy, R_* results

typedef struct { const char *iface; uint32_t cmd; } SetSeen;
#define SET_SEEN_MAX 64
static SetSeen g_seen[SET_SEEN_MAX];
static int g_seen_n;
static pthread_mutex_t g_set_lock = PTHREAD_MUTEX_INITIALIZER;

// The table is shared by every guest thread, so the lookup and the insert happen under g_set_lock: the
// previous version read and grew it with no lock, and a full table still answered "first time".  A full
// table now answers false (a 65th distinct command stays silent rather than being announced as new).
// LOG runs in the caller, after the unlock, and every iface argument in this file is a string literal --
// no dynamic pointer and no guest/native work happens inside the lock.
static bool set_once(const char *iface, uint32_t cmd) {
    bool first = true;

    pthread_mutex_lock(&g_set_lock);
    for (int i = 0; i < g_seen_n; i++)
        if (g_seen[i].cmd == cmd && strcmp(g_seen[i].iface, iface) == 0) { first = false; break; }
    if (first) {
        if (g_seen_n < SET_SEEN_MAX) {
            g_seen[g_seen_n].iface = iface;
            g_seen[g_seen_n].cmd = cmd;
            g_seen_n++;
        } else {
            first = false;  // full table: stay silent, never claim a sighting this line was not stored for
        }
    }
    pthread_mutex_unlock(&g_set_lock);
    return first;
}

// The language table is the reference's, and it is the real Switch language order: the guest matches its
// own UI text against these codes.
static const char *const languages[] = {"ja", "en-US", "fr", "de", "it", "es", "zh-CN", "ko", "nl",
                                        "pt", "ru", "zh-TW", "en-GB", "fr-CA", "es-419", "zh-Hans",
                                        "zh-Hant", "pt-BR"};
#define NLANG ((int)(sizeof languages / sizeof *languages))

// The region this port presents: the same default the reference uses when nothing is configured
// (region 2 = Europe).
#define PORT_REGION 2u
// The language the reference answers with when nothing is configured, and this port's answer whenever the
// device parameter is unavailable or has no code in the table below.
#define PORT_LANGUAGE "en-US"

// ---- the current system language, shared with am cmd 21 (the contract is the one in rt.h)
// The mapping is the one am.c used before, value for value, and the default is unchanged.  Its lines use
// their own bounded counters instead of the cmd table, so no dynamic string is ever stored in that table.
#define SET_LANG_LOG_MAX 1  // one lang_id -> code line per process: device evidence, not a per-call trace
#define SET_LANG_BAD_MAX 4  // a bounded number of failure lines, never one per call
static pthread_mutex_t g_lang_log_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_lang_ok_log, g_lang_bad_log, g_lang_unmapped_log;

static bool set_lang_log_allow(int *count, int max) {
    bool allow;

    pthread_mutex_lock(&g_lang_log_lock);  // the counter only: the sceAppUtil read and LOG stay outside
    allow = *count < max;
    if (allow) (*count)++;
    pthread_mutex_unlock(&g_lang_log_lock);
    return allow;
}

const char *rt_settings_language(void) {
    int lang = 0;
    const char *code;

    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang) != 0) {
        if (set_lang_log_allow(&g_lang_bad_log, SET_LANG_BAD_MAX))
            LOG("[set] language: the device parameter is unavailable, answering " PORT_LANGUAGE "\n");
        return PORT_LANGUAGE;
    }
    switch (lang) {
    case SCE_SYSTEM_PARAM_LANG_JAPANESE: code = "ja"; break;
    case SCE_SYSTEM_PARAM_LANG_ENGLISH_US: code = "en-US"; break;
    case SCE_SYSTEM_PARAM_LANG_FRENCH: code = "fr"; break;
    case SCE_SYSTEM_PARAM_LANG_SPANISH: code = "es"; break;
    case SCE_SYSTEM_PARAM_LANG_GERMAN: code = "de"; break;
    case SCE_SYSTEM_PARAM_LANG_ITALIAN: code = "it"; break;
    case SCE_SYSTEM_PARAM_LANG_DUTCH: code = "nl"; break;
    case SCE_SYSTEM_PARAM_LANG_PORTUGUESE_PT: code = "pt"; break;
    case SCE_SYSTEM_PARAM_LANG_RUSSIAN: code = "ru"; break;
    case SCE_SYSTEM_PARAM_LANG_KOREAN: code = "ko"; break;
    case SCE_SYSTEM_PARAM_LANG_CHINESE_S: code = "zh-CN"; break;
    case SCE_SYSTEM_PARAM_LANG_CHINESE_T: code = "zh-TW"; break;
    default: code = NULL; break;
    }
    if (code == NULL) {  // a real Vita language this table has no name for: the reference default, logged
        if (set_lang_log_allow(&g_lang_unmapped_log, SET_LANG_BAD_MAX))
            LOG("[set] language id %d has no code in this table, answering " PORT_LANGUAGE "\n", lang);
        return PORT_LANGUAGE;
    }
    if (set_lang_log_allow(&g_lang_ok_log, SET_LANG_LOG_MAX))
        LOG("[set] current language id %d -> %s (device system parameter)\n", lang, code);
    return code;
}

// Horizon language codes are the first eight bytes of the code string, little endian, zero padded.
static uint64_t lang_code(const char *s) {
    uint64_t v = 0;
    size_t n = strlen(s);
    if (n > 8) n = 8;
    memcpy(&v, s, n);
    return v;
}

// Fill an out buffer with the fixed-width language codes, then report how many fit.  The answer is built
// in a stack array (NLANG * 8 bytes, 144 today: 8-byte zero-padded codes, exactly the guest's layout) and
// handed over by one mhgu_aot_write, so the whole list is a single checked copy instead of 144 ST8 calls.
// The bytes the guest sees are unchanged: memcpy of the code over a zeroed 8-byte slot is the same little-
// endian, zero-padded word the previous loop stored, with no host-endianness assumption in this function.
// The count goes in the response payload (not into the buffer), which is what the guest's reader expects.
static void language_list(IpcReq *req, IpcResp *resp, int max) {
    uint8_t buf[NLANG * 8];
    IpcBuf *b;
    int n = 0;

    // One logical output span: at most one B and one C descriptor, at least one of them, and the pair may
    // only be the auto-select shape where one side has size 0.  Two live buffers are two different answers
    // and are refused, as is any A/X buffer, handle or domain input on this command.
    if (req->nb > 1 || req->nc > 1 || (req->nb == 0 && req->nc == 0) ||
        (req->nb == 1 && req->nc == 1 && req->b[0].size != 0 && req->c[0].size != 0) ||
        req->na || req->nx || req->ncopy || req->nmove || req->ndomain_in) {
        if (set_once("set", req->cmd | 0x40000000u))
            LOG("[set] cmd %u: expected one output buffer, got %u+%u out / %u+%u in buffers, "
                "%u+%u handles, %u domain in\n", (unsigned)req->cmd, (unsigned)req->nb, (unsigned)req->nc,
                (unsigned)req->na, (unsigned)req->nx, (unsigned)req->ncopy, (unsigned)req->nmove,
                (unsigned)req->ndomain_in);
        resp->result = R_INVALID_STATE;
        OUT(int32_t, 0) = 0;  // a refusal reports no count, and the guest reads the Result first
        resp_size(resp, 4);
        return;
    }
    b = out_buf(req, 0);  // prefers the descriptor that really carries a size
    if (b == NULL) {
        if (set_once("set", req->cmd))
            LOG("[set] cmd %u: no out buffer descriptor, the list cannot be written\n", (unsigned)req->cmd);
        resp->result = R_INVALID_ADDRESS;
        OUT(int32_t, 0) = 0;
        resp_size(resp, 4);
        return;
    }
    if (b->size != 0 && (b->addr > 0xFFFFFFFFull || b->size > 0xFFFFFFFFull)) {
        if (set_once("set", req->cmd | 0x40000000u))
            LOG("[set] cmd %u: out buffer 0x%llx+%llu is not a 32-bit guest span\n", (unsigned)req->cmd,
                (unsigned long long)b->addr, (unsigned long long)b->size);
        resp->result = R_INVALID_ADDRESS;
        OUT(int32_t, 0) = 0;
        resp_size(resp, 4);
        return;
    }
    memset(buf, 0, sizeof buf);  // the padding every unused byte of a slot keeps
    while (n < max && n < NLANG && (uint64_t)(n + 1) * 8u <= b->size) {
        size_t len = strlen(languages[n]);
        memcpy(buf + (size_t)n * 8u, languages[n], len < 8u ? len : 8u);
        n++;
    }
    if (n != 0) {  // a zero-size buffer, or one too small for even one entry, writes nothing at all
        mhgu_aot_result w = mhgu_aot_write((uint32_t)b->addr, (uint32_t)n * 8u, buf);
        if (w.status != MHGU_AOT_OK) {  // the range/permission answer of the bridge, never a silent partial write
            if (set_once("set", req->cmd | 0x40000000u))
                LOG("[set] cmd %u: the checked copy to 0x%08x+%u failed (status %d)\n", (unsigned)req->cmd,
                    (unsigned)(uint32_t)b->addr, (unsigned)n * 8u, (int)w.status);
            resp->result = R_INVALID_ADDRESS;
            OUT(int32_t, 0) = 0;  // no success count on a failed copy
            resp_size(resp, 4);
            return;
        }
    }
    if (set_once("set", req->cmd | 0x80000000u))  // a distinct key for the success line
        LOG("[set] cmd %u (language list): %d of %d entries written\n", (unsigned)req->cmd, n, max);
    OUT(int32_t, 0) = n;
    resp_size(resp, 4);
}

SERVICE("set", set) {
    (void)s;
    switch (req->cmd) {
    case 0: {  // GetLanguageCode: the device's own language, through the shared provider
        const char *code = rt_settings_language();
        OUT(uint64_t, 0) = lang_code(code);  // the same raw 8-byte, zero-padded code word as before
        resp_size(resp, 8);
        if (set_once("set", req->cmd)) LOG("[set] cmd 0 (language code): %s\n", code);
        break;
    }
    case 1:  // language list, capped as the reference caps it
        language_list(req, resp, 15);
        break;
    case 2: {  // language code of the index the guest sent: a conversion, not the current language
        uint32_t i;
        const char *name;

        if (req->data == NULL || req->data_size < 4u) {  // the index has to really be there
            if (set_once("set", req->cmd | 0x40000000u))
                LOG("[set] cmd 2: short request (%u raw bytes), no index is read\n",
                    (unsigned)req->data_size);
            resp->result = R_INVALID_ADDRESS;
            resp_size(resp, 4);
            break;
        }
        memcpy(&i, req->data, sizeof i);  // checked length + memcpy: no unaligned dereference
        name = i < (uint32_t)NLANG ? languages[i] : NULL;  // out of range never reads past the table
        OUT(uint64_t, 0) = name != NULL ? lang_code(name) : 0u;  // out of range keeps answering 0
        resp_size(resp, 8);
        if (set_once("set", req->cmd))
            LOG("[set] cmd 2 (language code of index %u): %s\n", (unsigned)i,
                name != NULL ? name : "out of range -> 0");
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
