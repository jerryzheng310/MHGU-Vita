/* Witness accessor for the bounded entry backend.
 *
 * WHY THIS FILE EXISTS
 *   backend_entry.c is the largest production source of the runtime and must stay
 *   below the repository's 64 KiB per-source gate (tools/vita/check_artifacts.py).
 *   This TU is a MECHANICAL MOVE of one already-existing body --
 *   gr_backend_entry_witness() -- verbatim: same parameter list, same return
 *   values, same field order, same failure behaviour.  The only additions are
 *     * the backend-instance magic, which moved to backend_entry_internal.h so
 *       both TUs use the identical value, and
 *     * one if-block that fills the opt-in arbiter-wrapper receipt.  It can only
 *       fire when wrapper_profile is set, which only the wrapper initialiser does,
 *       so every earlier profile's witness is unchanged.  That block also fills
 *       the opt-in arbiter-caller receipt, which likewise can only fire on the
 *       caller initialiser's own backend instance.
 *   No call site changed.
 *
 *   The builtin ops identities (gr_backend_entry_ops / _ctor_ops / _platform_ops /
 *   _kernel_ops) and their trivial init adapters are ALSO defined here as a second
 *   verbatim move out of backend_entry.c -- same initialiser order, same step/fini
 *   pointers, same extern names -- for the same 64 KiB per-source gate.  The opt-in
 *   arbiter-wrapper, arbiter-caller and arbiter-TLS identities keep living in their
 *   own TUs, and backend_entry.c still owns the shared entry_ops_step() they all
 *   point at.
 *
 *   The caller-stage receipt is filled by the same accessor and is likewise
 *   private: this round adds no field to the device state JSON, so a host
 *   witness is never presented as a device receipt.
 */
#include "backend_entry_internal.h"
#include "backend_entry_startup_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * Shared, already-exported helpers (mechanical move out of backend_entry.c)
 * -------------------------------------------------------------------------
 * backend_entry.c grew past the repository's 64 KiB per-source gate, so these
 * five functions were moved here BYTE-FOR-BYTE: same names, same parameter
 * lists (all declared in backend_entry_internal.h / backend_entry.h), same
 * bodies, same messages, same return values, same call sites.  None of them
 * touches a static table of backend_entry.c, which is why they can move at all;
 * find_region() and the pin tables deliberately stayed where they are.
 *
 * <stdarg.h>/<stdio.h> are needed by set_why()'s va_list + vsnprintf(),
 * <stdlib.h> by gr_backend_entry_fini()'s free().  <string.h> was already here.
 */
void set_why(char *why, size_t why_len, const char *fmt, ...)
{
    va_list args;

    if (why == NULL || why_len == 0u) {
        return;
    }
    va_start(args, fmt);
    (void)vsnprintf(why, why_len, fmt, args);
    va_end(args);
}

int reg_known(const entry_backend *b, uint32_t index)
{
    return (int)((b->r_known_mask >> index) & 1u);
}

int verify_word(entry_backend *b, uint32_t pc, uint32_t expected, char *why, size_t why_len)
{
    uint32_t actual = 0u;
    gr_status status = gr_map_read_u32(b->map, pc, &actual);

    if (status != GR_OK) {
        set_why(why, why_len, "pinned word at 0x%08lx is not readable: %s", (unsigned long)pc,
                gr_status_name(status));
        return 0;
    }
    if (actual != expected) {
        set_why(why, why_len, "pinned word at 0x%08lx is 0x%08lx, expected 0x%08lx",
                (unsigned long)pc, (unsigned long)actual, (unsigned long)expected);
        return 0;
    }
    return 1;
}

/* NZCV after `a - c`, shared with the opt-in caller stage's real `cmp r0,#0`
 * (declared in backend_entry_internal.h; the body is unchanged). */
void set_nzcv_sub(entry_backend *b, uint32_t a, uint32_t c)
{
    uint32_t result = a - c;
    uint32_t n = (result >> 31) & 1u;
    uint32_t z = (result == 0u) ? 1u : 0u;
    uint32_t carry = (a >= c) ? 1u : 0u;
    uint32_t v = (((a ^ c) & (a ^ result)) >> 31) & 1u;

    b->cpsr_nzcv = (n << 3) | (z << 2) | (carry << 1) | v;
    b->cpsr_known = ENTRY_NZCV_API;
}

