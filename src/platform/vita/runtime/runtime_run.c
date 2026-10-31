#include "runtime_run.h"

#include "backend.h"
#include "backend_entry.h"
#include "guest_layout.h"
#include "guest_map.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Pinned digests of the user-supplied input files.  These are facts about the
 * user's own data recorded in README.md; no game bytes are embedded here. */
static const char GR_CODE_SHA256[] =
    "961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018";
static const char GR_EXHEADER_SHA256[] =
    "92a234eda9ac75a7ca82b237c94880a757127184be81a6f9f691b1de6cc7ed90";
static const char GR_CRS_SHA256[] =
    "0a8584200a856ea3c7f11e16b3c4e8f5de6fb559945afcac5857cdc941d963fd";

static const char GR_CODE_NAME[] = "code.decompressed.bin";
static const char GR_EXHEADER_NAME[] = "exheader.bin";
static const char GR_CRS_NAME[] = "static.crs";

/* Offset inside the CONFIG_MEMORY page that the host run stopped on
 * (Thumb 0x1007C8 reading the unit_info byte at 0x1FF80014). */
#define GR_CONFIG_UNIT_INFO_OFFSET 0x14u

/* Host-side poison for BSS backing.  It is deliberately NOT zero: zero is what
 * the original STRLO loop has to produce, so a poison byte proves the fill was
 * performed by the guest path rather than pre-seeded. */
#define GR_BSS_POISON 0xA5u

#define GR_BSS_WITNESS_WORDS 8u

const char *gr_state_name(gr_state state)
{
    switch (state) {
    case GR_STATE_BOOT:
        return "BOOT";
    case GR_STATE_ASSETS_MISSING:
        return "ASSETS_MISSING";
    case GR_STATE_ASSET_LENGTH_REJECTED:
        return "ASSET_LENGTH_REJECTED";
    case GR_STATE_ASSET_IO_FAILED:
        return "ASSET_IO_FAILED";
    case GR_STATE_HASH_MISMATCH:
        return "HASH_MISMATCH";
    case GR_STATE_MAP_FAILED:
        return "MAP_FAILED";
    case GR_STATE_IMAGE_READY_NO_BACKEND:
        return "IMAGE_READY_BACKEND_NOT_IMPLEMENTED";
    case GR_STATE_BACKEND_FAILED:
        return "BACKEND_FAILED";
    case GR_STATE_BACKEND_BUDGET_STOP:
        return "BACKEND_BUDGET_STOP";
    case GR_STATE_ENTRY_BSS_COMPLETE:
        return "ENTRY_BSS_COMPLETE_NEXT_BLOCK_UNSUPPORTED";
    case GR_STATE_BACKEND_UNSUPPORTED:
        return "BACKEND_UNSUPPORTED";
    default:
        return "UNKNOWN";
    }
}

void gr_outcome_init(gr_outcome *outcome)
{
    if (outcome == NULL) {
        return;
    }
    memset(outcome, 0, sizeof(*outcome));
    outcome->state = GR_STATE_BOOT;
    outcome->status = GR_OK;
    outcome->code_hash_verified = 0;
    outcome->exheader_hash_verified = 0;
    outcome->crs_hash_verified = 0;
    outcome->code_word0_valid = 0;
    outcome->config_memory_probe_status = GR_OK;
    outcome->backend_available = 0;
    outcome->instructions_executed = 0u;
    outcome->backend_name[0] = '\0';
    outcome->attempted_execution = 0;
    outcome->guest_semantic_steps = 0u;
    outcome->guest_memory_writes = 0u;
    outcome->guest_state_known = 0;
    outcome->guest_arm_state = 0;
    outcome->guest_r_known_mask = 0u;
    outcome->guest_cpsr_nzcv = 0u;
    outcome->guest_cpsr_known = 0u;
    outcome->bss_bytes = 0u;
    outcome->bss_words_total = 0u;
    outcome->bss_words_known = 0u;
    outcome->guest_bss_complete = 0;
    outcome->bss_witness_count = 0u;
    outcome->reason[0] = '\0';
}

static void set_reason(gr_outcome *outcome, const char *text)
{
    if (outcome == NULL || text == NULL) {
        return;
    }
    (void)snprintf(outcome->reason, sizeof(outcome->reason), "%s", text);
}

