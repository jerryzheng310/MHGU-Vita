#include "runtime_run.h"

#include "backend.h"
#include "backend_entry.h"
#include "guest_layout.h"
#include "guest_map.h"
#include "runtime_memory.h"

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

#define GR_BSS_WITNESS_WORDS 8u
#define GR_STACK_WITNESS_WORDS 8u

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
    case GR_STATE_ENTRY_CTOR_COMPLETE:
        return "ENTRY_CTOR_COMPLETE_NEXT_BLOCK_UNSUPPORTED";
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
    outcome->entry_mode = 0u;
    outcome->stack_va = 0u;
    outcome->stack_bytes = 0u;
    outcome->stack_words_total = 0u;
    outcome->stack_words_known = 0u;
    outcome->stack_witness_count = 0u;
    outcome->bss_store_count = 0u;
    (void)snprintf(outcome->stack_policy, sizeof(outcome->stack_policy), "%s", "none");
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

/* Production entry: pinned lengths and digests of the user's own input.  The
 * historical six-argument form keeps the declared-only TLS slot; the TLS profile
 * has its own explicit entry below. */
static gr_status session_open_production_profiles(gr_session *session, const gr_config *config,
                                                  const gr_asset_source *source,
                                                  const gr_log *log, gr_outcome *outcome,
                                                  uint8_t stack_profile, uint8_t tls_profile,
                                                  int bss_epoch, int services);

static gr_status session_open_production(gr_session *session, const gr_config *config,
                                         const gr_asset_source *source, const gr_log *log,
                                         gr_outcome *outcome, uint8_t stack_profile)
{
    /* The historical production entry keeps services OFF: no TLS kernel mask, no reply
     * ledger and no service context -- byte for byte the pipeline it always had. */
    return session_open_production_profiles(session, config, source, log, outcome, stack_profile,
                                            GR_TLS_PROFILE_NONE, 0, 0);
}

static gr_status session_open_production_profiles(gr_session *session, const gr_config *config,
                                                  const gr_asset_source *source,
                                                  const gr_log *log, gr_outcome *outcome,
                                                  uint8_t stack_profile, uint8_t tls_profile,
                                                  int bss_epoch, int services)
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

    /* bss_epoch selects the continuous-startup memory profile for THIS open only;
     * every earlier caller passes 0 and therefore gets the byte-identical old BSS
     * (no epoch array, same backing, same knownness).  services is the SEPARATE
     * services-on opt-in on top of it: only the production continuous builtin factory
     * passes 1, every older entry (and every older run entry below) passes 0 and gets
     * the services-off startup open unchanged. */
    if (bss_epoch != 0) {
        if (services != 0) {
            return gr_session_open_with_specs_startup_services(session, config, source, specs, log,
                                                              outcome, stack_profile, tls_profile);
        }
        return gr_session_open_with_specs_startup(session, config, source, specs, log, outcome,
                                                  stack_profile, tls_profile);
    }
    return gr_session_open_with_specs_profiles(session, config, source, specs, log, outcome,
                                               stack_profile, tls_profile);
}

gr_status gr_session_open(gr_session *session, const gr_config *config,
                          const gr_asset_source *source, const gr_log *log, gr_outcome *outcome)
{
    return session_open_production(session, config, source, log, outcome, GR_STACK_PROFILE_NONE);
}

void gr_session_close(gr_session *session)
{
    if (session == NULL) {
        return;
    }
    if (session->backend_active && session->active_ops != NULL) {
        session->active_ops->fini(session->backend_self);
    }
    /* The service lifetime ends AFTER the backend -- whose fini already destroyed the
     * typed object bank, releasing every ClientSession/pin while the context was still
     * alive, so entry_srv_release retires its endpoint through the live context -- and
     * BEFORE the process descriptor, the TLS backing and the map are released, because
     * the context reaches the guest only through that map.  The session is the ONE
     * owner of the reply ledger: gr_srv_context_fini() drops the pointers it was given
     * and frees nothing, so the ledger is finalised exactly once, here, and never by
     * the context.  A services-off session runs neither call, and a partially
     * initialised or failed open is safe: both fini()s ignore a zeroed/inactive object
     * and gr_session_release_segments() below frees the kernel mask exactly once. */
    if (session->services_profile != 0u) {
        gr_srv_context_fini(&session->srv);
        gr_map_kernel_reply_ledger_fini(&session->srv_ledger);
    }
    session->backend_active = 0;
    session->backend_self = NULL;
    session->active_ops = NULL;
    session->terminal = 0;
    session->budget_used = 0u;
    session->backend_pc = 0u;
    gr_asset_release(&session->code);
    gr_asset_release(&session->exheader);
    gr_asset_release(&session->crs);
    /* The descriptor owns no bytes: releasing it only drops the identity, and it is
     * dropped BEFORE the map is re-initialised so no binding can outlive the session. */
    gr_pi_model_release(&session->process);
    session->process_profile = 0u;
    gr_session_release_segments(session);
    gr_map_init(&session->map);
    session->image_mapped = 0;
    session->opened = 0;
}

