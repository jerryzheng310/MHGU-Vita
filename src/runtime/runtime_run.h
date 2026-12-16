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
#include "backend_entry.h"
#include "guest_image.h"
#include "guest_layout.h"
#include "guest_map.h"
#include "log.h"
#include "process_info.h"
#include "runtime.h"
#include "srv_endpoint.h"

#include <stdint.h>

#define GR_PATH_MAX 128
#define GR_REASON_MAX 192
#define GR_DEFAULT_ASSET_DIR "ux0:/data/mhxx/data"

/* Explicit main-stack launch profiles.  NONE is the default and keeps every
 * earlier caller (and the BSS-only backend) stack-less and unchanged. */
#define GR_STACK_PROFILE_NONE 0u
#define GR_STACK_PROFILE_CTR_MAIN 1u /* "ctr-main-stack-10000000" */

/* Explicit per-session main-thread TLS profiles.  NONE is the default and keeps
 * every earlier caller (and every earlier test/run entry) on the declared-only
 * TLS slot: the same 5 backed / 7 declared regions, with no invented TLS bytes.
 * CTR_MAIN replaces that SAME declared slot (0x1ff82000/0x200) with a 512-byte
 * buffer OWNED BY THE SESSION -- host poison 0xC7, every word explicitly
 * guest-UNKNOWN -- so the opt-in arbiter-TLS profile can answer TPIDRUR0 with the
 * base VA of a really mapped region instead of a constant.  It is not the Vita
 * host's TLS, it models no thread, and it claims no kernel/handle semantics. */
#define GR_TLS_PROFILE_NONE 0u
#define GR_TLS_PROFILE_CTR_MAIN 1u /* explicit per-session main-thread TLS backing */

/* Every granule of the session-owned 512-byte TLS slot has one KERNEL-knownness cell
 * beside the guest's own byte mask: the low four bits of a cell are the four bytes of
 * that word.  The two masks are SEPARATE sources of truth -- a real kernel reply
 * claims only the bytes it committed, a guest store clears exactly its own word, and
 * a read takes the union -- so neither mask is ever derived from the other.  The cell
 * count is the TLS slot size in words; a cell of ZERO means "the kernel has claimed
 * nothing here", which is NOT a guest-known zero. */
