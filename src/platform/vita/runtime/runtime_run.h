/* Runtime session: asset gate -> guest map -> backend.
 *
 * Session shape matters for V1: a future ARM/Thumb interpreter or recompiled
 * dispatcher needs the guest image to outlive a single call, so the API is
 * open/step/close rather than one function.  Today step() can only report that
 * no backend exists — it never reports success.
 *
 * Everything is driven through seams (gr_asset_source, gr_log, gr_backend_ops)
 * so the identical code runs on the Vita and under a host unit test.
 */
#ifndef MHXX_RUNTIME_RUN_H
#define MHXX_RUNTIME_RUN_H

#include "asset_io.h"
#include "backend.h"
#include "guest_image.h"
#include "guest_layout.h"
#include "guest_map.h"
#include "log.h"
#include "runtime.h"

#include <stdint.h>

#define GR_PATH_MAX 128
#define GR_REASON_MAX 192
#define GR_DEFAULT_ASSET_DIR "ux0:data/mhxx"

/* Explicit main-stack launch profiles.  NONE is the default and keeps every
 * earlier caller (and the BSS-only backend) stack-less and unchanged. */
#define GR_STACK_PROFILE_NONE 0u
#define GR_STACK_PROFILE_CTR_MAIN 1u /* "ctr-main-stack-10000000" */

/* Process exit codes. 0 is reserved for "work actually executed" and is never
 * produced: a bounded entry fragment that zeroed the BSS is still not the
 * original engine, so it also exits non-zero. */
#define GR_EXIT_LOAD_FAILED 1    /* asset/map/validation failure                */
#define GR_EXIT_NO_BACKEND 2     /* image loaded+verified, no full engine executed */
#define GR_EXIT_REPORT_FAILED 3  /* log/state reporting itself failed           */
#define GR_EXIT_BACKEND_FAULT 4  /* backend refused guest state/memory          */

typedef struct {
    const char *asset_dir; /* NULL -> GR_DEFAULT_ASSET_DIR */
} gr_config;

typedef enum {
    GR_STATE_BOOT = 0,
    GR_STATE_ASSETS_MISSING = 1,
    GR_STATE_ASSET_LENGTH_REJECTED = 2,
    GR_STATE_ASSET_IO_FAILED = 3,
    GR_STATE_HASH_MISMATCH = 4,
    GR_STATE_MAP_FAILED = 5,
    GR_STATE_IMAGE_READY_NO_BACKEND = 6,
    GR_STATE_BACKEND_FAILED = 7,
    GR_STATE_BACKEND_BUDGET_STOP = 8,  /* entry backend stopped at its budget      */
    GR_STATE_ENTRY_BSS_COMPLETE = 9,   /* BX returned to 0x00100004; next unsupported */
    GR_STATE_BACKEND_UNSUPPORTED = 10, /* e.g. a Thumb target: not implemented     */
    GR_STATE_ENTRY_CTOR_COMPLETE = 11  /* ctor returned to 0x00100008; next unsupported */
} gr_state;

typedef struct {
    gr_state state;
    gr_status status;
    uint32_t code_len;
    uint32_t exheader_len;
    uint32_t crs_len;
    char code_sha256[GR_SHA256_HEX];
    char exheader_sha256[GR_SHA256_HEX];
    char crs_sha256[GR_SHA256_HEX];
    int code_hash_verified;
    int exheader_hash_verified;
    int crs_hash_verified;
    uint32_t mapped_regions;
    /* First word of the original code read back through the guest map. Proves
     * the VA->owned-buffer path returns real bytes, not a synthesised value. */
    int code_word0_valid;
    uint32_t code_word0;
    /* The unresolved CONFIG_MEMORY unit_info boundary from the host run: this
     * runtime must report a fail-closed status here, never a fabricated byte. */
    gr_status config_memory_probe_status;
    int backend_available;
    uint32_t instructions_executed; /* semantic slots actually evaluated          */
    /* Bounded entry-backend report (batch 2).  Unknown guest state is expressed
     * through the knownness masks below; an unknown field is never filled with
     * a fabricated 0, and the state/JSON writer prints it as null. */
    char backend_name[32];
    int attempted_execution;
    uint32_t guest_semantic_steps;
    uint32_t guest_memory_writes;
    int guest_state_known;
    uint32_t guest_pc;
    int guest_arm_state; /* 1 = ARM; 0 = Thumb target observed (unsupported)    */
    uint32_t guest_r[16];
    uint32_t guest_r_known_mask;
    uint32_t guest_cpsr_nzcv;
    uint8_t guest_cpsr_known;
    uint32_t bss_bytes;
    uint32_t bss_words_total;
    uint32_t bss_words_known;
    int guest_bss_complete; /* 1 only when every BSS word was written by the guest */
    uint32_t bss_witness_words[8]; /* bounded witness: first 8 BSS words           */
    uint8_t bss_witness_known[8];  /* 1 = that word is guest-known                 */
    uint32_t bss_witness_count;
    /* Constructor/stack mode report (batch 3).  Bounded witnesses only: eight
     * stack words at the top and up to eight already-known BSS rewrites. */
    uint8_t entry_mode; /* 0 = BSS-only stop 0x00100004; 1 = ctor+stack stop 0x00100008 */
    uint32_t stack_va;
    uint32_t stack_bytes;
    uint32_t stack_words_total;
    uint32_t stack_words_known;
    uint32_t stack_witness_words[8];
    uint8_t stack_witness_known[8];
    uint32_t stack_witness_count;
    uint32_t bss_store_count;
    uint32_t bss_store_va[8];
    uint32_t bss_store_value[8];
    uint8_t bss_store_known[8];
    /* Name of the actual stack launch policy ("none" or the explicit profile). */
    char stack_policy[32];
    char reason[GR_REASON_MAX];
} gr_outcome;