gr_status gr_session_open_with_specs_profile(gr_session *session, const gr_config *config,
                                            const gr_asset_source *source,
                                            const gr_asset_spec specs[3], const gr_log *log,
                                            gr_outcome *outcome, uint8_t stack_profile)
{
    /* Historical entry: identical pipeline, declared-only TLS slot. */
    return gr_session_open_with_specs_profiles(session, config, source, specs, log, outcome,
                                               stack_profile, GR_TLS_PROFILE_NONE);
}

/* The INDEPENDENT service-init seed of this session: an FNV-1a fold of the three
 * loader-VERIFIED digests.  It is deliberately NOT derived from
 * gr_pi_model.generation: the point of the seed is that the service layer keeps a
 * second, non-derivable copy of "which service lifetime is this" (srv_endpoint.h), so
 * a revalidation can never be satisfied by the ownership token alone.  Only reached
 * after the three assets were loaded and hash-checked, so no digest is read from an
 * unloaded asset; the final guard only keeps the value non-zero. */
static uint32_t service_init_seed(const gr_session *session)
{
    const char *digests[3];
    uint32_t seed = 2166136261u;
    uint32_t i;
    uint32_t k;

    digests[0] = session->code.sha256;
    digests[1] = session->exheader.sha256;
    digests[2] = session->crs.sha256;
    for (i = 0u; i < 3u; ++i) {
        for (k = 0u; k < GR_SHA256_HEX - 1u && digests[i][k] != '\0'; ++k) {
            seed ^= (uint32_t)(unsigned char)digests[i][k];
            seed *= 16777619u;
        }
    }
    return seed == 0u ? 1u : seed;
}

