/* PSV runtime entry point (deployable Vita target).
 *
 * This is a *bounded original-entry runtime*, not a game.  It loads and verifies
 * the user-supplied original image, builds the segmented guest address space
 * (text/ro read-only, data writable copy, BSS writable with per-word knownness,
 * plus the explicit ctr-main-stack-10000000 profile in ctor mode), and then
 * runs the pinned original ARM entry -> BSS -> constructor fragment through
 * gr_backend_entry_ctor_ops.  It stops honestly at 0x00100008 and reports
 * "next block unsupported"; it never claims to have run the original engine and
 * never reports exit code 0.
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
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/types.h>

#include "backend_entry.h"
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

/* Bounded report: the whole document must stay far below 64 KiB (the record is
 * not a place to dump 117,081 BSS words or the knownness bitmap). */
#define GR_STATE_JSON_MAX 6144

static int json_append(char *buf, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list args;
    int written;

    if (*used >= cap) {
        return -1;
    }
    va_start(args, fmt);
    written = vsnprintf(buf + *used, cap - *used, fmt, args);
    va_end(args);
    if (written < 0 || (size_t)written >= cap - *used) {
        return -1;
    }
    *used += (size_t)written;
    return 0;
}

/* Registers are printed as numbers only when the guest knownness mask says the
 * value was established by recompiled guest semantics; otherwise "null".  A
 * zeroed host slot is not a guest-known zero and must never be printed as 0. */
static int json_append_register(char *buf, size_t cap, size_t *used, const gr_outcome *outcome,
                                const char *name, unsigned index, const char *separator)
{
    if ((outcome->guest_r_known_mask >> index) & 1u) {
        return json_append(buf, cap, used, "    \"%s\": %lu%s\n", name,
                           (unsigned long)outcome->guest_r[index], separator);
    }
    return json_append(buf, cap, used, "    \"%s\": null%s\n", name, separator);
}

static int json_append_flag(char *buf, size_t cap, size_t *used, const gr_outcome *outcome,
                            const char *name, uint8_t mask, uint32_t value, const char *separator)
{
    if ((outcome->guest_cpsr_known & mask) != 0u) {
        return json_append(buf, cap, used, "    \"%s\": %u%s\n", name,
                           (unsigned int)((value & mask) ? 1u : 0u), separator);
    }
    return json_append(buf, cap, used, "    \"%s\": null%s\n", name, separator);
}

/* Writes the machine-readable state file.  Returns 0 only when the whole
 * document was written and the descriptor closed cleanly. */
