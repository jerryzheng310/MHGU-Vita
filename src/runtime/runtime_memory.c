/* Runtime memory/resource TU: the session-owned guest segments.
 *
 * Moved verbatim out of runtime_run.c by the CODE size gate.  Both functions keep
 * their original bodies, order, log text and failure paths; only the file-static
 * linkage became private cross-TU linkage under distinct gr_session_* names, and
 * the three host poison constants came along because this is their only user.
 */
#include "runtime_memory.h"

#include "backend_entry.h"
#include "guest_layout.h"
#include "guest_map.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Host-side poison for BSS backing.  It is deliberately NOT zero: zero is what
 * the original STRLO loop has to produce, so a poison byte proves the fill was
 * performed by the guest path rather than pre-seeded. */
#define GR_BSS_POISON 0xA5u
/* Host poison for stack storage.  Deliberately different from the BSS poison so
 * a witness can tell which owned buffer a byte came from; it is host storage
 * canary, never claimed as guest-known. */
#define GR_STACK_POISON 0x5Au
/* Host poison for the session-owned TLS backing.  A third, distinct canary: the
 * TLS slot is explicitly guest-UNKNOWN, so a witness can tell the three owned
 * buffers apart without any of them being claimed as guest data. */
#define GR_TLS_POISON 0xC7u

/* Copy of the file-static helper runtime_run.c already owns: identical body, so a
 * reason string set here is byte-identical to the same call made in the old TU.
 * static here too -- no second symbol crosses the linker. */
static void set_reason(gr_outcome *outcome, const char *text)
{
    if (outcome == NULL || text == NULL) {
        return;
    }
    (void)snprintf(outcome->reason, sizeof(outcome->reason), "%s", text);
}

/* Release the owned segment buffers.  Called from gr_session_close() so every
 * failure path (including a partial load) has exactly one cleanup. */