#define GR_SESSION_TLS_KERNEL_CELLS (GR_TLS_SLOT_LEN / 4u)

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
    /* Mode-2 platform-init prefix: data word observed by LDR and bounded SVC
     * witness.  All fields are zero-initialised by gr_outcome_init; the foreign
     * opaque path in report_backend_cpu leaves them at zero. */
    uint32_t data_word_va;
    uint32_t data_word_value;
    uint8_t data_word_valid; /* 1 = word was actually read from guest memory */
    uint32_t svc_attempts;   /* true total SVC crossings (not capped)        */
    uint8_t svc_record_count;
    gr_entry_svc_record svc_records[GR_ENTRY_SVC_WITNESS];
    /* Explicit kernel-SVC profile registry state, as the backend reports it.
     * kernel_last_handle_live is a real lookup of the published handle. */
    uint8_t kernel_profile;
    uint32_t kernel_capacity;
    uint32_t kernel_live;
    uint32_t kernel_created;
    uint32_t kernel_closed;
    uint32_t kernel_last_handle;
    uint8_t kernel_last_handle_live;
    uint32_t kernel_last_kind;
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
    /* NEW explicit continuous-startup memory profile: the BSS region carries
     * per-word write identity too.  The array is session-owned, calloc'd by
     * map_segments (bss_words * sizeof(uint32_t)) and released by
     * release_segments.  It starts at 0 as METADATA ("no write yet") and never
     * makes an unwritten BSS word guest-known: the guest's own zero loop still
     * establishes those words through gr_map_write_u32().  Only
     * gr_session_open_with_specs_startup() sets bss_epoch_profile, so every earlier
     * open (and every earlier test) keeps the BSS region WITHOUT epochs, byte for
     * byte. */
    uint8_t bss_epoch_profile;
    uint32_t *bss_epoch;
    /* Explicit main-thread TLS profile: the session owns the backing for the
     * declared 0x1ff82000/0x200 slot (poisoned, every word unknown).  Two sessions
     * share that guest VA but never share a host buffer, and closing a session
     * releases only its own.  With GR_TLS_PROFILE_NONE these stay NULL and the
     * slot remains declared-only. */
    uint8_t tls_profile;
    uint8_t *tls;
    uint8_t *tls_known;
    uint32_t tls_len;
    /* Explicit continuous-startup byte granularity: the SAME session-owned TLS slot
     * additionally carries a per-byte knownness mask and a per-word write-identity
     * array, so a real `strb` into TLS content can record exactly one byte and still
     * invalidate a reservation taken on that word.  Both are NULL for every earlier
     * open (and for the plain TLS profile), which keeps those maps byte for byte as
     * they were: a word-only TLS region models no byte and a byte access there is
     * refused rather than guessed.  Only gr_session_open_with_specs_startup() sets
     * tls_byte_profile, and it allocates them with the rest of the profile, so a
     * failed allocation is unwound by the one gr_session_close(). */
    uint8_t tls_byte_profile;
    uint8_t *tls_byte_known;
    uint32_t *tls_epoch;
    /* The ONE guest-process descriptor of this session (process_info.[ch]).  It is
     * OWNED here (embed by value: no allocation, no shared global and no second
     * owner), initialised once from the already loader-verified exheader bytes plus
     * the address space this open really created, and bound into `map` so the backend
     * can pin it by pointer + generation.  process_profile is 1 only for the explicit
     * continuous-startup open; every earlier open leaves it 0, the map binding NULL and
     * every behaviour byte for byte as before. */
    gr_pi_model process;
    uint8_t process_profile;
    /* The ONE compat service context of THIS session (compat/3ds/srv_endpoint.h),
     * embedded BY VALUE beside the process descriptor it belongs to: no allocation, no
     * global "current service" pointer and no second owner.  The reply LEDGER and the
     * TLS kernel-knownness mask are session-owned too -- the context only keeps the
     * pointers it was given and gr_srv_context_fini() frees NOTHING -- so the session
     * is the single owner that finalises the ledger and frees the mask.
     * services_profile is 1 only for the explicit services-on startup open; every
     * earlier open leaves it 0, the context and ledger zeroed, tls_kernel_known NULL
     * and every behaviour byte for byte as before.  services_ready is 1 only after the
     * ledger was initialised, this realm's OWN virtual PID was allocated and the
     * context was attached to this descriptor: it is never set from a guess, and a
     * guest-process descriptor whose policy metadata is not ready leaves it 0 while
     * the core stays open. */
    uint8_t services_profile;
    uint8_t services_ready;
    gr_srv_context srv;
    gr_map_kernel_reply_ledger srv_ledger;
    uint8_t *tls_kernel_known; /* GR_SESSION_TLS_KERNEL_CELLS cells, calloc'd zero */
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

/* Same pipeline with BOTH explicit profiles: the main-stack launch profile and the
 * per-session main-thread TLS backing.  tls_profile must be GR_TLS_PROFILE_NONE or
 * GR_TLS_PROFILE_CTR_MAIN.  Every earlier entry point is this function with
 * GR_TLS_PROFILE_NONE, so its behaviour (including the declared-only TLS slot) is
 * unchanged. */
gr_status gr_session_open_with_specs_profiles(gr_session *session, const gr_config *config,
                                             const gr_asset_source *source,
                                             const gr_asset_spec specs[3], const gr_log *log,
                                             gr_outcome *outcome, uint8_t stack_profile,
                                             uint8_t tls_profile);