static int write_state_json(const gr_outcome *outcome, const gr_log_file *logf, int log_available)
{
    char json[GR_STATE_JSON_MAX];
    size_t used = 0u;
    size_t i;
    int written;
    int ok = 1;
    SceUID fd;
    int close_rc;

    json[0] = '\0';
    ok &= json_append(json, sizeof(json), &used, "{\n");
    ok &= json_append(json, sizeof(json), &used, "  \"title_id\": \"%s\",\n", GR_TITLE_ID);
    ok &= json_append(json, sizeof(json), &used, "  \"kind\": \"runtime-entry-ctor-stack-fragment\",\n");
    ok &= json_append(json, sizeof(json), &used, "  \"state\": \"%s\",\n",
                      gr_state_name(outcome->state));
    ok &= json_append(json, sizeof(json), &used, "  \"status\": \"%s\",\n",
                      gr_status_name(outcome->status));
    ok &= json_append(json, sizeof(json), &used, "  \"backend\": \"%s\",\n",
                      outcome->backend_name[0] != '\0' ? outcome->backend_name
                                                       : "null-unsupported");
    ok &= json_append(json, sizeof(json), &used, "  \"backend_available\": %d,\n",
                      outcome->backend_available);
    ok &= json_append(json, sizeof(json), &used, "  \"attempted_execution\": %d,\n",
                      outcome->attempted_execution);
    ok &= json_append(json, sizeof(json), &used, "  \"instructions_executed\": %lu,\n",
                      (unsigned long)outcome->instructions_executed);
    ok &= json_append(json, sizeof(json), &used, "  \"guest_semantic_steps\": %lu,\n",
                      (unsigned long)outcome->guest_semantic_steps);
    ok &= json_append(json, sizeof(json), &used, "  \"guest_memory_writes\": %lu,\n",
                      (unsigned long)outcome->guest_memory_writes);
    ok &= json_append(json, sizeof(json), &used, "  \"entry_mode\": %u,\n",
                      (unsigned int)outcome->entry_mode);
    ok &= json_append(json, sizeof(json), &used, "  \"code_len\": %lu,\n",
                      (unsigned long)outcome->code_len);
    ok &= json_append(json, sizeof(json), &used, "  \"exheader_len\": %lu,\n",
                      (unsigned long)outcome->exheader_len);
    ok &= json_append(json, sizeof(json), &used, "  \"crs_len\": %lu,\n",
                      (unsigned long)outcome->crs_len);
    ok &= json_append(json, sizeof(json), &used, "  \"code_sha256\": \"%s\",\n",
                      outcome->code_sha256);
    ok &= json_append(json, sizeof(json), &used, "  \"exheader_sha256\": \"%s\",\n",
                      outcome->exheader_sha256);
    ok &= json_append(json, sizeof(json), &used, "  \"crs_sha256\": \"%s\",\n",
                      outcome->crs_sha256);
    ok &= json_append(json, sizeof(json), &used, "  \"code_hash_verified\": %d,\n",
                      outcome->code_hash_verified);
    ok &= json_append(json, sizeof(json), &used, "  \"exheader_hash_verified\": %d,\n",
                      outcome->exheader_hash_verified);
    ok &= json_append(json, sizeof(json), &used, "  \"crs_hash_verified\": %d,\n",
                      outcome->crs_hash_verified);
    ok &= json_append(json, sizeof(json), &used, "  \"mapped_regions\": %lu,\n",
                      (unsigned long)outcome->mapped_regions);
    ok &= json_append(json, sizeof(json), &used, "  \"code_word0_valid\": %d,\n",
                      outcome->code_word0_valid);
    ok &= json_append(json, sizeof(json), &used, "  \"code_word0\": %lu,\n",
                      (unsigned long)outcome->code_word0);
    ok &= json_append(json, sizeof(json), &used, "  \"config_memory_probe\": \"%s\",\n",
                      gr_status_name(outcome->config_memory_probe_status));

    /* Guest CPU view.  Unknown values are null, never 0. */
    ok &= json_append(json, sizeof(json), &used, "  \"guest\": {\n");
    ok &= json_append(json, sizeof(json), &used, "    \"state_known\": %d,\n",
                      outcome->guest_state_known);
    if (outcome->guest_state_known) {
        ok &= json_append(json, sizeof(json), &used, "    \"pc\": %lu,\n",
                          (unsigned long)outcome->guest_pc);
        ok &= json_append(json, sizeof(json), &used, "    \"arm_state\": \"%s\",\n",
                          outcome->guest_arm_state ? "ARM" : "THUMB_UNSUPPORTED");
    } else {
        ok &= json_append(json, sizeof(json), &used, "    \"pc\": null,\n");
        ok &= json_append(json, sizeof(json), &used, "    \"arm_state\": null,\n");
    }
    ok &= json_append(json, sizeof(json), &used, "    \"register_known_mask\": %lu,\n",
                      (unsigned long)outcome->guest_r_known_mask);
    ok &= json_append(json, sizeof(json), &used, "    \"registers\": {\n");
    ok &= json_append_register(json, sizeof(json), &used, outcome, "r0", 0u, ",");
    ok &= json_append_register(json, sizeof(json), &used, outcome, "r1", 1u, ",");
    ok &= json_append_register(json, sizeof(json), &used, outcome, "r2", 2u, ",");
    ok &= json_append_register(json, sizeof(json), &used, outcome, "r3", 3u, ",");
    ok &= json_append_register(json, sizeof(json), &used, outcome, "sp", 13u, ",");
    ok &= json_append_register(json, sizeof(json), &used, outcome, "lr", 14u, "");
    ok &= json_append(json, sizeof(json), &used, "    },\n");
    ok &= json_append(json, sizeof(json), &used, "    \"nzcv_known_mask\": %u,\n",
                      (unsigned int)outcome->guest_cpsr_known);
    ok &= json_append(json, sizeof(json), &used, "    \"nzcv\": {\n");
    ok &= json_append_flag(json, sizeof(json), &used, outcome, "N", 0x8u, outcome->guest_cpsr_nzcv,
                           ",");
    ok &= json_append_flag(json, sizeof(json), &used, outcome, "Z", 0x4u, outcome->guest_cpsr_nzcv,
                           ",");
    ok &= json_append_flag(json, sizeof(json), &used, outcome, "C", 0x2u, outcome->guest_cpsr_nzcv,
                           ",");
    ok &= json_append_flag(json, sizeof(json), &used, outcome, "V", 0x1u, outcome->guest_cpsr_nzcv,
                           "");
    ok &= json_append(json, sizeof(json), &used, "    }\n");
    ok &= json_append(json, sizeof(json), &used, "  },\n");
    ok &= json_append(json, sizeof(json), &used, "  \"bss\": {\n");
    ok &= json_append(json, sizeof(json), &used, "    \"bytes\": %lu,\n",
                      (unsigned long)outcome->bss_bytes);
    ok &= json_append(json, sizeof(json), &used, "    \"words_total\": %lu,\n",
                      (unsigned long)outcome->bss_words_total);
    ok &= json_append(json, sizeof(json), &used, "    \"words_known\": %lu,\n",
                      (unsigned long)outcome->bss_words_known);
    ok &= json_append(json, sizeof(json), &used, "    \"complete\": %d\n",
                      outcome->guest_bss_complete);
    ok &= json_append(json, sizeof(json), &used, "  },\n");

    /* Bounded witness: at most 8 BSS words, each number or null by knownness. */
    ok &= json_append(json, sizeof(json), &used, "  \"bss_witness\": {");
    ok &= json_append(json, sizeof(json), &used, "\"count\": %lu, \"known_mask\": %u, \"words\": [",
                      (unsigned long)outcome->bss_witness_count,
                      (unsigned int)(outcome->bss_witness_known[0] |
                                     (outcome->bss_witness_known[1] << 1) |
                                     (outcome->bss_witness_known[2] << 2) |
                                     (outcome->bss_witness_known[3] << 3) |
                                     (outcome->bss_witness_known[4] << 4) |
                                     (outcome->bss_witness_known[5] << 5) |
                                     (outcome->bss_witness_known[6] << 6) |
                                     (outcome->bss_witness_known[7] << 7)));
    for (i = 0u; i < outcome->bss_witness_count && i < 8u; ++i) {
        if (outcome->bss_witness_known[i]) {
            ok &= json_append(json, sizeof(json), &used, "%s%lu", i == 0u ? "" : ", ",
                              (unsigned long)outcome->bss_witness_words[i]);
        } else {
            ok &= json_append(json, sizeof(json), &used, "%snull", i == 0u ? "" : ", ");
        }
    }
    ok &= json_append(json, sizeof(json), &used, "]},\n");

    /* Bounded stack witness: at most eight top-of-stack words. */
    ok &= json_append(json, sizeof(json), &used, "  \"stack\": {\n");
    ok &= json_append(json, sizeof(json), &used, "    \"policy\": \"%s\",\n",
                      outcome->stack_policy);
    ok &= json_append(json, sizeof(json), &used, "    \"va\": %lu,\n",
                      (unsigned long)outcome->stack_va);
    ok &= json_append(json, sizeof(json), &used, "    \"bytes\": %lu,\n",
                      (unsigned long)outcome->stack_bytes);
    ok &= json_append(json, sizeof(json), &used, "    \"words_total\": %lu,\n",
                      (unsigned long)outcome->stack_words_total);
    ok &= json_append(json, sizeof(json), &used, "    \"words_known\": %lu,\n",
                      (unsigned long)outcome->stack_words_known);
    ok &= json_append(json, sizeof(json), &used, "    \"witness_count\": %lu,\n",
                      (unsigned long)outcome->stack_witness_count);
    ok &= json_append(json, sizeof(json), &used, "    \"witness\": [");
    for (i = 0u; i < outcome->stack_witness_count && i < 8u; ++i) {
        if (outcome->stack_witness_known[i]) {
            ok &= json_append(json, sizeof(json), &used, "%s%lu", i == 0u ? "" : ", ",
                              (unsigned long)outcome->stack_witness_words[i]);
        } else {
            ok &= json_append(json, sizeof(json), &used, "%snull", i == 0u ? "" : ", ");
        }
    }
    ok &= json_append(json, sizeof(json), &used, "]\n  },\n");

    /* Bounded witness of the two (or fewer) ctor BSS rewrites, read back. */
    ok &= json_append(json, sizeof(json), &used, "  \"bss_stores\": {\n");
    ok &= json_append(json, sizeof(json), &used, "    \"count\": %lu,\n",
                      (unsigned long)outcome->bss_store_count);
    ok &= json_append(json, sizeof(json), &used, "    \"words\": [");
    for (i = 0u; i < outcome->bss_store_count && i < 8u; ++i) {
        if (outcome->bss_store_known[i]) {
            ok &= json_append(json, sizeof(json), &used,
                              "%s{\"va\": %lu, \"value\": %lu}", i == 0u ? "" : ", ",
                              (unsigned long)outcome->bss_store_va[i],
                              (unsigned long)outcome->bss_store_value[i]);
        } else {
            ok &= json_append(json, sizeof(json), &used,
                              "%s{\"va\": %lu, \"value\": null}", i == 0u ? "" : ", ",
                              (unsigned long)outcome->bss_store_va[i]);
        }
    }
    ok &= json_append(json, sizeof(json), &used, "]\n  },\n");

    ok &= json_append(json, sizeof(json), &used, "  \"log_available\": %d,\n", log_available);
    ok &= json_append(json, sizeof(json), &used, "  \"log_write_errors\": %d,\n",
                      logf->write_errors);
    ok &= json_append(json, sizeof(json), &used, "  \"reason\": \"%s\",\n", outcome->reason);
    ok &= json_append(json, sizeof(json), &used, "  \"source_sha256\": \"%s\",\n",
                      GR_BUILD_SOURCE_SHA);
    ok &= json_append(json, sizeof(json), &used, "  \"cc_version\": \"%s\"\n", GR_BUILD_CC_VERSION);
    ok &= json_append(json, sizeof(json), &used, "}\n");

    /* The bounded report must stay far below 64 KiB including slack. */
    if (!ok || used + 512u >= 65536u) {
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

    config.asset_dir = GR_DATA_DIR;
    gr_outcome_init(&outcome);

    if (gr_vita_asset_source_init(&source) != GR_OK) {
        gr_log_emit(&log, "runtime: asset source init failed");
        outcome.state = GR_STATE_ASSET_IO_FAILED;
        outcome.status = GR_E_INVALID_ARG;
        status = GR_E_INVALID_ARG;
    } else {
        /* The ctor+stack backend is the deployed path; the BSS-only and null
         * backends stay available as the replaceable/default paths. */
        status = gr_runtime_run_with_ctor_backend(&config, &source, &log,
                                                  GR_ENTRY_MAX_SEMANTIC_STEPS, &outcome);
        gr_log_emit(&log, "runtime: run finished state=%s status=%s steps=%lu",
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