void gr_backend_entry_fini(void *self)
{
    entry_backend *b = (entry_backend *)self;

    if (b == NULL) {
        return;
    }
    /* The exclusive reservation belongs to this instance's lifetime: drop it
     * BEFORE the state is freed, so a closed run can never leave a monitor that a
     * later step (or another session) could observe.  Nothing else is cleared
     * here -- the object table below has its own single owner and its own single
     * destroy. */
    entry_startup_reservation_clear(b);
    /* The per-run object table dies with its owner: exactly one destroy per
     * successful create, and a NULL table (non-kernel profile) is a no-op.
     *
     * SERVICE TEARDOWN ORDER (the one the CURRENT entry_srv_release() implies).
     * entry_srv_release() retires the endpoint AND uninstalls this instance's session
     * observer, so calling it first would leave the ClientSessions that are still
     * live in the bank with no observer: the endpoint's active-session count would
     * never be retired by the records that own it (gr_srv_unregister_endpoint() then
     * refuses a still-bound endpoint and nothing here may forge a counter reset).
     * So the pairs really close/retire WHILE the observer, the context, the reply
     * ledger, the TLS region and the process descriptor are all still alive --
     * gr_kernel_objects_destroy() retires every live record and calls the installed
     * session callback for each -- then the bank pointer and its magic go to
     * NULL/0 immediately, before any later cleanup could reach freed storage, and
     * only after that does entry_srv_release() retire the endpoint, drop the pin and
     * uninstall the observer.  The session still owns the descriptor, the ledger and
     * the TLS backing at this point (it releases them AFTER this fini, and a session
     * close already closed its sessions backend-first), so this order frees nothing
     * that an endpoint or a session could still name.  entry_srv_release() is
     * NULL-safe and idempotent, so a partial-init instance is unchanged behaviour. */
    gr_kernel_objects_destroy(b->hle.objects);
    b->hle.objects = NULL;
    b->hle.magic = 0u;
    entry_srv_release(b);
    b->magic = 0u;
    free(b);
}