/* Same pipeline with the explicit continuous-startup memory profile: the
 * session-owned BSS write-identity array (one uint32 per BSS word, registered
 * through gr_map_add_ex_epoch) in addition to both profiles above.  This is what
 * lets the continuous A32 stage take a REAL exclusive reservation on BSS memory:
 * without per-word write identity a later same-value store would be invisible and
 * the reservation would be fake.  It is not a new default -- every earlier entry
 * keeps the BSS region exactly as it was (no epoch array, same bytes, same
 * knownness).
 *
 * This SAME open is also the only one that gives the session-owned TLS slot its
 * byte granularity: a per-byte knownness mask (fine knowledge next to the coarse
 * word summary) plus a per-word write-identity array.  Without them the 16-word
 * zero loop and the partially-known `strb` of the real TLS initialiser could not be
 * modelled at all: a word store would have to claim four bytes it never wrote, and
 * a byte store could not invalidate the word's reservation.  Both arrays are
 * session-owned, start zeroed ("nothing written yet, no byte known"), and are
 * released by the same gr_session_close(); every earlier open keeps a word-only
 * TLS region with no epoch, byte for byte. */
gr_status gr_session_open_with_specs_startup(gr_session *session, const gr_config *config,
                                             const gr_asset_source *source,
                                             const gr_asset_spec specs[3], const gr_log *log,
                                             gr_outcome *outcome, uint8_t stack_profile,
                                             uint8_t tls_profile);

/* Same pipeline as the continuous-startup entry above PLUS the compat-service
 * resources of the SAME session.  The session-owned TLS slot is then registered with a
 * real kernel-knownness mask (gr_map_add_ex_known_kernel) next to its byte mask and
 * write identity, and AFTER the real gr_pi_init()/gr_map_bind_process() pair has
 * produced a READY guest-process descriptor this open initialises the session's own
 * reply ledger, initialises the session's own service context, publishes ledger + mask
 * -- which allocates THIS realm's own virtual PID by the explicit policy in
 * srv_endpoint.[ch]: PID 1, not the old harness's 16, not the host pid, not the
 * exheader program id and not a re-labelled ownership generation -- and attaches that
 * context to this descriptor in the one call that also freezes the init seed.  The
 * seed is folded from this session's own verified digests, never from the generation.
 *
 * This is a SEPARATE, explicit startup API.  Every earlier entry point -- including
 * gr_session_open_with_specs_startup() -- keeps services OFF (no kernel mask, no
 * ledger, no context, no attachment), so the older paths stay byte for byte.  A
 * descriptor that is not ready leaves the CORE open with NO service context
 * (services_ready == 0) instead of inventing metadata, a PID or a Result, and both
 * service SVCs keep refusing.  A failing allocation, registration or publication is
 * unwound by the ONE gr_session_close(), which finalises the context and then the
 * ledger before the process descriptor and the TLS backing are released, and frees the
 * kernel mask exactly once. */
gr_status gr_session_open_with_specs_startup_services(gr_session *session,
                                                      const gr_config *config,
                                                      const gr_asset_source *source,
                                                      const gr_asset_spec specs[3],
                                                      const gr_log *log, gr_outcome *outcome,
                                                      uint8_t stack_profile,
                                                      uint8_t tls_profile);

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

/* Production platform-init prefix path: same stack profile, runs
 * gr_backend_entry_platform_ops which stops honestly at the SVC #0x21 at
 * 0x0012b114 with UNSUPPORTED.  SVC witness and data-word observation are
 * reported through the outcome. */
gr_status gr_runtime_run_with_platform_backend(const gr_config *config,
                                               const gr_asset_source *source, const gr_log *log,
                                               uint32_t budget, gr_outcome *outcome);

/* Explicit kernel-SVC profile path: same stack profile and pinned prefix, but
 * the SVC #0x21 is answered by the per-run address-arbiter service (real object
 * + handle) through gr_backend_entry_kernel_ops.  The platform-prefix entry
 * above keeps its unconditional refusal; this is a separate, opt-in run entry.
 * A successful answer is NOT gameplay: the run still stops at 0x0012b118. */
gr_status gr_runtime_run_with_kernel_backend(const gr_config *config, const gr_asset_source *source,
                                            const gr_log *log, uint32_t budget,
                                            gr_outcome *outcome);

