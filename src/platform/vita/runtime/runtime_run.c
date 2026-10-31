#include "runtime_run.h"

#include "backend.h"
#include "guest_map.h"

#include <stddef.h>
#include <stdio.h>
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
    outcome->reason[0] = '\0';
}

static void set_reason(gr_outcome *outcome, const char *text)
{
    if (outcome == NULL || text == NULL) {
        return;
    }
    strncpy(outcome->reason, text, sizeof(outcome->reason) - 1u);
    outcome->reason[sizeof(outcome->reason) - 1u] = '\0';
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

void gr_session_close(gr_session *session)
{
    if (session == NULL) {
        return;
    }
    gr_asset_release(&session->code);
    gr_asset_release(&session->exheader);
    gr_asset_release(&session->crs);
    gr_map_init(&session->map);
    session->image_mapped = 0;
    session->opened = 0;
}

gr_status gr_session_open_with_specs(gr_session *session, const gr_config *config,
                                     const gr_asset_source *source,
                                     const gr_asset_spec specs[3], const gr_log *log,
                                     gr_outcome *outcome)
{
    const gr_map *map = &session->map;
    const uint8_t *span = NULL;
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

    /* Address space: the decompressed .code image is mapped read-only at the
     * documented text base.  CONFIG_MEMORY and the TLS slot are declared but
     * deliberately NOT backed: this round has no unit_info/TLS source, so a
     * lookup there must fail closed instead of aliasing some other buffer. */
    status = gr_map_add(&session->map, "code", GR_REGION_CODE, GR_CODE_VA, session->code.len,
                        session->code.data);
    if (status == GR_OK) {
        status = gr_map_add(&session->map, "config-memory", GR_REGION_CONFIG_MEMORY,
                            GR_CONFIG_MEMORY_VA, GR_CONFIG_MEMORY_LEN, NULL);
    }
    if (status == GR_OK) {
        status = gr_map_add(&session->map, "tls-slot0", GR_REGION_TLS, GR_TLS_SLOT_VA,
                            GR_TLS_SLOT_LEN, NULL);
    }
    if (status != GR_OK) {
        gr_log_emit(log, "runtime: guest map setup failed: %s", gr_status_name(status));
        outcome->state = GR_STATE_MAP_FAILED;
        outcome->status = status;
        set_reason(outcome, gr_status_name(status));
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
    if (gr_map_span(map, GR_CODE_VA, 4u, &span) == GR_OK) {
        uint32_t word = 0u;
        if (gr_map_read_u32(map, GR_CODE_VA, &word) == GR_OK) {
            outcome->code_word0 = word;
            outcome->code_word0_valid = 1;
            gr_log_emit(log, "runtime: code[0x%08lx]=0x%08lx", (unsigned long)GR_CODE_VA,
                        (unsigned long)word);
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

gr_status gr_session_step(gr_session *session, uint32_t budget, gr_outcome *outcome,
                          const gr_log *log)
{
    void *backend_self = NULL;
    char why[GR_REASON_MAX];
    uint32_t executed = 0u;
    uint32_t pc = GR_CODE_VA;
    gr_status status;

    if (session == NULL || outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    why[0] = '\0';
    if (!session->opened) {
        set_reason(outcome, "session not open");
        outcome->status = GR_E_INVALID_ARG;
        return GR_E_INVALID_ARG;
    }

    /* The null backend refuses at init, so no execution is ever attempted. */
    status = gr_backend_null_ops.init(&backend_self, &session->map, log, why, sizeof(why));
    if (status != GR_OK) {
        gr_log_emit(log, "runtime: backend '%s' unavailable: %s (%s)", gr_backend_null_ops.name,
                    why, gr_status_name(status));
        outcome->backend_available = 0;
        outcome->instructions_executed = 0u;
        outcome->state = GR_STATE_IMAGE_READY_NO_BACKEND;
        outcome->status = status;
        set_reason(outcome, why);
        return status;
    }

    /* Unreachable today; kept so a real backend needs no new plumbing. */
    status = gr_backend_null_ops.step(backend_self, budget, &executed, &pc, why, sizeof(why));
    gr_backend_null_ops.fini(backend_self);
    outcome->instructions_executed = executed;
    if (status != GR_OK) {
        outcome->state = GR_STATE_BACKEND_FAILED;
        outcome->status = status;
        set_reason(outcome, why);
        return status;
    }
    outcome->state = GR_STATE_IMAGE_READY_NO_BACKEND;
    outcome->status = GR_OK;
    return GR_OK;
}

int gr_exit_code_for(gr_status run_status, const gr_outcome *outcome, int log_available,
                     int state_written, int log_write_errors)
{
    (void)outcome;
    if (!log_available || !state_written || log_write_errors != 0) {
        return GR_EXIT_REPORT_FAILED;
    }
    if (run_status == GR_OK) {
        return GR_EXIT_NO_BACKEND;
    }
    return GR_EXIT_LOAD_FAILED;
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
     * uses it, and there is no backend yet.  A future long-lived session will
     * hold the session open across steps instead of calling this wrapper. */
    gr_session_close(&session);
    return status;
}