gr_status gr_backend_entry_witness(const void *self, gr_entry_witness *out)
{
    const entry_backend *b = (const entry_backend *)self;

    if (b == NULL || b->magic != ENTRY_MAGIC || out == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (b->kernel_profile != 0u) {
        out->backend = GR_ENTRY_KERNEL_BACKEND_NAME;
    } else if (b->mode == ENTRY_MODE_CTOR_STACK) {
        out->backend = GR_ENTRY_CTOR_BACKEND_NAME;
    } else if (b->mode == ENTRY_MODE_PLATFORM_SVC_PREFIX) {
        out->backend = GR_ENTRY_PLATFORM_BACKEND_NAME;
    } else {
        out->backend = GR_ENTRY_BACKEND_NAME;
    }
    /* Opt-in arbiter-wrapper profile: its own ops identity plus the real receipt
     * of the four wrapper words.  Only the wrapper initialiser sets this flag.
     * The arbiter-caller profile IS that profile plus the five caller words, so it
     * keeps the wrapper receipt (four words, the answered svc, the out slot) and
     * adds its own on top; only its identity and caller fields are newer. */
    if (b->wrapper_profile != 0u) {
        out->backend = GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME;
        entry_wrapper_witness(b, out);
    }
    if (b->caller_profile != 0u) {
        out->backend = GR_ENTRY_ARBITER_CALLER_BACKEND_NAME;
        entry_caller_witness(b, out);
    }
    /* Opt-in arbiter-TLS profile: the caller profile plus the five pinned helper
     * words and the mapped TLS region they publish.  Only the TLS initialiser sets
     * this flag. */
    if (b->tls_profile != 0u) {
        out->backend = GR_ENTRY_ARBITER_TLS_BACKEND_NAME;
        entry_tls_witness(b, out);
    }
    /* Opt-in continuous-startup profile: the TLS profile PLUS the continuous stage.
     * Only its own initialiser sets startup_profile, so this block can never fire
     * for an older profile and every older witness stays exactly as it was.  The
     * continuous fields report real observations only (the words it retired, the
     * fetches it made, the halt it latched and the reservation it holds); they are
     * zero for a profile that never activated the stage. */
    if (b->startup_profile != 0u) {
        out->backend = GR_ENTRY_STARTUP_BACKEND_NAME;
        entry_startup_witness(b, out);
    }
    out->pc = b->pc;
    out->arm_state = (b->thumb == 0u) ? 1u : 0u;
    out->state_known = b->state_known;
    memcpy(out->r, b->r, sizeof(out->r));
    out->r_known_mask = b->r_known_mask;
    out->cpsr_nzcv = b->cpsr_nzcv;
    out->cpsr_known = b->cpsr_known;
    out->semantic_steps = b->steps;
    out->memory_writes = b->writes;
    out->bss_va = b->bss_va;
    out->bss_bytes = b->bss_bytes;
    out->bss_words = b->bss_words;
    out->bss_words_known = b->bss_words_known;
    out->entry_mode = b->mode;
    out->stack_va = b->stack_va;
    out->stack_bytes = b->stack_bytes;
    out->stack_words = b->stack_words;
    out->stack_words_known = b->stack_words_known;
    out->bss_rewrite_count = (uint8_t)b->rewrite_count;
    memcpy(out->bss_rewrites, b->rewrites, sizeof(b->rewrites));
    out->live_record_count = b->push_count;
    /* Data-word observation (mode 2 only; zeroed for other modes).  The witness
     * reports the CURRENT mapped word at the probe address the prefix's own
     * `ldr r0,[r4]` really observed -- not the cached copy of what that load saw.
     * The runtime report is about guest memory as it stands, so a later store into
     * that global (the caller stage's `strge r0,[r4]`) must show up here.  The
     * read goes through gr_map_read_u32(), so a word that is no longer readable or
     * no longer guest-known is reported as valid == 0 (JSON null), never as a
     * remembered value or a synthesised zero.  The backend's own cached
     * observation is left untouched: it is what the original instruction's branch
     * decision was made on, and rewriting it would falsify that instruction. */
    if (b->data_word_valid != 0u) {
        uint32_t current = 0u;

        if (gr_map_read_u32(b->map, b->data_word_va, &current) == GR_OK) {
            out->data_word_va = b->data_word_va;
            out->data_word_value = current;
            out->data_word_valid = 1u;
        } else {
            out->data_word_va = b->data_word_va;
            out->data_word_value = 0u;
            out->data_word_valid = 0u;
        }
    }
    /* SVC witness ring (mode 2 only). */
    memcpy(out->svc_records, b->svc_records, sizeof(b->svc_records));
    out->svc_record_count = (uint8_t)b->svc_record_count;
    out->svc_attempts = b->svc_attempts;
    /* Kernel-SVC profile registry state.  The counters are the table's own; the
     * live/kind fields come from a REAL typed lookup of the published handle, so
     * a report can never claim a live object that was closed or never allocated.
     * Every other profile keeps the zeroed values from the memset above. */
    out->kernel_profile = b->kernel_profile;
    if (b->hle.objects != NULL) {
        const gr_ko_object *object = NULL;

        out->kernel_capacity = gr_kernel_objects_capacity(b->hle.objects);
        out->kernel_live = gr_kernel_objects_live_count(b->hle.objects);
        out->kernel_created = gr_kernel_objects_created_count(b->hle.objects);
        out->kernel_closed = gr_kernel_objects_closed_count(b->hle.objects);
        out->kernel_last_handle = b->kernel_last_handle;
        if (b->kernel_last_handle != GR_KO_HANDLE_INVALID &&
            gr_kernel_objects_lookup(b->hle.objects, b->kernel_last_handle,
                                     GR_KO_KIND_ADDRESS_ARBITER, &object) == GR_OK &&
            object != NULL) {
            out->kernel_last_handle_live = 1u;
            out->kernel_last_kind = (uint32_t)object->kind;
        }
    }
    return GR_OK;
}

/* -------------------------------------------------------------------------
 * Builtin ops identities (verbatim move from backend_entry.c) + witness
 * -------------------------------------------------------------------------
 * These four definitions and their trivial init adapters used to live at the end
 * of backend_entry.c.  They moved here byte-for-byte (same initialiser order,
 * same gr_backend_entry_*_init target, same shared entry_ops_step pointer, same
 * one-shot gr_backend_entry_fini) so that TU stays under the 64 KiB per-source
 * gate while the TLS/helper stage was added.  No symbol, signature or call site
 * changed; only the object file that defines them did. */
static gr_status entry_ops_init(void **self, const gr_map *map, const gr_log *log, char *why,
                                size_t why_len)
{
    return gr_backend_entry_init(self, map, log, NULL, why, why_len);
}

static gr_status entry_ctor_ops_init(void **self, const gr_map *map, const gr_log *log, char *why,
                                     size_t why_len)
{
    return gr_backend_entry_ctor_init(self, map, log, why, why_len);
}

static void entry_ops_fini(void *self)
{
    gr_backend_entry_fini(self);
}

const gr_backend_ops gr_backend_entry_ops = {
    GR_ENTRY_BACKEND_NAME,
    entry_ops_init,
    entry_ops_step,
    entry_ops_fini,
};

const gr_backend_ops gr_backend_entry_ctor_ops = {
    GR_ENTRY_CTOR_BACKEND_NAME,
    entry_ctor_ops_init,
    entry_ops_step,
    entry_ops_fini,
};

static gr_status entry_platform_ops_init(void **self, const gr_map *map, const gr_log *log,
                                        char *why, size_t why_len)
{
    return gr_backend_entry_platform_init(self, map, log, why, why_len);
}

const gr_backend_ops gr_backend_entry_platform_ops = {
    GR_ENTRY_PLATFORM_BACKEND_NAME,
    entry_platform_ops_init,
    entry_ops_step,
    entry_ops_fini,
};

static gr_status entry_kernel_ops_init(void **self, const gr_map *map, const gr_log *log,
                                      char *why, size_t why_len)
{
    return gr_backend_entry_kernel_init(self, map, log, why, why_len);
}

/* The opt-in kernel-SVC profile is a separate builtin ops identity, not a
 * replaceable plugin: the runtime's typed witness guard recognises exactly this
 * pointer before it reads the entry_backend behind it. */
const gr_backend_ops gr_backend_entry_kernel_ops = {
    GR_ENTRY_KERNEL_BACKEND_NAME,
    entry_kernel_ops_init,
    entry_ops_step,
    entry_ops_fini,
};