typedef struct {
    gr_asset code;
    gr_asset exheader;
    gr_asset crs;
    gr_map map;
    int opened;
    int image_mapped;
    /* Segmented original image (batch 2).  text/ro are registered directly on
     * the verified code buffer; data and bss are OWNED writable buffers so the
     * user's input is never modified and page padding is never mapped. */
    gr_code_layout layout;
    int layout_ready;
    uint8_t *data_copy;
    uint32_t data_copy_len;
    uint8_t *bss;
    uint8_t *bss_known;
    uint32_t bss_len;
    /* Explicit main-stack profile (batch 3): owned writable storage ending at
     * the launch-policy top, poisoned, every word initially unknown. */
    uint8_t stack_profile;
    uint8_t *stack;
    uint8_t *stack_known;
    uint32_t *stack_epoch; /* per-word write identity for opaque provenance */
    uint32_t stack_len;
    /* Live execution state (batch 4): one backend per session, init once,
     * resumed across step calls, fini once at close. */
    const gr_backend_ops *active_ops;
    void *backend_self;
    uint32_t backend_pc;
    uint32_t budget_used;
    int backend_active;
    int terminal;
    gr_status terminal_status;
    gr_state terminal_state;
} gr_session;

const char *gr_state_name(gr_state state);
void gr_outcome_init(gr_outcome *outcome);

/* Validates the three user-supplied assets, then maps the code image.
 * On failure returns the status and fills outcome->state/reason; the session is
 * left closed and safe to close again. */
gr_status gr_session_open(gr_session *session, const gr_config *config,
                          const gr_asset_source *source, const gr_log *log, gr_outcome *outcome);

/* Same pipeline with caller-supplied expectations (length + pinned digest).
 * gr_session_open() is this function populated with the pinned facts of the
 * real input, so production and test drive identical code; the host test can
 * therefore exercise the mapped-image path with a synthetic buffer without this
 * repository ever holding a game asset.  specs[0..2] are code, exheader, crs. */
gr_status gr_session_open_with_specs(gr_session *session, const gr_config *config,
                                     const gr_asset_source *source,
                                     const gr_asset_spec specs[3], const gr_log *log,
                                     gr_outcome *outcome);

/* Same pipeline with an explicit main-stack launch profile.  profile must be
 * GR_STACK_PROFILE_NONE or GR_STACK_PROFILE_CTR_MAIN; the stack size comes from
 * exheader +0x1C and is strictly validated before any stack byte is mapped. */
gr_status gr_session_open_with_specs_profile(gr_session *session, const gr_config *config,
                                            const gr_asset_source *source,
                                            const gr_asset_spec specs[3], const gr_log *log,
                                            gr_outcome *outcome, uint8_t stack_profile);

/* Executes guest code. With the null backend this always returns
 * GR_E_BACKEND_NOT_IMPLEMENTED and sets instructions_executed = 0. */
gr_status gr_session_step(gr_session *session, uint32_t budget, gr_outcome *outcome,
                          const gr_log *log);

/* Same session, explicit backend.  The backend is initialised on the first call
 * and kept alive/resumed across later calls (PC, registers, knownness, stack
 * provenance and cumulative budget are preserved); it is finalised once by
 * gr_session_close().  A different ops pointer on the same session is refused
 * without mutating state.  The entry backend returns an honest stop reason
 * (budget / entry-BSS complete / unsupported / fault); a terminal stop is
 * sticky (a repeated call reports it with zero new steps and no restart). */
gr_status gr_session_step_with_backend(gr_session *session, const gr_backend_ops *ops,
                                       uint32_t budget, gr_outcome *outcome, const gr_log *log);

void gr_session_close(gr_session *session);

/* Exit code for the process.
 *
 * Reporting failures take precedence over the run outcome: a run whose log or
 * state file could not be written must not be presented as a normal result, and
 * the underlying run state stays visible in the report rather than being
 * rewritten.  log_write_errors < 0 means "log unavailable".
 * Never returns 0. */
int gr_exit_code_for(gr_status run_status, const gr_outcome *outcome, int log_available,
                     int state_written, int log_write_errors);

/* open + step + close convenience wrapper used by the Vita entry point.  This
 * keeps the historical null-backend path (and its tests) unchanged. */
gr_status gr_runtime_run(const gr_config *config, const gr_asset_source *source, const gr_log *log,
                         gr_outcome *outcome);

/* Same pipeline with an explicit backend.  The Vita entry point uses this with
 * gr_backend_entry_ops to run the bounded original entry/BSS fragment; the null
 * backend remains available as the replaceable default. */
gr_status gr_runtime_run_with_backend(const gr_config *config, const gr_asset_source *source,
                                      const gr_log *log, const gr_backend_ops *ops,
                                      uint32_t budget, gr_outcome *outcome);

/* Production constructor+stack path: maps the explicit ctr-main-stack-10000000
 * profile and runs gr_backend_entry_ctor_ops, which stops honestly at
 * 0x00100008.  The BSS-only path above is unchanged and remains available. */
gr_status gr_runtime_run_with_ctor_backend(const gr_config *config, const gr_asset_source *source,
                                           const gr_log *log, uint32_t budget,
                                           gr_outcome *outcome);

#endif /* MHXX_RUNTIME_RUN_H */