/* Explicit arbiter-wrapper profile path: same stack profile, same pinned prefix
 * and same real SVC #0x21 answer as the kernel entry above, but the four pinned
 * original wrapper words at 0x0012b118..0x0012b124 then really execute
 * (ldr r2,[sp] / str r1,[r2] into the caller's out slot / add sp,sp,#4 /
 * bx lr) and the run stops at the REAL LR target 0x0012aac4, whose caller is not
 * modelled yet.  The platform and kernel entries above keep their exact previous
 * stops; this is a separate, opt-in run entry. */
gr_status gr_runtime_run_with_arbiter_wrapper_backend(const gr_config *config,
                                                      const gr_asset_source *source,
                                                      const gr_log *log, uint32_t budget,
                                                      gr_outcome *outcome);

/* Explicit arbiter-caller profile path (the deployed one): same stack profile,
 * same pinned prefix, same real SVC #0x21 answer and same four pinned wrapper
 * words as the wrapper entry above, and then the five pinned ORIGINAL caller
 * words at 0x0012aac4..0x0012aad4 really execute:
 *   and r0,r0,#0x80000000 / cmp r0,#0 / ldrge r0,[sp] / strge r0,[r4] /
 *   pop {r3,r4,r5,pc}
 * so the live handle the svc published is loaded back off the caller's stack
 * frame, stored into the initialized-data global 0x00d41058 through the guest
 * map, and the frame is popped for real: r3 becomes that handle, r4/r5 return to
 * their original (opaque) values and unknownness, SP is back at 0x0ffffff0 and PC
 * comes from the saved LR slot (0x0012aae4), where the run stops honestly.  The
 * wrapper entry above keeps stopping at 0x0012aac4 exactly as before; this is a
 * separate, opt-in run entry and its receipt is host-visible only (no new device
 * JSON field). */
gr_status gr_runtime_run_with_arbiter_caller_backend(const gr_config *config,
                                                     const gr_asset_source *source,
                                                     const gr_log *log, uint32_t budget,
                                                     gr_outcome *outcome);

/* Explicit arbiter-TLS profile path (the newest opt-in entry): same stack profile,
 * same per-session main-thread TLS backing, same pinned prefix, same real SVC #0x21
 * answer, same four wrapper words and same five caller words as the caller entry
 * above, and then the five pinned ORIGINAL helper words at
 * 0x0012aae4..0x0012ab88:
 *   bl 0x0012ab7c / mrc p15,0,r0,c13,c0,3 (TPIDRUR0) / ldr r1,[pc,#4] /
 *   str r0,[r1,#4] / bx lr
 * The MRC answers with the base VA of the session's OWN mapped TLS region (never a
 * constant, never the Vita host TLS), the store into the initialized-data word
 * 0x00d3f578 really commits through the guest map, and the run stops honestly at
 * the PC the helper's real LR restored (0x0012aae8).  Nothing after that PC is
 * fetched, no TLS content is read, and this is neither thread scheduling nor
 * gameplay: the caller/series entries above keep their exact previous stops. */
gr_status gr_runtime_run_with_arbiter_tls_backend(const gr_config *config,
                                                 const gr_asset_source *source,
                                                 const gr_log *log, uint32_t budget,
                                                 gr_outcome *outcome);

/* Explicit continuous-startup profile path (the newest opt-in entry; still only an
 * internal source-level run entry, nothing is packaged or published): both explicit
 * profiles (ctr-main stack AND the per-session main-thread TLS backing) PLUS the
 * session-owned BSS write-identity array, driving gr_backend_entry_startup_ops.  It
 * runs the pinned prefix, the real svc #0x21, the four wrapper / five caller / five
 * helper words and then keeps executing the ORIGINAL instruction stream until the
 * first genuinely unsupported encoding, user-mode SVC, unsupported memory form or
 * the semantic budget.  It is not the engine and produces no game frame; the older
 * entries above keep their exact previous stops. */
gr_status gr_runtime_run_with_startup_backend(const gr_config *config,
                                              const gr_asset_source *source, const gr_log *log,
                                              uint32_t budget, gr_outcome *outcome);

#endif /* MHXX_RUNTIME_RUN_H */