static gr_status session_open_common(gr_session *session, const gr_config *config,
                                     const gr_asset_source *source, const gr_asset_spec specs[3],
                                     const gr_log *log, gr_outcome *outcome,
                                     uint8_t stack_profile, uint8_t tls_profile, int bss_epoch,
                                     int services)
{
    const gr_map *map = &session->map;
    const uint8_t *span = NULL;
    const char *layout_why = NULL;
    const char *dir;
    gr_status status;

    if (session == NULL || source == NULL || outcome == NULL || specs == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (stack_profile != GR_STACK_PROFILE_NONE && stack_profile != GR_STACK_PROFILE_CTR_MAIN) {
        return GR_E_INVALID_ARG;
    }
    if (tls_profile != GR_TLS_PROFILE_NONE && tls_profile != GR_TLS_PROFILE_CTR_MAIN) {
        return GR_E_INVALID_ARG;
    }
    /* The service profile is a SEPARATE opt-in on top of the continuous-startup profile
     * and its shape is fixed: the kernel mask only exists on the session-owned TLS slot
     * (word-tracked WITH its fine byte mask and write identity), and the service context
     * is bound to the guest-process descriptor only the startup open creates.  Anything
     * else is refused here -- before the session is touched -- so a bad combination can
     * never leave half-initialised service state behind. */
    if (services != 0 && (bss_epoch == 0 || stack_profile != GR_STACK_PROFILE_CTR_MAIN ||
                          tls_profile != GR_TLS_PROFILE_CTR_MAIN)) {
        return GR_E_INVALID_ARG;
    }
    memset(session, 0, sizeof(*session));
    session->stack_profile = stack_profile;
    session->tls_profile = tls_profile;
    session->bss_epoch_profile = (uint8_t)(bss_epoch != 0 ? 1u : 0u);
    /* Set BEFORE gr_session_map_segments(): the TLS registration is the single place that decides
     * whether the slot carries a kernel mask, and the flag must already be true when it
     * asks.  Every earlier open leaves it 0, so the old registration and the NULL kernel
     * mask are unchanged. */
    session->services_profile = (uint8_t)(services != 0 ? 1u : 0u);
    /* Byte granularity of the session-owned TLS slot belongs to the SAME explicit
     * continuous-startup profile as the BSS write identity: it is opt-in through
     * that one open, and every earlier open (including the plain TLS profile)
     * keeps a word-only TLS region with no byte mask and no epoch, byte for byte. */
    session->tls_byte_profile = session->bss_epoch_profile;
    session->backend_pc = GR_CODE_VA;
    gr_map_init(&session->map);
    gr_outcome_init(outcome);
    (void)snprintf(outcome->stack_policy, sizeof(outcome->stack_policy), "%s",
                   (stack_profile == GR_STACK_PROFILE_CTR_MAIN) ? GR_ENTRY_CTOR_STACK_NAME
                                                                : "none");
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

    status = gr_session_map_segments(session, outcome, log);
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
    /* The ONE guest-process descriptor of this session, built AFTER the verified input
     * and the real address space exist and BEFORE anything can execute.  It reads only
     * the already loader-verified exheader bytes plus the placed main stack, owns no
     * bytes and maps nothing.  It is bound into this session's own map so the backend
     * can pin it by pointer + ownership generation; no global current-process pointer
     * exists and two sessions never share a descriptor.
     *
     * Only the explicit continuous-startup open creates one: every earlier open keeps
     * the map WITHOUT a binding (NULL), byte for byte.  A legacy synthetic header whose
     * policy metadata is incomplete still leaves a PUBLISHED but explicitly NOT READY
     * descriptor, so old startup opens keep working while SVC #0x2B refuses instead of
     * answering 0 or a default release. */
    if (session->bss_epoch_profile != 0u) {
        char pi_why[192];

        if (gr_pi_init(&session->process, session->exheader.data, session->exheader.len,
                       &session->map, pi_why, sizeof(pi_why)) != GR_OK) {
            gr_log_emit(log, "runtime: guest-process descriptor refused: %s", pi_why);
            outcome->state = GR_STATE_MAP_FAILED;
            outcome->status = GR_E_OUT_OF_MEMORY;
            set_reason(outcome, pi_why);
            gr_session_close(session);
            return GR_E_OUT_OF_MEMORY;
        }
        session->process_profile = 1u;
        if (gr_map_bind_process(&session->map, &session->process) != GR_OK) {
            gr_log_emit(log, "runtime: the guest-process descriptor could not be bound");
            outcome->state = GR_STATE_MAP_FAILED;
            outcome->status = GR_E_MAP_INVALID;
            set_reason(outcome, "guest-process descriptor binding refused");
            gr_session_close(session);
            return GR_E_MAP_INVALID;
        }
        gr_log_emit(log, "runtime: guest-process %s", pi_why);

        /* The service resources of THIS session, created only once the verified assets,
         * the real address space and the REAL gr_pi_init()/gr_map_bind_process() pair
         * exist.  The ledger accounts for THIS map under THIS descriptor and its own
         * software ownership generation (a lifetime token, never a PID); the context is
         * this session's own embedded object, initialised with the independent seed
         * folded from the verified digests -- never from the generation.  Publishing the
         * ledger + kernel mask is what allocates this realm's OWN virtual PID (1, by the
         * explicit policy in srv_endpoint.[ch]: not the harness's 16, not the host pid,
         * not the program id, not the generation), and only then is the context attached
         * to the descriptor, in the one call that freezes the seed alongside it.
         *
         * A descriptor whose policy metadata is not ready leaves the CORE open with NO
         * service context rather than inventing metadata, a PID or a Result: both
         * service SVCs keep refusing, exactly as a legacy open does today.  Every
         * failure below unwinds through the ONE gr_session_close(): it finalises the
         * context, then the ledger, and frees the kernel mask -- one owner, no leak and
         * no second finalisation.  No endpoint is registered here: the adapter's
         * set-up owns the real pin and the real handler registration. */
        if (session->services_profile != 0u) {
            const uint32_t srv_seed = service_init_seed(session);

            if (session->process.ready == 0u || session->process.live == 0u) {
                gr_log_emit(log,
                            "runtime: services requested but the guest-process descriptor is "
                            "not ready; core opens with NO service context");
            } else {
                status = gr_map_kernel_reply_ledger_init(&session->srv_ledger, &session->map,
                                                         &session->process,
                                                         session->process.generation);
                if (status == GR_OK) {
                    gr_srv_context_init(&session->srv, &session->map, &session->process,
                                        session->process.generation, srv_seed);
                    status =
                        gr_srv_publish_reply(&session->srv, &session->srv_ledger,
                                             session->tls_kernel_known);
                }
                if (status == GR_OK) {
                    status = gr_pi_attach_services(&session->process, &session->srv, srv_seed);
                }
                if (status != GR_OK) {
                    gr_log_emit(log, "runtime: session service context refused: %s",
                                gr_status_name(status));
                    outcome->state = GR_STATE_MAP_FAILED;
                    outcome->status = status;
                    set_reason(outcome, "session service context refused");
                    gr_session_close(session);
                    return status;
                }
                /* Derived from the context's own flag -- never asserted here. */
                session->services_ready = (uint8_t)(session->srv.ready != 0u ? 1u : 0u);
                gr_log_emit(log, "runtime: services ready=%lu realm pid=0x%08lx",
                            (unsigned long)session->services_ready,
                            (unsigned long)session->srv.realm.pid);
            }
        }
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

/* Historical entry: the same pipeline, BSS without write identity. */
gr_status gr_session_open_with_specs_profiles(gr_session *session, const gr_config *config,
                                             const gr_asset_source *source,
                                             const gr_asset_spec specs[3], const gr_log *log,
                                             gr_outcome *outcome, uint8_t stack_profile,
                                             uint8_t tls_profile)
{
    return session_open_common(session, config, source, specs, log, outcome, stack_profile,
                               tls_profile, 0, 0);
}

/* Continuous-startup entry: allocates the BSS write-identity array and keeps services
 * OFF (see runtime_run.h) -- the older regressions stay byte for byte. */
gr_status gr_session_open_with_specs_startup(gr_session *session, const gr_config *config,
                                             const gr_asset_source *source,
                                             const gr_asset_spec specs[3], const gr_log *log,
                                             gr_outcome *outcome, uint8_t stack_profile,
                                             uint8_t tls_profile)
{
    return session_open_common(session, config, source, specs, log, outcome, stack_profile,
                               tls_profile, 1, 0);
}

/* The SAME startup pipeline with the session-owned service resources ON: the TLS
 * kernel mask, the reply ledger, the realm's own PID and the descriptor attachment.
 * The ledger/context/seed/PID rules are documented at the declaration. */
gr_status gr_session_open_with_specs_startup_services(gr_session *session,
                                                      const gr_config *config,
                                                      const gr_asset_source *source,
                                                      const gr_asset_spec specs[3],
                                                      const gr_log *log, gr_outcome *outcome,
                                                      uint8_t stack_profile,
                                                      uint8_t tls_profile)
{
    return session_open_common(session, config, source, specs, log, outcome, stack_profile,
                               tls_profile, 1, 1);
}

gr_status gr_session_open_with_specs(gr_session *session, const gr_config *config,
                                     const gr_asset_source *source,
                                     const gr_asset_spec specs[3], const gr_log *log,
                                     gr_outcome *outcome)
{
    return gr_session_open_with_specs_profile(session, config, source, specs, log, outcome,
                                              GR_STACK_PROFILE_NONE);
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

    outcome->entry_mode = witness->entry_mode;
    outcome->stack_va = witness->stack_va;
    outcome->stack_bytes = witness->stack_bytes;
    outcome->stack_words_total = witness->stack_words;
    outcome->stack_words_known = witness->stack_words_known;
    if (session->stack_len != 0u && witness->stack_bytes == session->stack_len) {
        uint32_t stack_known = 0u;
        uint32_t stack_total = 0u;

        if (gr_map_known_span(&session->map, witness->stack_va, witness->stack_bytes, &stack_known,
                              &stack_total) == GR_OK) {
            outcome->stack_words_total = stack_total;
            outcome->stack_words_known = stack_known;
            if (stack_known != witness->stack_words_known) {
                gr_log_emit(log, "runtime: WARNING stack knownness mismatch backend=%lu map=%lu",
                            (unsigned long)witness->stack_words_known,
                            (unsigned long)stack_known);
            }
        }
        /* Bounded witness: the last eight words (the pushes happen at the top). */
        {
            uint32_t first = 0u;
            uint32_t words = outcome->stack_words_total;

            outcome->stack_witness_count = 0u;
            if (words > GR_STACK_WITNESS_WORDS) {
                first = words - GR_STACK_WITNESS_WORDS;
            }
            for (i = 0u; i < GR_STACK_WITNESS_WORDS && first + i < words; ++i) {
                uint32_t va = witness->stack_va + (first + i) * 4u;
                uint32_t value = 0u;
                uint8_t known = 0u;

                if (gr_map_known_word(&session->map, va, &known) == GR_OK && known &&
                    gr_map_read_u32(&session->map, va, &value) == GR_OK) {
                    outcome->stack_witness_words[i] = value;
                    outcome->stack_witness_known[i] = 1u;
                } else {
                    outcome->stack_witness_words[i] = 0u;
                    outcome->stack_witness_known[i] = 0u;
                }
                outcome->stack_witness_count += 1u;
            }
        }
    }

    /* Mode-2 data-word and SVC witness: copy the real observed fields. */
    outcome->data_word_va = witness->data_word_va;
    outcome->data_word_value = witness->data_word_value;
    outcome->data_word_valid = witness->data_word_valid;
    outcome->svc_attempts = witness->svc_attempts;
    outcome->svc_record_count = witness->svc_record_count;
    memcpy(outcome->svc_records, witness->svc_records,
           sizeof(gr_entry_svc_record) * (size_t)witness->svc_record_count);

    /* Explicit kernel-SVC profile registry state.  Zero for every profile that
     * does not own a typed object table, so no report invents a live handle. */
    outcome->kernel_profile = witness->kernel_profile;
    outcome->kernel_capacity = witness->kernel_capacity;
    outcome->kernel_live = witness->kernel_live;
    outcome->kernel_created = witness->kernel_created;
    outcome->kernel_closed = witness->kernel_closed;
    outcome->kernel_last_handle = witness->kernel_last_handle;
    outcome->kernel_last_handle_live = witness->kernel_last_handle_live;
    outcome->kernel_last_kind = witness->kernel_last_kind;

    /* Bounded witness of BSS rewrites: read the value back through the map so a
     * report never repeats a store record without observing memory. */
    outcome->bss_store_count = 0u;
    for (i = 0u; i < witness->bss_rewrite_count && i < 8u; ++i) {
        uint32_t value = 0u;
        uint8_t known = 0u;

        outcome->bss_store_va[i] = witness->bss_rewrites[i].va;
        outcome->bss_store_value[i] = witness->bss_rewrites[i].value;
        outcome->bss_store_known[i] = 0u;
        if (gr_map_known_word(&session->map, outcome->bss_store_va[i], &known) == GR_OK && known &&
            gr_map_read_u32(&session->map, outcome->bss_store_va[i], &value) == GR_OK &&
            value == outcome->bss_store_value[i]) {
            outcome->bss_store_known[i] = 1u;
        } else {
            gr_log_emit(log, "runtime: WARNING BSS rewrite at 0x%08lx not observed in memory",
                        (unsigned long)outcome->bss_store_va[i]);
        }
        outcome->bss_store_count += 1u;
    }

    /* "BSS complete" is a fact about guest MEMORY, not about which stop reason
     * ended the run: it is derived only from the knownness just refreshed above.
     * A profile that stops UNSUPPORTED after the whole BSS really was written (the
     * prefix profiles do) therefore reports complete == 1 while its state stays
     * UNSUPPORTED -- it is never called game_complete.  The opaque path in
     * report_backend_cpu() zeroes bss_words_total, so it stays 0 there. */
    outcome->guest_bss_complete =
        (outcome->bss_words_total > 0u && outcome->bss_words_known == outcome->bss_words_total)
            ? 1
            : 0;
}

/* Pure identity guard: ONLY the two static built-in entry ops may be handed to
 * gr_backend_entry_witness(), which interprets the self pointer as entry_backend.
 * A replaceable/opaque backend self must never be dereferenced by the framework. */
static int backend_is_builtin_entry(const gr_backend_ops *ops)
{
    return ops == &gr_backend_entry_ops || ops == &gr_backend_entry_ctor_ops ||
           ops == &gr_backend_entry_platform_ops || ops == &gr_backend_entry_kernel_ops ||
           ops == &gr_backend_entry_arbiter_wrapper_ops ||
           ops == &gr_backend_entry_arbiter_caller_ops ||
           ops == &gr_backend_entry_arbiter_tls_ops ||
           ops == &gr_backend_entry_startup_ops;
}

/* Shared normal/terminal CPU report.  For a non-builtin opaque backend the
 * framework does not read the handle at all; CPU state stays unknown instead of
 * fabricating zero-valued known registers. */
static void report_backend_cpu(gr_session *session, const gr_backend_ops *ops,
                               gr_outcome *outcome, const gr_log *log,
                               gr_entry_witness *witness)
{
    memset(witness, 0, sizeof(*witness));
    if (backend_is_builtin_entry(ops) && session->backend_active &&
        gr_backend_entry_witness(session->backend_self, witness) == GR_OK) {
        fill_entry_report(session, outcome, witness, log);
        return;
    }
    outcome->guest_state_known = 0;
    outcome->guest_pc = 0u;
    outcome->guest_arm_state = 0;
    outcome->guest_r_known_mask = 0u;
    outcome->guest_cpsr_nzcv = 0u;
    outcome->guest_cpsr_known = 0u;
    outcome->guest_memory_writes = 0u;
    outcome->entry_mode = 0u;
    outcome->bss_bytes = 0u;
    outcome->bss_words_total = 0u;
    outcome->bss_words_known = 0u;
    outcome->guest_bss_complete = 0;
    outcome->bss_witness_count = 0u;
    outcome->bss_store_count = 0u;
    outcome->stack_va = 0u;
    outcome->stack_bytes = 0u;
    outcome->stack_words_total = 0u;
    outcome->stack_words_known = 0u;
    outcome->stack_witness_count = 0u;
    outcome->data_word_va = 0u;
    outcome->data_word_value = 0u;
    outcome->data_word_valid = 0u;
    outcome->svc_attempts = 0u;
    outcome->svc_record_count = 0u;
    outcome->kernel_profile = 0u;
    outcome->kernel_capacity = 0u;
    outcome->kernel_live = 0u;
    outcome->kernel_created = 0u;
    outcome->kernel_closed = 0u;
    outcome->kernel_last_handle = 0u;
    outcome->kernel_last_handle_live = 0u;
    outcome->kernel_last_kind = 0u;
}

gr_status gr_session_step_with_backend(gr_session *session, const gr_backend_ops *ops,
                                       uint32_t budget, gr_outcome *outcome, const gr_log *log)
{
    void *backend_self = NULL;
    char why[GR_REASON_MAX];
    uint32_t executed = 0u;
    uint32_t pc;
    uint32_t remaining;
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
    if (session->backend_active && session->active_ops != ops) {
        /* Replacing the backend would discard PC/registers/knownness/provenance
         * without an explicit close.  Refuse and mutate nothing. */
        set_reason(outcome, "session already owns a different backend; refusing replacement");
        outcome->status = GR_E_INVALID_ARG;
        return GR_E_INVALID_ARG;
    }
    if (session->terminal) {
        /* Sticky terminal state: no re-init, no restart, no extra guest work. */
        report_backend_cpu(session, ops, outcome, log, &witness);
        outcome->backend_available = 1;
        outcome->attempted_execution = 1;
        outcome->instructions_executed = 0u;
        outcome->guest_semantic_steps = session->budget_used;
        outcome->state = session->terminal_state;
        outcome->status = session->terminal_status;
        set_reason(outcome, "session already terminated; no new step and no restart");
        gr_log_emit(log, "runtime: terminal session re-step status=%s executed=0",
                    gr_status_name(session->terminal_status));
        return session->terminal_status;
    }
    if (!session->backend_active) {
        status = ops->init(&backend_self, &session->map, log, why, sizeof(why));
        if (status != GR_OK) {
            /* An init that fails after allocating must be cleaned up here. */
            if (backend_self != NULL && ops->fini != NULL) {
                ops->fini(backend_self);
            }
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
        session->backend_self = backend_self;
        session->active_ops = ops;
        session->backend_active = 1;
        session->backend_pc = GR_CODE_VA;
        session->budget_used = 0u;
    }

    outcome->backend_available = 1;
    outcome->attempted_execution = 1;
    strncpy(outcome->backend_name, ops->name, sizeof(outcome->backend_name) - 1u);
    outcome->backend_name[sizeof(outcome->backend_name) - 1u] = '\0';

    remaining = budget;
    if (remaining > GR_ENTRY_MAX_SEMANTIC_STEPS - session->budget_used) {
        remaining = GR_ENTRY_MAX_SEMANTIC_STEPS - session->budget_used;
    }
    pc = session->backend_pc;
    if (remaining == 0u) {
        /* Cumulative cap reached (or caller asked for zero): no step, no write. */
        (void)snprintf(why, sizeof(why), "cumulative semantic budget exhausted at pc 0x%08lx",
                       (unsigned long)pc);
        status = GR_E_BACKEND_BUDGET;
    } else {
        status = session->active_ops->step(session->backend_self, remaining, &executed, &pc, why,
                                           sizeof(why));
        session->backend_pc = pc;
        session->budget_used += executed;
    }
    outcome->instructions_executed = executed;
    outcome->guest_semantic_steps = session->budget_used;

    report_backend_cpu(session, ops, outcome, log, &witness);

    switch (status) {
    case GR_E_BACKEND_ENTRY_COMPLETE:
        outcome->state = (witness.entry_mode == 1u) ? GR_STATE_ENTRY_CTOR_COMPLETE
                                                    : GR_STATE_ENTRY_BSS_COMPLETE;
        /* "complete" here means the pinned stop was reached honestly: either BX
         * returned to 0x00100004 (BSS-only mode) or the ctor's POP {r4,pc}
         * returned to 0x00100008 (ctor+stack mode).  The next block is NOT
         * executed and this is NOT game progress.  guest_bss_complete is NOT set
         * here: fill_entry_report() derives it from the refreshed knownness, so an
         * UNSUPPORTED stop after a fully written BSS is reported honestly too
         * while the state stays UNSUPPORTED. */
        session->terminal = 1;
        session->terminal_status = status;
        session->terminal_state = outcome->state;
        break;
    case GR_E_BACKEND_BUDGET:
        /* Resumable: keep the live backend and its PC/records. */
        outcome->state = GR_STATE_BACKEND_BUDGET_STOP;
        break;
    case GR_E_BACKEND_UNSUPPORTED:
        outcome->state = GR_STATE_BACKEND_UNSUPPORTED;
        session->terminal = 1;
        session->terminal_status = status;
        session->terminal_state = outcome->state;
        break;
    case GR_E_BACKEND_FAULT:
    case GR_E_BACKEND_PIN_MISMATCH:
        outcome->state = GR_STATE_BACKEND_FAILED;
        session->terminal = 1;
        session->terminal_status = status;
        session->terminal_state = outcome->state;
        break;
    default:
        outcome->state = GR_STATE_BACKEND_FAILED;
        session->terminal = 1;
        session->terminal_status = status;
        session->terminal_state = outcome->state;
        break;
    }
    outcome->status = status;
    set_reason(outcome, why);
    /* Short lines on purpose: GR_LOG_LINE_MAX is 192 bytes and the single long line
     * this replaces was truncated mid-way, dropping the bss total -- the number that
     * says whether the BSS really was fully written.  No buffer or JSON cap is
     * enlarged and every value still comes from the same refreshed outcome. */
    gr_log_emit(log, "runtime: entry backend stop=%s steps=%lu cumulative=%lu",
                gr_status_name(status), (unsigned long)executed,
                (unsigned long)session->budget_used);
    gr_log_emit(log, "runtime: writes=%lu pc=0x%08lx",
                (unsigned long)outcome->guest_memory_writes, (unsigned long)outcome->guest_pc);
    gr_log_emit(log, "runtime: r0=%s r1=%s r2=%s lr=%s",
                (outcome->guest_r_known_mask & (1u << 0)) ? "known" : "unknown",
                (outcome->guest_r_known_mask & (1u << 1)) ? "known" : "unknown",
                (outcome->guest_r_known_mask & (1u << 2)) ? "known" : "unknown",
                (outcome->guest_r_known_mask & (1u << 14)) ? "known" : "unknown");
    gr_log_emit(log, "runtime: known=0x%04lx nzcv_known=0x%02x bss_known=%lu/%lu",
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

gr_status gr_runtime_run_with_ctor_backend(const gr_config *config, const gr_asset_source *source,
                                           const gr_log *log, uint32_t budget,
                                           gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    status = session_open_production(&session, config, source, log, outcome,
                                     GR_STACK_PROFILE_CTR_MAIN);
    if (status == GR_OK) {
        status = gr_session_step_with_backend(&session, &gr_backend_entry_ctor_ops, budget, outcome,
                                              log);
    }
    gr_session_close(&session);
    return status;
}

gr_status gr_runtime_run_with_platform_backend(const gr_config *config,
                                               const gr_asset_source *source, const gr_log *log,
                                               uint32_t budget, gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    status = session_open_production(&session, config, source, log, outcome,
                                     GR_STACK_PROFILE_CTR_MAIN);
    if (status == GR_OK) {
        status = gr_session_step_with_backend(&session, &gr_backend_entry_platform_ops, budget,
                                              outcome, log);
    }
    gr_session_close(&session);
    return status;
}

gr_status gr_runtime_run_with_kernel_backend(const gr_config *config,
                                             const gr_asset_source *source, const gr_log *log,
                                             uint32_t budget, gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    status = session_open_production(&session, config, source, log, outcome,
                                     GR_STACK_PROFILE_CTR_MAIN);
    if (status == GR_OK) {
        status = gr_session_step_with_backend(&session, &gr_backend_entry_kernel_ops, budget,
                                              outcome, log);
    }
    /* Closing the session is what destroys the per-run object table, so a
     * handle published to the guest never outlives the run that owns it. */
    gr_session_close(&session);
    return status;
}

gr_status gr_runtime_run_with_arbiter_wrapper_backend(const gr_config *config,
                                                      const gr_asset_source *source,
                                                      const gr_log *log, uint32_t budget,
                                                      gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    status = session_open_production(&session, config, source, log, outcome,
                                     GR_STACK_PROFILE_CTR_MAIN);
    if (status == GR_OK) {
        status = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_wrapper_ops,
                                              budget, outcome, log);
    }
    /* One owner, one lifetime: closing the session finalises the wrapper backend
     * exactly once and therefore destroys its per-run object table exactly once. */
    gr_session_close(&session);
    return status;
}

gr_status gr_runtime_run_with_arbiter_caller_backend(const gr_config *config,
                                                     const gr_asset_source *source,
                                                     const gr_log *log, uint32_t budget,
                                                     gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    status = session_open_production(&session, config, source, log, outcome,
                                     GR_STACK_PROFILE_CTR_MAIN);
    if (status == GR_OK) {
        status = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_caller_ops,
                                              budget, outcome, log);
    }
    /* One owner, one lifetime: closing the session finalises the caller backend
     * exactly once, so the handle the caller stored into the guest's own DATA word
     * never outlives the run that published it. */
    gr_session_close(&session);
    return status;
}

gr_status gr_runtime_run_with_arbiter_tls_backend(const gr_config *config,
                                                 const gr_asset_source *source,
                                                 const gr_log *log, uint32_t budget,
                                                 gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    /* Both explicit profiles: the main-stack launch policy AND the per-session
     * main-thread TLS backing the helper's TPIDRUR0 answer is resolved from. */
    status = session_open_production_profiles(&session, config, source, log, outcome,
                                              GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN,
                                              0, 0);
    if (status == GR_OK) {
        status = gr_session_step_with_backend(&session, &gr_backend_entry_arbiter_tls_ops, budget,
                                              outcome, log);
    }
    /* One owner, one lifetime: closing the session finalises the TLS backend exactly
     * once (destroying its per-run object table once) and releases the TLS backing
     * it borrowed from this session -- in that order, so no guest store or witness
     * can outlive the buffer it refers to. */
    gr_session_close(&session);
    return status;
}

gr_status gr_runtime_run_with_startup_backend(const gr_config *config,
                                              const gr_asset_source *source, const gr_log *log,
                                              uint32_t budget, gr_outcome *outcome)
{
    gr_session session;
    gr_status status;

    if (outcome == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&session, 0, sizeof(session));
    /* Both explicit profiles -- the main-stack launch policy AND the per-session
     * main-thread TLS backing the helper's TPIDRUR0 answer resolves from -- plus the
     * session-owned BSS write-identity array, which is what lets the continuous
     * stage's exclusive reservation observe a later same-value store on BSS memory
     * (e.g. the guest's own pool/lock initialisation). */
    /* Production continuous builtin factory: BOTH explicit profiles, the session-owned
     * BSS write identity AND -- new in this batch -- the session-owned service resources
     * of the SAME session, so the built-in startup backend reaches a real context, a
     * real ledger and a real realm PID instead of a guessed service.  The identity of
     * gr_backend_entry_startup_ops below is still compared by POINTER, never by name. */
    status = session_open_production_profiles(&session, config, source, log, outcome,
                                              GR_STACK_PROFILE_CTR_MAIN, GR_TLS_PROFILE_CTR_MAIN,
                                              1, 1);
    if (status == GR_OK) {
        status = gr_session_step_with_backend(&session, &gr_backend_entry_startup_ops, budget,
                                              outcome, log);
    }
    /* One owner, one lifetime: closing finalises this backend exactly once (which
     * drops the exclusive reservation, then destroys the per-run object table) and
     * only afterwards releases the segment buffers, the BSS identity array included
     * -- so no guest store, witness or reservation can outlive what it names. */
    gr_session_close(&session);
    return status;
}
