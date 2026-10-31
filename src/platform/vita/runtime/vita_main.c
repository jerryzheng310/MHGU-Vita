/* PSV runtime entry point (deployable Vita target).
 *
 * This is a *runtime bootstrap*, not a game: it loads and verifies the
 * user-supplied original image, builds the guest address map, and then reports
 * that no execution backend exists yet.  It never claims to have run the
 * original engine.
 *
 * Exit codes come from gr_exit_code_for() in runtime_run.h:
 *   0  reserved: never produced this round (nothing executed)
 *   1  loader/validation failure (missing, truncated, overlarge, short read,
 *      hash mismatch, map failure)
 *   2  image loaded and verified, but no execution backend exists, so zero
 *      guest instructions ran
 *   3  reporting itself failed (log could not be opened, log writes failed, or
 *      the state file could not be written); the underlying run state is still
 *      recorded, it is simply not presented as a normal result
 *
 * Everything is written under ux0:data/mhxx/: runtime.log and
 * runtime_state.json.  The title id is MHXXPORT1.
 */
#include <stdio.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/types.h>

#include "log_file.h"
#include "runtime.h"
#include "runtime_run.h"
#include "vita_io.h"

#ifndef GR_BUILD_SOURCE_SHA
#define GR_BUILD_SOURCE_SHA "unset"
#endif
#ifndef GR_BUILD_CC_VERSION
#define GR_BUILD_CC_VERSION "unknown"
#endif

#define GR_DATA_DIR "ux0:data/mhxx"
#define GR_LOG_PATH GR_DATA_DIR "/runtime.log"
#define GR_STATE_PATH GR_DATA_DIR "/runtime_state.json"
#define GR_STATE_MODE 0x1B6 /* 0666 */

/* Writes the machine-readable state file.  Returns 0 only when the whole
 * document was written and the descriptor closed cleanly. */
static int write_state_json(const gr_outcome *outcome, const gr_log_file *logf, int log_available)
{
    char json[1400];
    int len;
    int written;
    SceUID fd;
    int close_rc;

    len = snprintf(json, sizeof(json),
                   "{\n"
                   "  \"title_id\": \"%s\",\n"
                   "  \"kind\": \"runtime-bootstrap\",\n"
                   "  \"state\": \"%s\",\n"
                   "  \"status\": \"%s\",\n"
                   "  \"backend\": \"null-unsupported\",\n"
                   "  \"backend_available\": %d,\n"
                   "  \"instructions_executed\": %lu,\n"
                   "  \"attempted_execution\": %d,\n"
                   "  \"code_len\": %lu,\n"
                   "  \"exheader_len\": %lu,\n"
                   "  \"crs_len\": %lu,\n"
                   "  \"code_sha256\": \"%s\",\n"
                   "  \"exheader_sha256\": \"%s\",\n"
                   "  \"crs_sha256\": \"%s\",\n"
                   "  \"code_hash_verified\": %d,\n"
                   "  \"exheader_hash_verified\": %d,\n"
                   "  \"crs_hash_verified\": %d,\n"
                   "  \"mapped_regions\": %lu,\n"
                   "  \"code_word0_valid\": %d,\n"
                   "  \"code_word0\": %lu,\n"
                   "  \"config_memory_probe\": \"%s\",\n"
                   "  \"log_available\": %d,\n"
                   "  \"log_write_errors\": %d,\n"
                   "  \"reason\": \"%s\",\n"
                   "  \"source_sha256\": \"%s\",\n"
                   "  \"cc_version\": \"%s\"\n"
                   "}\n",
                   GR_TITLE_ID, gr_state_name(outcome->state), gr_status_name(outcome->status),
                   outcome->backend_available, (unsigned long)outcome->instructions_executed,
                   0 /* attempted_execution: no backend was installed */,
                   (unsigned long)outcome->code_len, (unsigned long)outcome->exheader_len,
                   (unsigned long)outcome->crs_len, outcome->code_sha256,
                   outcome->exheader_sha256, outcome->crs_sha256, outcome->code_hash_verified,
                   outcome->exheader_hash_verified, outcome->crs_hash_verified,
                   (unsigned long)outcome->mapped_regions, outcome->code_word0_valid,
                   (unsigned long)outcome->code_word0,
                   gr_status_name(outcome->config_memory_probe_status), log_available,
                   logf->write_errors, outcome->reason, GR_BUILD_SOURCE_SHA,
                   GR_BUILD_CC_VERSION);
    if (len < 0 || (size_t)len >= sizeof(json)) {
        return -1;
    }
    fd = sceIoOpen(GR_STATE_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, GR_STATE_MODE);
    if (fd < 0) {
        return -1;
    }
    written = sceIoWrite(fd, json, (SceSize)len);
    close_rc = sceIoClose(fd);
    if (written != len || close_rc != 0) {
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

    gr_log_emit(&log, "runtime: %s bootstrap start (source=%s)", GR_TITLE_ID, GR_BUILD_SOURCE_SHA);
    gr_log_emit(&log, "runtime: compiler=%s", GR_BUILD_CC_VERSION);
    if (!log_available) {
        /* Cannot log this: the log is the thing that failed.  The state file and
         * the exit code carry it instead, both marked unavailable/failed. */
        logf.write_errors = -1;
    }

    config.asset_dir = GR_DATA_DIR;
    gr_outcome_init(&outcome);

    if (gr_vita_asset_source_init(&source) != GR_OK) {
        gr_log_emit(&log, "runtime: asset source init failed");
        outcome.state = GR_STATE_ASSET_IO_FAILED;
        outcome.status = GR_E_INVALID_ARG;
        status = GR_E_INVALID_ARG;
    } else {
        status = gr_runtime_run(&config, &source, &log, &outcome);
        gr_log_emit(&log, "runtime: run finished state=%s status=%s executed=%lu",
                    gr_state_name(outcome.state), gr_status_name(outcome.status),
                    (unsigned long)outcome.instructions_executed);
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
    gr_log_emit(&log, "runtime: exit=%d (0 would mean executed work)", exit_code);

    /* A failed close is a reporting failure too: surface it in the exit code
     * rather than leaving a log that only looks complete. */
    if (gr_log_file_close(&logf) != GR_OK) {
        exit_code = GR_EXIT_REPORT_FAILED;
    }

    sceKernelExitProcess(exit_code);
    return exit_code;
}