/* Join asset_dir + name with an explicit overflow check; never truncates. */
static gr_status join_path(char *buf, size_t buf_len, const char *dir, const char *name)
{
    int written;

    if (buf == NULL || dir == NULL || name == NULL || buf_len == 0u) {
        return GR_E_INVALID_ARG;
    }
    written = snprintf(buf, buf_len, "%s/%s", dir, name);
    if (written < 0 || (size_t)written >= buf_len) {
        return GR_E_INVALID_ARG;
    }
    return GR_OK;
}

/* Map every asset failure onto the state the report must show. */
static gr_state state_for_status(gr_status status)
{
    switch (status) {
    case GR_E_ASSET_MISSING:
        return GR_STATE_ASSETS_MISSING;
    case GR_E_ASSET_TRUNCATED:
    case GR_E_ASSET_OVERLARGE:
        return GR_STATE_ASSET_LENGTH_REJECTED;
    case GR_E_HASH_MISMATCH:
        return GR_STATE_HASH_MISMATCH;
    case GR_E_ASSET_IO:
    case GR_E_OUT_OF_MEMORY:
        return GR_STATE_ASSET_IO_FAILED;
    default:
        return GR_STATE_ASSET_IO_FAILED;
    }
}

/* Production entry: pinned lengths and digests of the user's own input. */
gr_status gr_session_open(gr_session *session, const gr_config *config,
                          const gr_asset_source *source, const gr_log *log, gr_outcome *outcome)
{
    gr_asset_spec specs[3];
    char code_path[GR_PATH_MAX];
    char exheader_path[GR_PATH_MAX];
    char crs_path[GR_PATH_MAX];
    const char *dir = (config != NULL && config->asset_dir != NULL) ? config->asset_dir
                                                                   : GR_DEFAULT_ASSET_DIR;

    if (outcome != NULL) {
        gr_outcome_init(outcome);
    }
    if (join_path(code_path, sizeof(code_path), dir, GR_CODE_NAME) != GR_OK ||
        join_path(exheader_path, sizeof(exheader_path), dir, GR_EXHEADER_NAME) != GR_OK ||
        join_path(crs_path, sizeof(crs_path), dir, GR_CRS_NAME) != GR_OK) {
        if (outcome != NULL) {
            set_reason(outcome, "asset path would overflow its buffer");
            outcome->state = GR_STATE_ASSET_IO_FAILED;
            outcome->status = GR_E_INVALID_ARG;
        }
        return GR_E_INVALID_ARG;
    }

    specs[0].label = "code";
    specs[0].path = code_path;
    specs[0].expected_bytes = GR_CODE_BYTES;
    specs[0].pinned_sha256 = GR_CODE_SHA256;

    specs[1].label = "exheader";
    specs[1].path = exheader_path;
    specs[1].expected_bytes = GR_EXHEADER_BYTES;
    specs[1].pinned_sha256 = GR_EXHEADER_SHA256;

    specs[2].label = "static.crs";
    specs[2].path = crs_path;
    specs[2].expected_bytes = GR_CRS_BYTES;
    specs[2].pinned_sha256 = GR_CRS_SHA256;

    return gr_session_open_with_specs(session, config, source, specs, log, outcome);
}

/* Release the owned segment buffers.  Called from gr_session_close() so every
 * failure path (including a partial load) has exactly one cleanup. */
static void release_segments(gr_session *session)
{
    free(session->data_copy);
    session->data_copy = NULL;
    session->data_copy_len = 0u;
    free(session->bss);
    session->bss = NULL;
    free(session->bss_known);
    session->bss_known = NULL;
    session->bss_len = 0u;
    session->layout_ready = 0;
}

void gr_session_close(gr_session *session)
{
    if (session == NULL) {
        return;
    }
    gr_asset_release(&session->code);
    gr_asset_release(&session->exheader);
    gr_asset_release(&session->crs);
    release_segments(session);
    gr_map_init(&session->map);
    session->image_mapped = 0;
    session->opened = 0;
}

/* Build the three read-only/initialized segments plus the writable BSS.
 *
 *   text  verified file bytes, read-only
 *   ro    verified file bytes, read-only
 *   data  OWNED copy of the verified data bytes, writable (the user's file and
 *         the loaded code buffer are never modified)
 *   bss   OWNED backing, writable, poisoned, every word initially UNKNOWN
 *
 * The data page padding after data_va+data_bytes and the text/ro page padding
 * are deliberately not mapped: they are not initialised guest data and must not
 * be claimed as known bytes.  The BSS starts inside the data page span and is a
 * separate region, so mapping the raw file tail can never block the BSS stores. */
