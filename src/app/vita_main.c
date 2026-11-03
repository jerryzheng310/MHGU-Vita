/* PSV runtime entry point (deployable Vita target).
 *
 * This is a *bounded original-entry runtime*, not a game.  It loads and verifies
 * the user-supplied original image, builds the segmented guest address space
 * (text/ro read-only, data writable copy, BSS writable with per-word knownness,
 * plus the explicit ctr-main-stack-10000000 profile in ctor mode), and then
 * runs the pinned original ARM entry -> BSS -> constructor fragment through
 * gr_backend_entry_ctor_ops.  It stops honestly at 0x00100008 and reports
 * "next block unsupported"; it never claims to have run the original engine and
 * never reports exit code 0.  The DEPLOYED path is now the explicit opt-in
 * continuous-startup profile: the same pinned prefix -> real SVC #0x21 -> four
 * wrapper words -> five caller words -> POP back to the saved LR -> five pinned
 * helper words that read TPIDRUR0 and store the mapped TLS base VA, and then it
 * keeps executing the ORIGINAL instruction stream it really finds at the PC
 * (decoded from the mapped word, with no per-PC table) until the first genuinely
 * unsupported encoding, user-mode SVC, unsupported memory form or the semantic
 * budget.  That chain really initialises the guest's own pool/lock metadata in
 * BSS; it is still a startup dependency, NOT the engine and NOT a menu, and the
 * caller, ctor, platform, kernel, wrapper, TLS and BSS-only entries keep their
 * own exact stop PCs.
 *
 * Exit codes come from gr_exit_code_for() in runtime_run.h:
 *   0  reserved: never produced (a bounded fragment is not the engine)
 *   1  loader/validation failure (missing, truncated, overlarge, short read,
 *      hash mismatch, map/layout failure)
 *   2  image loaded and verified; no full execution backend ran (either no
 *      backend installed, or only the bounded entry fragment ran)
 *   3  reporting itself failed (log or state file could not be written)
 *   4  backend refused guest state or guest memory (fail closed)
 *
 * Everything is written under ux0:data/mhxx/: runtime.log and
 * runtime_state.json.  The title id is MHXXPORT1.
 */
#include <stdio.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/types.h>

#include "backend_entry.h"
#include "log_file.h"
#include "runtime.h"
#include "runtime_run.h"
#include "state_json.h"
#include "vita_io.h"

#ifndef GR_BUILD_SOURCE_SHA
#define GR_BUILD_SOURCE_SHA "unset"
#endif
#ifndef GR_BUILD_CC_VERSION
#define GR_BUILD_CC_VERSION "unknown"
#endif

#define GR_DATA_DIR "ux0:data/mhxx"
#define GR_ASSET_DIR "ux0:/data/mhxx/data"
#define GR_LOG_PATH GR_DATA_DIR "/runtime.log"
#define GR_STATE_PATH GR_DATA_DIR "/runtime_state.json"
#define GR_STATE_MODE 0x1B6 /* 0666 */

/* The report size bound and the document itself come from state_json.h; this
 * file only performs the SDK file write of that document. */

/* Registers are printed as numbers only when the guest knownness mask says the
 * value was established by recompiled guest semantics; otherwise "null".  A
 * zeroed host slot is not a guest-known zero and must never be printed as 0.
 *
 * The document assembly (this helper included) lives in state_json.c so the
 * Vita build and the host fixture run the SAME formatter. */
/* (json_append_register / json_append_flag moved to state_json.c) */

/* Writes the machine-readable state file.  The document itself is assembled by
 * the portable formatter in state_json.c -- the same object the host fixture
 * runs -- so this function only supplies the build identity and performs the
 * SDK file I/O.  Returns 0 only when the whole document was written and the
 * descriptor closed cleanly; a document that does not fit is not written. */