void gr_session_release_segments(gr_session *session)
{
    free(session->data_copy);
    session->data_copy = NULL;
    session->data_copy_len = 0u;
    free(session->bss);
    session->bss = NULL;
    free(session->bss_known);
    session->bss_known = NULL;
    free(session->bss_epoch);
    session->bss_epoch = NULL;
    session->bss_epoch_profile = 0u;
    session->bss_len = 0u;
    free(session->stack);
    session->stack = NULL;
    free(session->stack_known);
    session->stack_known = NULL;
    free(session->stack_epoch);
    session->stack_epoch = NULL;
    session->stack_len = 0u;
    session->stack_profile = GR_STACK_PROFILE_NONE;
    /* The TLS backing belongs to THIS session: released exactly once here, so a
     * closed session leaves no dangling pointer and another session's buffer at the
     * same guest VA is untouched. */
    free(session->tls);
    session->tls = NULL;
    free(session->tls_known);
    session->tls_known = NULL;
    /* The per-byte mask and the per-word write identity belong to the same
     * explicit startup profile: released here, so a closed session leaves no
     * dangling byte mask or epoch array behind and the next run starts from
     * "nothing written, no byte known". */
    free(session->tls_byte_known);
    session->tls_byte_known = NULL;
    free(session->tls_epoch);
    session->tls_epoch = NULL;
    session->tls_byte_profile = 0u;
    /* The kernel-knownness mask is the second, separate mask of the SAME session-owned
     * TLS slot: released exactly once here, AFTER gr_session_close() already ended the
     * service lifetime and finalised the reply ledger, so no context can outlive the
     * mask or the ledger it was published with, and a closed session keeps no service
     * state at all.  The flags go with the pointers, so a repeated close is a no-op. */
    free(session->tls_kernel_known);
    session->tls_kernel_known = NULL;
    session->services_ready = 0u;
    session->services_profile = 0u;
    session->tls_len = 0u;
    session->tls_profile = GR_TLS_PROFILE_NONE;
    session->layout_ready = 0;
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
gr_status gr_session_map_segments(gr_session *session, gr_outcome *outcome, const gr_log *log)
{
    const gr_code_layout *layout = &session->layout;
    gr_region_attrs text_attrs;
    gr_region_attrs ro_attrs;
    gr_region_attrs data_attrs;
    gr_region_attrs bss_attrs;
    gr_region_attrs stack_attrs;
    gr_region_attrs tls_attrs;
    gr_status status;

    if (layout->bss_bytes == 0u || layout->bss_words == 0u) {
        set_reason(outcome, "bss byte count is zero");
        return GR_E_MAP_INVALID;
    }
    session->data_copy = (uint8_t *)malloc(layout->data_bytes);
    session->bss = (uint8_t *)malloc(layout->bss_bytes);
    session->bss_known = (uint8_t *)calloc(layout->bss_words, 1u);
    /* Explicit continuous-startup profile only: one write-identity word per BSS
     * word, calloc'd so every entry starts at 0 = "no write yet".  This is
     * METADATA, not BSS content: it never claims a guest-known zero.  A failure
     * here is an allocation failure and is unwound by gr_session_close() (backend
     * fini first -- nothing is active during open -- then release_segments frees
     * every buffer, this one included). */
    if (session->bss_epoch_profile != 0u) {
        session->bss_epoch = (uint32_t *)calloc(layout->bss_words, sizeof(uint32_t));
    }
    if (session->data_copy == NULL || session->bss == NULL || session->bss_known == NULL ||
        (session->bss_epoch_profile != 0u && session->bss_epoch == NULL)) {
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
        if (session->bss_epoch != NULL) {
            /* SAME region, same backing, same knownness grid -- plus the real
             * per-word write identity array this profile owns and outlives the map.
             */
            status = gr_map_add_ex_epoch(&session->map, "bss", GR_REGION_BSS, layout->bss_va,
                                         layout->bss_bytes, session->bss, &bss_attrs,
                                         session->bss_epoch);
        } else {
            status = gr_map_add_ex(&session->map, "bss", GR_REGION_BSS, layout->bss_va,
                                   layout->bss_bytes, session->bss, &bss_attrs);
        }
    }
    /* Explicit main-stack profile.  The declared size comes from exheader +0x1C
     * and is validated here (non-zero, page aligned, word aligned, no underflow
     * below the modelled heap base, no overlap with any mapped/declared range).
     * The storage is host poison and every knownness granule starts unknown; no
     * byte of the stack is pre-claimed as a guest-known zero. */
    if (status == GR_OK && session->stack_profile == GR_STACK_PROFILE_CTR_MAIN) {
        uint32_t size = layout->stack_bytes;
        uint32_t top = GR_ENTRY_CTOR_STACK_TOP;
        uint32_t stack_va;

        if (size == 0u) {
            set_reason(outcome, "stack profile requested but exheader declares no stack size");
            return GR_E_MAP_INVALID;
        }
        if ((size & (GR_LAYOUT_PAGE - 1u)) != 0u || (size & 3u) != 0u) {
            set_reason(outcome, "declared stack size is not page/word aligned");
            return GR_E_MAP_INVALID;
        }
        if ((uint64_t)size > (uint64_t)top - (uint64_t)GR_ENTRY_CTOR_STACK_HEAP_BASE) {
            set_reason(outcome, "declared stack would underflow the modelled heap region");
            return GR_E_MAP_INVALID;
        }
        stack_va = top - size;
        session->stack = (uint8_t *)malloc(size);
        session->stack_known = (uint8_t *)calloc(size / 4u, 1u);
        /* 4 bytes of write-identity per stack word: 64 KiB for the 64 KiB
         * profile.  Only the stack carries this; BSS deliberately does not. */
        session->stack_epoch = (uint32_t *)calloc(size / 4u, sizeof(uint32_t));
        if (session->stack == NULL || session->stack_known == NULL ||
            session->stack_epoch == NULL) {
            gr_log_emit(log, "runtime: stack allocation failed");
            set_reason(outcome, "guest stack allocation failed");
            return GR_E_OUT_OF_MEMORY;
        }
        memset(session->stack, GR_STACK_POISON, size);
        session->stack_len = size;
        memset(&stack_attrs, 0, sizeof(stack_attrs));
        stack_attrs.whost = session->stack;
        stack_attrs.known = session->stack_known;
        stack_attrs.granule = 4u;
        status = gr_map_add_ex_epoch(&session->map, GR_ENTRY_CTOR_STACK_NAME, GR_REGION_STACK,
                                     stack_va, size, session->stack, &stack_attrs,
                                     session->stack_epoch);
        if (status == GR_OK) {
            gr_log_emit(log,
                        "runtime: stack profile %s mapped [0x%08lx,0x%08lx) %lu bytes, "
                        "poisoned, known=0",
                        GR_ENTRY_CTOR_STACK_NAME, (unsigned long)stack_va,
                        (unsigned long)top, (unsigned long)size);
        }
    }
    /* CONFIG_MEMORY stays declared but unbacked and the shared-time page is not
     * registered at all; no unit_info bytes are invented.  The TLS slot is
     * declared-only by default (GR_TLS_PROFILE_NONE, exactly as before).  The
     * explicit CTR_MAIN profile replaces that SAME slot with a session-owned
     * 512-byte buffer: real read+write backing, host poison C7, every word
     * explicitly guest-UNKNOWN (a zeroed calloc array is NOT a known zero), no
     * execute permission modelled and no TLS content claimed as guest data. */
    if (status == GR_OK) {
        status = gr_map_add(&session->map, "config-memory", GR_REGION_CONFIG_MEMORY,
                            GR_CONFIG_MEMORY_VA, GR_CONFIG_MEMORY_LEN, NULL);
    }
    if (status == GR_OK && session->tls_profile == GR_TLS_PROFILE_CTR_MAIN) {
        session->tls = (uint8_t *)malloc(GR_TLS_SLOT_LEN);
        session->tls_known = (uint8_t *)calloc(GR_TLS_SLOT_LEN / 4u, 1u);
        if (session->tls_byte_profile != 0u) {
            /* Explicit continuous-startup byte granularity: one fine mask byte per
             * word (low four bits, calloc'd to "no byte known", which is NOT a
             * known zero) and one write-identity word per word (calloc'd to 0 =
             * "no write yet", metadata only). */
            session->tls_byte_known = (uint8_t *)calloc(GR_TLS_SLOT_LEN / 4u, 1u);
            session->tls_epoch = (uint32_t *)calloc(GR_TLS_SLOT_LEN / 4u, sizeof(uint32_t));
        }
        if (session->services_profile != 0u) {
            /* Services-on only: the KERNEL side of the same 128 words -- one cell per
             * granule, low four bits = that word's four bytes, calloc'd to zero.  The
             * SOURCE of those zero bits is "the kernel has claimed nothing yet", NOT a
             * guest-known zero: the guest grid above stays the guest's own mask, and a
             * cell is set only by gr_map_kernel_reply_commit() for the bytes a real
             * reply wrote.  Same 512-byte C7 poison, same fine mask, same epochs. */
            session->tls_kernel_known = (uint8_t *)calloc(GR_SESSION_TLS_KERNEL_CELLS, 1u);
        }
        if (session->tls == NULL || session->tls_known == NULL ||
            (session->tls_byte_profile != 0u &&
             (session->tls_byte_known == NULL || session->tls_epoch == NULL)) ||
            (session->services_profile != 0u && session->tls_kernel_known == NULL)) {
            gr_log_emit(log, "runtime: TLS backing allocation failed");
            set_reason(outcome, "guest TLS backing allocation failed");
            return GR_E_OUT_OF_MEMORY;
        }
        memset(session->tls, GR_TLS_POISON, GR_TLS_SLOT_LEN);
        session->tls_len = GR_TLS_SLOT_LEN;
        memset(&tls_attrs, 0, sizeof(tls_attrs));
        tls_attrs.whost = session->tls;
        tls_attrs.known = session->tls_known;
        tls_attrs.granule = 4u;
        if (session->services_profile != 0u) {
            /* SAME region, SAME backing, SAME fine mask and write identity -- plus the
             * kernel mask this session owns and outlives.  With services off, the two
             * registrations below are used and the region's kernel mask stays NULL,
             * byte for byte as before. */
            status = gr_map_add_ex_known_kernel(&session->map, "tls-slot0", GR_REGION_TLS,
                                                GR_TLS_SLOT_VA, GR_TLS_SLOT_LEN, session->tls,
                                                &tls_attrs, session->tls_epoch,
                                                session->tls_byte_known,
                                                session->tls_kernel_known);
        } else if (session->tls_byte_profile != 0u) {
            status = gr_map_add_ex_known_bytes(&session->map, "tls-slot0", GR_REGION_TLS,
                                              GR_TLS_SLOT_VA, GR_TLS_SLOT_LEN, session->tls,
                                              &tls_attrs, session->tls_epoch,
                                              session->tls_byte_known);
        } else {
            status = gr_map_add_ex(&session->map, "tls-slot0", GR_REGION_TLS, GR_TLS_SLOT_VA,
                                   GR_TLS_SLOT_LEN, session->tls, &tls_attrs);
        }
        if (status == GR_OK) {
            gr_log_emit(log,
                        "runtime: TLS profile mapped [0x%08lx,0x%08lx) %lu bytes, poisoned, "
                        "known=0, session-owned, byte-known=%s, kernel-mask=%s",
                        (unsigned long)GR_TLS_SLOT_VA,
                        (unsigned long)(GR_TLS_SLOT_VA + GR_TLS_SLOT_LEN),
                        (unsigned long)session->tls_len,
                        (session->tls_byte_profile != 0u) ? "yes" : "no",
                        (session->tls_kernel_known != NULL) ? "yes" : "no");
        }
    } else if (status == GR_OK) {
        status = gr_map_add(&session->map, "tls-slot0", GR_REGION_TLS, GR_TLS_SLOT_VA,
                            GR_TLS_SLOT_LEN, NULL);
    }
    return status;
}