static gr_status map_segments(gr_session *session, gr_outcome *outcome, const gr_log *log)
{
    const gr_code_layout *layout = &session->layout;
    gr_region_attrs text_attrs;
    gr_region_attrs ro_attrs;
    gr_region_attrs data_attrs;
    gr_region_attrs bss_attrs;
    gr_status status;

    if (layout->bss_bytes == 0u || layout->bss_words == 0u) {
        set_reason(outcome, "bss byte count is zero");
        return GR_E_MAP_INVALID;
    }
    session->data_copy = (uint8_t *)malloc(layout->data_bytes);
    session->bss = (uint8_t *)malloc(layout->bss_bytes);
    session->bss_known = (uint8_t *)calloc(layout->bss_words, 1u);
    if (session->data_copy == NULL || session->bss == NULL || session->bss_known == NULL) {
        gr_log_emit(log, "runtime: segment allocation failed");
        set_reason(outcome, "guest segment allocation failed");
        return GR_E_OUT_OF_MEMORY;
    }
    memcpy(session->data_copy, session->code.data + layout->data_file_off, layout->data_bytes);
    memset(session->bss, GR_BSS_POISON, layout->bss_bytes);
    session->data_copy_len = layout->data_bytes;
    session->bss_len = layout->bss_bytes;

    memset(&text_attrs, 0, sizeof(text_attrs));
    text_attrs.known_all = 1;
    ro_attrs = text_attrs;
    data_attrs = text_attrs;
    data_attrs.whost = session->data_copy;
    memset(&bss_attrs, 0, sizeof(bss_attrs));
    bss_attrs.whost = session->bss;
    bss_attrs.known = session->bss_known;
    bss_attrs.granule = 4u;

    status = gr_map_add_ex(&session->map, "text", GR_REGION_TEXT, layout->text_va,
                           layout->text_bytes, session->code.data, &text_attrs);
    if (status == GR_OK) {
        status = gr_map_add_ex(&session->map, "ro", GR_REGION_RODATA, layout->ro_va,
                               layout->ro_bytes, session->code.data + layout->ro_file_off,
                               &ro_attrs);
    }
    if (status == GR_OK) {
        status = gr_map_add_ex(&session->map, "data", GR_REGION_DATA, layout->data_va,
                               layout->data_bytes, session->data_copy, &data_attrs);
    }
    if (status == GR_OK) {
        status = gr_map_add_ex(&session->map, "bss", GR_REGION_BSS, layout->bss_va,
                               layout->bss_bytes, session->bss, &bss_attrs);
    }
    /* CONFIG_MEMORY and the TLS slot stay declared but unbacked; the shared-time
     * page is not registered at all.  No unit_info/TLS bytes are invented. */
    if (status == GR_OK) {
        status = gr_map_add(&session->map, "config-memory", GR_REGION_CONFIG_MEMORY,
                            GR_CONFIG_MEMORY_VA, GR_CONFIG_MEMORY_LEN, NULL);
    }
    if (status == GR_OK) {
        status = gr_map_add(&session->map, "tls-slot0", GR_REGION_TLS, GR_TLS_SLOT_VA,
                            GR_TLS_SLOT_LEN, NULL);
    }
    return status;
}