static int write_state_json(const gr_outcome *outcome, const gr_log_file *logf, int log_available)
{
    char json[GR_STATE_JSON_MAX];
    gr_state_json_build build;
    size_t used;
    int written;
    SceUID fd;
    int close_rc;

    build.source_sha256 = GR_BUILD_SOURCE_SHA;
    build.cc_version = GR_BUILD_CC_VERSION;
    build.log_available = log_available;
    build.log_write_errors = (logf != NULL) ? logf->write_errors : -1;
    used = gr_state_json_format(json, sizeof(json), outcome, &build);
    if (used == 0u) {
        return -1;
    }

    fd = sceIoOpen(GR_STATE_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, GR_STATE_MODE);
    if (fd < 0) {
        return -1;
    }
    written = sceIoWrite(fd, json, (SceSize)used);
    close_rc = sceIoClose(fd);
    if (written != (int)used || close_rc != 0) {
        return -1;
    }
    return 0;
}

int main(void)
{
    gr_config config;
    gr_asset_source source;
    gr_log_file logf;
    gr_log log;
    gr_outcome outcome;
    gr_status status = GR_E_INVALID_ARG;
    int log_available = 0;
    int state_written = 0;
    int exit_code;

    log.fn = NULL;
    log.ctx = NULL;
    memset(&logf, 0, sizeof(logf));
    logf.fd = -1;
    logf.write_errors = -1; /* unknown until proven otherwise */

    if (gr_log_file_open(&logf, gr_vita_log_io(), GR_LOG_PATH) == GR_OK) {
        log_available = 1;
        log.fn = gr_log_file_line;
        log.ctx = &logf;
    }

    gr_log_emit(&log, "runtime: %s bounded entry runtime start (source=%s)", GR_TITLE_ID,
                GR_BUILD_SOURCE_SHA);
    gr_log_emit(&log, "runtime: compiler=%s", GR_BUILD_CC_VERSION);
    if (!log_available) {
        /* Cannot log this: the log is the thing that failed.  The state file and
         * the exit code carry it instead, both marked unavailable/failed. */
        logf.write_errors = -1;
    }

    config.asset_dir = GR_ASSET_DIR;
    gr_outcome_init(&outcome);

    if (gr_vita_asset_source_init(&source) != GR_OK) {
        gr_log_emit(&log, "runtime: asset source init failed");
        outcome.state = GR_STATE_ASSET_IO_FAILED;
        outcome.status = GR_E_INVALID_ARG;
        status = GR_E_INVALID_ARG;
    } else {
        /* Explicit arbiter-TLS profile is the deployed path.  It answers SVC #0x21
         * with the real Result 0 / real handle, really executes the four pinned
         * wrapper words (0x0012b118..0x0012b124), the five pinned caller words
         * (0x0012aac4..0x0012aad4) and then the five pinned helper words
         * (0x0012aae4..0x0012ab88): bl / mrc TPIDRUR0 / ldr literal / str into the
         * DATA word 0x00d3f578 / bx lr.  The MRC answers with the base VA of this
         * session's OWN mapped TLS region (0x1ff82000/0x200, poisoned, every word
         * guest-unknown -- never the Vita host TLS and never a constant) and the
         * store really commits through the guest map, so PC then comes from the
         * helper's real LR (0x0012aae8) and the run stops honestly there, without
         * fetching that PC.  No TLS content is read, no thread is scheduled and
         * this is not the original engine.  The continuous profile then really
         * executes the next original chain the run reaches (BL -> literal pool base
         * -> the pool/lock initialiser -> `ldrex`/`strex` -> POP back to the
         * restored PC) and stops honestly at the first word this model does not
         * implement.  The BSS-only, ctor, platform-prefix, kernel, four-word wrapper,
         * five-word caller and TLS entries stay available as explicit paths with
         * their exact previous stops: the platform prefix still refuses at
         * 0x0012b114, the kernel still stops at 0x0012b118, the wrapper at
         * 0x0012aac4, the caller at 0x0012aae4 and the TLS helper at 0x0012aae8. */
        status = gr_runtime_run_with_startup_backend(&config, &source, &log,
                                                     GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome);
        gr_log_emit(&log, "runtime: run finished state=%s status=%s steps=%lu",
                    gr_state_name(outcome.state), gr_status_name(outcome.status),
                    (unsigned long)outcome.instructions_executed);
        if (outcome.data_word_valid) {
            gr_log_emit(&log, "runtime: data_word va=0x%08lx value=0x%08lx",
                        (unsigned long)outcome.data_word_va,
                        (unsigned long)outcome.data_word_value);
        }
        /* "complete" is the BSS knownness fact, not a game state: it can be 1 while
         * the run's state stays UNSUPPORTED, and the log says both plainly. */
        gr_log_emit(&log, "runtime: bss_known=%lu/%lu complete=%u",
                    (unsigned long)outcome.bss_words_known,
                    (unsigned long)outcome.bss_words_total,
                    (unsigned int)outcome.guest_bss_complete);
        if (outcome.svc_attempts > 0u) {
            gr_log_emit(&log, "runtime: svc_attempts=%lu records=%u",
                        (unsigned long)outcome.svc_attempts,
                        (unsigned int)outcome.svc_record_count);
            for (size_t si = 0u; si < (size_t)outcome.svc_record_count &&
                                  si < GR_ENTRY_SVC_WITNESS; ++si) {
                const gr_entry_svc_record *rec = &outcome.svc_records[si];
                gr_log_emit(&log,
                            "runtime: svc[%u] pc=0x%08lx hle=%lu committed=%u "
                            "cpu_unchanged=%u out_w=%lu handle=%lu",
                            (unsigned)si, (unsigned long)rec->pc,
                            (unsigned long)rec->hle_result,
                            (unsigned)rec->committed,
                            (unsigned)rec->cpu_unchanged,
                            (unsigned long)rec->out_write_mask,
                            (unsigned long)rec->handle);
            }
        }
        if (outcome.kernel_profile) {
            gr_log_emit(&log,
                        "runtime: kernel neutral live=%lu created=%lu closed=%lu "
                        "last_handle=%lu last_handle_live=%u kind=%lu",
                        (unsigned long)outcome.kernel_live,
                        (unsigned long)outcome.kernel_created,
                        (unsigned long)outcome.kernel_closed,
                        (unsigned long)outcome.kernel_last_handle,
                        (unsigned int)outcome.kernel_last_handle_live,
                        (unsigned long)outcome.kernel_last_kind);
        }
    }

    if (write_state_json(&outcome, &logf, log_available) == 0) {
        state_written = 1;
        gr_log_emit(&log, "runtime: state written to %s", GR_STATE_PATH);
    } else {
        /* Reported only if the log is usable; the exit code covers the rest. */
        gr_log_emit(&log, "runtime: ERROR state file could not be written: %s", GR_STATE_PATH);
    }

    exit_code = gr_exit_code_for(status, &outcome, log_available, state_written,
                                 logf.write_errors);
    /* Honest wording: this exit code reports the bounded runtime's own outcome.  It
     * is NOT "2 = nothing worked" and NOT "0 = done": 0 is reserved for work that
     * actually executed the engine and is never produced here, and a non-zero code
     * is the expected, honest status of a bounded fragment that stopped where the
     * report says it stopped.  The code itself is unchanged. */
    gr_log_emit(&log, "runtime: exit=%d state=%s status=%s", exit_code,
                gr_state_name(outcome.state), gr_status_name(outcome.status));
    gr_log_emit(&log,
                "runtime: exit 0 is reserved for executed engine work and is never produced "
                "by this bounded runtime");

    /* A failed close is a reporting failure too: surface it in the exit code
     * rather than leaving a log that only looks complete. */
    if (gr_log_file_close(&logf) != GR_OK) {
        exit_code = GR_EXIT_REPORT_FAILED;
    }

    sceKernelExitProcess(exit_code);
    return exit_code;
}