gr_status gr_session_open_with_specs(gr_session *session, const gr_config *config,
                                     const gr_asset_source *source,
                                     const gr_asset_spec specs[3], const gr_log *log,
                                     gr_outcome *outcome)
{
    const gr_map *map = &session->map;
    const uint8_t *span = NULL;
    const char *layout_why = NULL;
    const char *dir;
    gr_status status;

    if (session == NULL || source == NULL || outcome == NULL || specs == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(session, 0, sizeof(*session));
    gr_map_init(&session->map);
    gr_outcome_init(outcome);
    dir = (config != NULL && config->asset_dir != NULL) ? config->asset_dir : GR_DEFAULT_ASSET_DIR;
    gr_log_emit(log, "runtime: title=%s asset_dir=%s", GR_TITLE_ID, dir);

    status = gr_asset_load(source, &specs[0], &session->code, log);
    if (status != GR_OK) {
        outcome->state = state_for_status(status);
        outcome->status = status;
        set_reason(outcome, gr_status_name(status));
        gr_session_close(session);
        return status;
    }
    outcome->code_len = session->code.len;
    memcpy(outcome->code_sha256, session->code.sha256, GR_SHA256_HEX);
    outcome->code_hash_verified = session->code.hash_verified;

    status = gr_asset_load(source, &specs[1], &session->exheader, log);
    if (status != GR_OK) {
        outcome->state = state_for_status(status);
        outcome->status = status;
        set_reason(outcome, gr_status_name(status));
        gr_session_close(session);
        return status;
    }
    outcome->exheader_len = session->exheader.len;
    memcpy(outcome->exheader_sha256, session->exheader.sha256, GR_SHA256_HEX);
    outcome->exheader_hash_verified = session->exheader.hash_verified;

    status = gr_asset_load(source, &specs[2], &session->crs, log);
    if (status != GR_OK) {
        outcome->state = state_for_status(status);
        outcome->status = status;
        set_reason(outcome, gr_status_name(status));
        gr_session_close(session);
        return status;
    }
    outcome->crs_len = session->crs.len;
    memcpy(outcome->crs_sha256, session->crs.sha256, GR_SHA256_HEX);
    outcome->crs_hash_verified = session->crs.hash_verified;

    /* Parse the exheader code-set layout before mapping anything. */
    status = gr_code_layout_parse(session->exheader.data, session->exheader.len, session->code.len,
                                  &session->layout, &layout_why);
    if (status != GR_OK) {
        gr_log_emit(log, "runtime: exheader layout rejected: %s",
                    layout_why != NULL ? layout_why : gr_status_name(status));
        outcome->state = GR_STATE_MAP_FAILED;
        outcome->status = status;
        set_reason(outcome, layout_why != NULL ? layout_why : gr_status_name(status));
        gr_session_close(session);
        return status;
    }
    session->layout_ready = 1;

    status = map_segments(session, outcome, log);
    if (status != GR_OK) {
        gr_log_emit(log, "runtime: guest map setup failed: %s", gr_status_name(status));
        outcome->state = GR_STATE_MAP_FAILED;
        outcome->status = status;
        if (outcome->reason[0] == '\0') {
            set_reason(outcome, gr_status_name(status));
        }
        gr_session_close(session);
        return status;
    }
    session->opened = 1;
    session->image_mapped = 1;
    outcome->mapped_regions = (uint32_t)gr_map_mapped_count(&session->map);
    gr_log_emit(log, "runtime: guest map ready, %lu region(s) backed, %lu declared",
                (unsigned long)gr_map_mapped_count(&session->map),
                (unsigned long)session->map.count);

    /* Read the first code word back through the guest map: this is the real
     * proof that VA -> owned buffer resolution returns the file's bytes. */
    if (gr_map_span(map, session->layout.text_va, 4u, &span) == GR_OK) {
        uint32_t word = 0u;
        if (gr_map_read_u32(map, session->layout.text_va, &word) == GR_OK) {
            outcome->code_word0 = word;
            outcome->code_word0_valid = 1;
            gr_log_emit(log, "runtime: code[0x%08lx]=0x%08lx",
                        (unsigned long)session->layout.text_va, (unsigned long)word);
        }
    }

    /* Negative control for the boundary the host model stopped on.  Reporting
     * "unmapped" here is the correct answer, not a bug: pretending to have
     * unit_info bytes would fabricate guest state. */
    {
        uint8_t probe = 0u;
        gr_status probe_status =
            gr_map_read_u8(map, GR_CONFIG_MEMORY_VA + GR_CONFIG_UNIT_INFO_OFFSET, &probe);
        outcome->config_memory_probe_status = probe_status;
        gr_log_emit(log, "runtime: unit_info probe at 0x%08lx -> %s (fail closed, no bytes)",
                    (unsigned long)(GR_CONFIG_MEMORY_VA + GR_CONFIG_UNIT_INFO_OFFSET),
                    gr_status_name(probe_status));
    }

    outcome->state = GR_STATE_BOOT;
    outcome->status = GR_OK;
    return GR_OK;
}

/* Copy a bounded, map-verified view of the entry backend's guest state into the
 * report.  BSS knownness comes from the map (one byte per 4-byte granule); the
 * backend's counter is cross-checked, never trusted blindly. */
static void fill_entry_report(gr_session *session, gr_outcome *outcome,
                              const gr_entry_witness *witness, const gr_log *log)
{
    uint32_t i;
    uint32_t known_granules = 0u;
    uint32_t total_granules = 0u;

    outcome->guest_state_known = witness->state_known;
    outcome->guest_pc = witness->pc;
    outcome->guest_arm_state = witness->arm_state;
    memcpy(outcome->guest_r, witness->r, sizeof(witness->r));
    outcome->guest_r_known_mask = witness->r_known_mask;
    outcome->guest_cpsr_nzcv = witness->cpsr_nzcv;
    outcome->guest_cpsr_known = witness->cpsr_known;
    outcome->guest_memory_writes = witness->memory_writes;
    outcome->bss_bytes = witness->bss_bytes;
    outcome->bss_words_total = witness->bss_words;

    if (session->layout_ready &&
        gr_map_known_span(&session->map, session->layout.bss_va, session->layout.bss_bytes,
                          &known_granules, &total_granules) == GR_OK) {
        outcome->bss_words_known = known_granules;
        outcome->bss_words_total = total_granules;
        if (known_granules != witness->bss_words_known) {
            gr_log_emit(log, "runtime: WARNING bss knownness mismatch backend=%lu map=%lu",
                        (unsigned long)witness->bss_words_known, (unsigned long)known_granules);
        }
    } else {
        outcome->bss_words_known = witness->bss_words_known;
    }

    /* Bounded witness: at most 8 words, each reported known or explicitly not. */
    outcome->bss_witness_count = 0u;
    for (i = 0u; i < GR_BSS_WITNESS_WORDS && i < outcome->bss_words_total; ++i) {
        uint32_t value = 0u;
        if (gr_map_read_u32(&session->map, session->layout.bss_va + i * 4u, &value) == GR_OK) {
            outcome->bss_witness_words[i] = value;
            outcome->bss_witness_known[i] = 1u;
        } else {
            outcome->bss_witness_words[i] = 0u;
            outcome->bss_witness_known[i] = 0u;
        }
        outcome->bss_witness_count += 1u;
    }
}

gr_status gr_session_step_with_backend(gr_session *session, const gr_backend_ops *ops,
                                       uint32_t budget, gr_outcome *outcome, const gr_log *log)
{
    void *backend_self = NULL;
    char why[GR_REASON_MAX];
    uint32_t executed = 0u;
    uint32_t pc;
    gr_status status;
    gr_entry_witness witness;

    if (session == NULL || outcome == NULL || ops == NULL) {
        return GR_E_INVALID_ARG;
    }
    why[0] = '\0';
    if (!session->opened) {
        set_reason(outcome, "session not open");
        outcome->status = GR_E_INVALID_ARG;
        return GR_E_INVALID_ARG;
    }

    status = ops->init(&backend_self, &session->map, log, why, sizeof(why));
    if (status != GR_OK) {
        gr_log_emit(log, "runtime: backend '%s' unavailable: %s (%s)", ops->name, why,
                    gr_status_name(status));
        outcome->backend_available = 0;
        outcome->instructions_executed = 0u;
        outcome->guest_semantic_steps = 0u;
        outcome->attempted_execution = 0;
        if (status == GR_E_BACKEND_NOT_IMPLEMENTED) {
            outcome->state = GR_STATE_IMAGE_READY_NO_BACKEND;
        } else {
            outcome->state = GR_STATE_BACKEND_FAILED;
        }
        outcome->status = status;
        set_reason(outcome, why);
        return status;
    }

    outcome->backend_available = 1;
    outcome->attempted_execution = 1;
    strncpy(outcome->backend_name, ops->name, sizeof(outcome->backend_name) - 1u);
    outcome->backend_name[sizeof(outcome->backend_name) - 1u] = '\0';
    pc = GR_CODE_VA;
    status = ops->step(backend_self, budget, &executed, &pc, why, sizeof(why));
    outcome->instructions_executed = executed;
    outcome->guest_semantic_steps = executed;

    memset(&witness, 0, sizeof(witness));
    if (gr_backend_entry_witness(backend_self, &witness) == GR_OK) {
        fill_entry_report(session, outcome, &witness, log);
    }
    ops->fini(backend_self);

    switch (status) {
    case GR_E_BACKEND_ENTRY_COMPLETE:
        outcome->state = GR_STATE_ENTRY_BSS_COMPLETE;
        /* "complete" here means the original BSS loop finished through guest
         * stores and BX returned to 0x00100004; that next block is NOT executed
         * and this is NOT game progress. */
        outcome->guest_bss_complete =
            (outcome->bss_words_total > 0u && outcome->bss_words_known == outcome->bss_words_total)
                ? 1
                : 0;
        break;
    case GR_E_BACKEND_BUDGET:
        outcome->state = GR_STATE_BACKEND_BUDGET_STOP;
        break;
    case GR_E_BACKEND_UNSUPPORTED:
        outcome->state = GR_STATE_BACKEND_UNSUPPORTED;
        break;
    case GR_E_BACKEND_FAULT:
    case GR_E_BACKEND_PIN_MISMATCH:
        outcome->state = GR_STATE_BACKEND_FAILED;
        break;
    default:
        outcome->state = GR_STATE_BACKEND_FAILED;
        break;
    }
    outcome->status = status;
    set_reason(outcome, why);
    gr_log_emit(log,
                "runtime: entry backend stop=%s steps=%lu writes=%lu pc=0x%08lx "
                "r0=%s r1=%s r2=%s lr=%s known=0x%04lx nzcv_known=0x%02x bss_known=%lu/%lu",
                gr_status_name(status), (unsigned long)executed,
                (unsigned long)outcome->guest_memory_writes, (unsigned long)outcome->guest_pc,
                (outcome->guest_r_known_mask & (1u << 0)) ? "known" : "unknown",
                (outcome->guest_r_known_mask & (1u << 1)) ? "known" : "unknown",
                (outcome->guest_r_known_mask & (1u << 2)) ? "known" : "unknown",
                (outcome->guest_r_known_mask & (1u << 14)) ? "known" : "unknown",
                (unsigned long)outcome->guest_r_known_mask,
                (unsigned int)outcome->guest_cpsr_known, (unsigned long)outcome->bss_words_known,
                (unsigned long)outcome->bss_words_total);
    return status;
}

gr_status gr_session_step(gr_session *session, uint32_t budget, gr_outcome *outcome,
                          const gr_log *log)
{
    /* Historical null-backend path, kept byte-for-byte in behaviour so earlier
     * tests and the "no backend installed" report stay valid. */
    return gr_session_step_with_backend(session, &gr_backend_null_ops, budget, outcome, log);
}

int gr_exit_code_for(gr_status run_status, const gr_outcome *outcome, int log_available,
                     int state_written, int log_write_errors)
{
    (void)outcome;
    if (!log_available || !state_written || log_write_errors != 0) {
        return GR_EXIT_REPORT_FAILED;
    }
    switch (run_status) {
    case GR_OK:
    case GR_E_BACKEND_NOT_IMPLEMENTED:
    case GR_E_BACKEND_ENTRY_COMPLETE:
    case GR_E_BACKEND_BUDGET:
    case GR_E_BACKEND_UNSUPPORTED:
        /* Non-zero on purpose: a bounded entry fragment is not the engine. */
        return GR_EXIT_NO_BACKEND;
    case GR_E_BACKEND_FAULT:
    case GR_E_BACKEND_PIN_MISMATCH:
        return GR_EXIT_BACKEND_FAULT;
    default:
        return GR_EXIT_LOAD_FAILED;
    }
}

gr_status gr_runtime_run(const gr_config *config, const gr_asset_source *source, const gr_log *log,
                         gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    status = gr_session_open(&session, config, source, log, outcome);
    if (status == GR_OK) {
        status = gr_session_step(&session, 0u, outcome, log);
    }
    /* Assets are released here: the image only has to outlive the backend that
     * uses it, and there is no long-lived session yet. */
    gr_session_close(&session);
    return status;
}

gr_status gr_runtime_run_with_backend(const gr_config *config, const gr_asset_source *source,
                                      const gr_log *log, const gr_backend_ops *ops,
                                      uint32_t budget, gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL || ops == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    status = gr_session_open(&session, config, source, log, outcome);
    if (status == GR_OK) {
        status = gr_session_step_with_backend(&session, ops, budget, outcome, log);
    }
    gr_session_close(&session);
    return status;
}
