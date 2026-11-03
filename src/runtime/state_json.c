/* Portable runtime state report (see state_json.h for the contract).
 *
 * This file has NO VitaSDK / psp2 / SceUID / file-I/O dependency: it only turns a
 * gr_outcome into text.  src/app/vita_main.c keeps the SDK file write and calls
 * the same gr_state_json_format(); the host fixture links this same object, so
 * the shipped document and the validated document cannot drift apart.
 *
 * COMPACT BY CONSTRUCTION: no non-semantic whitespace is emitted.  The schema
 * (keys, values, nesting, order) is untouched; the bytes that used to be
 * indentation are gone, which is what keeps the worst legal report inside the
 * bounded buffer without widening it or dropping a field.
 */
#include "state_json.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "runtime.h"

#define JSON_HEX "0123456789abcdef"

/* Appends formatted text.  Returns 1 on success and 0 on failure: every caller
 * folds the result with `ok &= ...`, so the aggregate is a sticky AND and a 0
 * return has to mean "failed" (a 0-means-success helper would clear `ok` on
 * every successful append and drop the whole document). */
static int json_append(char *buf, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list args;
    int written;

    if (*used >= cap) {
        return 0;
    }
    va_start(args, fmt);
    written = vsnprintf(buf + *used, cap - *used, fmt, args);
    va_end(args);
    if (written < 0 || (size_t)written >= cap - *used) {
        return 0;
    }
    *used += (size_t)written;
    return 1;
}

/* Appends `text` as a JSON string body; the surrounding quotes are the caller's.
 * '"' and '\\' are escaped and every byte below 0x20 becomes \u00XX, so a
 * hostile or unusual build/reason string can never produce invalid JSON.  It
 * never truncates: on a full buffer it fails (0) and the caller refuses the
 * whole document instead of publishing escaped-but-cut text.  Returns 1 on
 * success, matching json_append(). */
static int json_append_escaped(char *buf, size_t cap, size_t *used, const char *text)
{
    size_t i;
    unsigned char c;

    if (text == NULL) {
        return 0;
    }
    for (i = 0u; text[i] != '\0'; ++i) {
        c = (unsigned char)text[i];
        if (c == '"' || c == '\\') {
            if (*used + 2u >= cap) {
                return 0;
            }
            buf[(*used)++] = '\\';
            buf[(*used)++] = (char)c;
        } else if (c < 0x20u) {
            if (*used + 6u >= cap) {
                return 0;
            }
            buf[(*used)++] = '\\';
            buf[(*used)++] = 'u';
            buf[(*used)++] = '0';
            buf[(*used)++] = '0';
            buf[(*used)++] = JSON_HEX[(c >> 4) & 0xFu];
            buf[(*used)++] = JSON_HEX[c & 0xFu];
        } else {
            if (*used + 1u >= cap) {
                return 0;
            }
            buf[(*used)++] = (char)c;
        }
    }
    buf[*used] = '\0';
    return 1;
}

/* Registers are printed as numbers only when the guest knownness mask says the
 * value was established by recompiled guest semantics; otherwise "null".  A
 * zeroed host slot is not a guest-known zero and must never be printed as 0. */
static int json_append_register(char *buf, size_t cap, size_t *used,
                                const gr_outcome *outcome, const char *name, unsigned index,
                                int last)
{
    const char *sep = (last != 0) ? "" : ",";

    if ((outcome->guest_r_known_mask >> index) & 1u) {
        return json_append(buf, cap, used, "\"%s\":%lu%s", name,
                           (unsigned long)outcome->guest_r[index], sep);
    }
    return json_append(buf, cap, used, "\"%s\":null%s", name, sep);
}

static int json_append_flag(char *buf, size_t cap, size_t *used, const gr_outcome *outcome,
                            const char *name, uint8_t mask, uint32_t value, int last)
{
    const char *sep = (last != 0) ? "" : ",";

    if ((outcome->guest_cpsr_known & mask) != 0u) {
        return json_append(buf, cap, used, "\"%s\":%u%s", name,
                           (unsigned int)((value & mask) ? 1u : 0u), sep);
    }
    return json_append(buf, cap, used, "\"%s\":null%s", name, sep);
}

size_t gr_state_json_format(char *buf, size_t cap, const gr_outcome *outcome,
                            const gr_state_json_build *build)
{
    const char *source_sha;
    const char *cc_version;
    int log_available;
    int log_errors;
    size_t used = 0u;
    size_t i;
    int ok = 1;

    if (buf == NULL || cap == 0u) {
        return 0u;
    }
    if (outcome == NULL) {
        buf[0] = '\0';
        return 0u;
    }
    buf[0] = '\0';
    source_sha = (build != NULL && build->source_sha256 != NULL) ? build->source_sha256 : "";
    cc_version = (build != NULL && build->cc_version != NULL) ? build->cc_version : "";
    log_available = (build != NULL) ? build->log_available : 0;
    log_errors = (build != NULL) ? build->log_write_errors : -1;

    ok &= json_append(buf, cap, &used, "{\"title_id\":\"");
    ok &= json_append_escaped(buf, cap, &used, GR_TITLE_ID);
    ok &= json_append(buf, cap, &used, "\",\"kind\":\"runtime-entry-kernel-svc-arbiter\"");
    ok &= json_append(buf, cap, &used, ",\"state\":\"");
    ok &= json_append_escaped(buf, cap, &used, gr_state_name(outcome->state));
    ok &= json_append(buf, cap, &used, "\",\"status\":\"");
    ok &= json_append_escaped(buf, cap, &used, gr_status_name(outcome->status));
    ok &= json_append(buf, cap, &used, "\",\"backend\":\"");
    ok &= json_append_escaped(buf, cap, &used,
                              (outcome->backend_name[0] != '\0') ? outcome->backend_name
                                                                 : "null-unsupported");
    ok &= json_append(buf, cap, &used, "\",\"backend_available\":%d",
                      outcome->backend_available);
    ok &= json_append(buf, cap, &used, ",\"attempted_execution\":%d",
                      outcome->attempted_execution);
    ok &= json_append(buf, cap, &used, ",\"instructions_executed\":%lu",
                      (unsigned long)outcome->instructions_executed);
    ok &= json_append(buf, cap, &used, ",\"guest_semantic_steps\":%lu",
                      (unsigned long)outcome->guest_semantic_steps);
    ok &= json_append(buf, cap, &used, ",\"guest_memory_writes\":%lu",
                      (unsigned long)outcome->guest_memory_writes);
    ok &= json_append(buf, cap, &used, ",\"entry_mode\":%u", (unsigned int)outcome->entry_mode);
    ok &= json_append(buf, cap, &used, ",\"code_len\":%lu", (unsigned long)outcome->code_len);
    ok &= json_append(buf, cap, &used, ",\"exheader_len\":%lu",
                      (unsigned long)outcome->exheader_len);
    ok &= json_append(buf, cap, &used, ",\"crs_len\":%lu", (unsigned long)outcome->crs_len);
    ok &= json_append(buf, cap, &used, ",\"code_sha256\":\"");
    ok &= json_append_escaped(buf, cap, &used, outcome->code_sha256);
    ok &= json_append(buf, cap, &used, "\",\"exheader_sha256\":\"");
    ok &= json_append_escaped(buf, cap, &used, outcome->exheader_sha256);
    ok &= json_append(buf, cap, &used, "\",\"crs_sha256\":\"");
    ok &= json_append_escaped(buf, cap, &used, outcome->crs_sha256);
    ok &= json_append(buf, cap, &used, "\",\"code_hash_verified\":%d",
                      outcome->code_hash_verified);
    ok &= json_append(buf, cap, &used, ",\"exheader_hash_verified\":%d",
                      outcome->exheader_hash_verified);
    ok &= json_append(buf, cap, &used, ",\"crs_hash_verified\":%d",
                      outcome->crs_hash_verified);
    ok &= json_append(buf, cap, &used, ",\"mapped_regions\":%lu",
                      (unsigned long)outcome->mapped_regions);
    ok &= json_append(buf, cap, &used, ",\"code_word0_valid\":%d", outcome->code_word0_valid);
    ok &= json_append(buf, cap, &used, ",\"code_word0\":%lu",
                      (unsigned long)outcome->code_word0);
    ok &= json_append(buf, cap, &used, ",\"config_memory_probe\":\"");
    ok &= json_append_escaped(buf, cap, &used,
                              gr_status_name(outcome->config_memory_probe_status));

    /* Guest CPU view.  Unknown values are null, never 0. */
    ok &= json_append(buf, cap, &used, "\",\"guest\":{\"state_known\":%d",
                      outcome->guest_state_known);
    if (outcome->guest_state_known) {
        ok &= json_append(buf, cap, &used, ",\"pc\":%lu", (unsigned long)outcome->guest_pc);
        ok &= json_append(buf, cap, &used, ",\"arm_state\":\"%s\"",
                          outcome->guest_arm_state ? "ARM" : "THUMB_UNSUPPORTED");
    } else {
        ok &= json_append(buf, cap, &used, ",\"pc\":null,\"arm_state\":null");
    }
    ok &= json_append(buf, cap, &used, ",\"register_known_mask\":%lu,\"registers\":{",
                      (unsigned long)outcome->guest_r_known_mask);
    ok &= json_append_register(buf, cap, &used, outcome, "r0", 0u, 0);
    ok &= json_append_register(buf, cap, &used, outcome, "r1", 1u, 0);
    ok &= json_append_register(buf, cap, &used, outcome, "r2", 2u, 0);
    ok &= json_append_register(buf, cap, &used, outcome, "r3", 3u, 0);
    ok &= json_append_register(buf, cap, &used, outcome, "sp", 13u, 0);
    ok &= json_append_register(buf, cap, &used, outcome, "lr", 14u, 1);
    ok &= json_append(buf, cap, &used, "},\"nzcv_known_mask\":%u,\"nzcv\":{",
                      (unsigned int)outcome->guest_cpsr_known);
    ok &= json_append_flag(buf, cap, &used, outcome, "N", 0x8u, outcome->guest_cpsr_nzcv, 0);
    ok &= json_append_flag(buf, cap, &used, outcome, "Z", 0x4u, outcome->guest_cpsr_nzcv, 0);
    ok &= json_append_flag(buf, cap, &used, outcome, "C", 0x2u, outcome->guest_cpsr_nzcv, 0);
    ok &= json_append_flag(buf, cap, &used, outcome, "V", 0x1u, outcome->guest_cpsr_nzcv, 1);

    /* `}` closes nzcv and the second `}` closes the guest object: bss is a ROOT
     * field of the document, exactly as the schema says. */
    ok &= json_append(buf, cap, &used, "}},\"bss\":{\"bytes\":%lu",
                      (unsigned long)outcome->bss_bytes);
    ok &= json_append(buf, cap, &used, ",\"words_total\":%lu",
                      (unsigned long)outcome->bss_words_total);
    ok &= json_append(buf, cap, &used, ",\"words_known\":%lu",
                      (unsigned long)outcome->bss_words_known);
    ok &= json_append(buf, cap, &used, ",\"complete\":%d}", outcome->guest_bss_complete);

    /* Bounded witness: at most 8 BSS words, each number or null by knownness. */
    ok &= json_append(buf, cap, &used,
                      ",\"bss_witness\":{\"count\":%lu,\"known_mask\":%u,\"words\":[",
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
            ok &= json_append(buf, cap, &used, "%s%lu", i == 0u ? "" : ",",
                              (unsigned long)outcome->bss_witness_words[i]);
        } else {
            ok &= json_append(buf, cap, &used, "%snull", i == 0u ? "" : ",");
        }
    }
    ok &= json_append(buf, cap, &used, "]}");

    /* Bounded stack witness: at most eight top-of-stack words. */
    ok &= json_append(buf, cap, &used, ",\"stack\":{\"policy\":\"");
    ok &= json_append_escaped(buf, cap, &used, outcome->stack_policy);
    ok &= json_append(buf, cap, &used, "\",\"va\":%lu", (unsigned long)outcome->stack_va);
    ok &= json_append(buf, cap, &used, ",\"bytes\":%lu", (unsigned long)outcome->stack_bytes);
    ok &= json_append(buf, cap, &used, ",\"words_total\":%lu",
                      (unsigned long)outcome->stack_words_total);
    ok &= json_append(buf, cap, &used, ",\"words_known\":%lu",
                      (unsigned long)outcome->stack_words_known);
    ok &= json_append(buf, cap, &used, ",\"witness_count\":%lu,\"witness\":[",
                      (unsigned long)outcome->stack_witness_count);
    for (i = 0u; i < outcome->stack_witness_count && i < 8u; ++i) {
        if (outcome->stack_witness_known[i]) {
            ok &= json_append(buf, cap, &used, "%s%lu", i == 0u ? "" : ",",
                              (unsigned long)outcome->stack_witness_words[i]);
        } else {
            ok &= json_append(buf, cap, &used, "%snull", i == 0u ? "" : ",");
        }
    }
    ok &= json_append(buf, cap, &used, "]}");

    /* Bounded witness of the ctor BSS rewrites, read back. */
    ok &= json_append(buf, cap, &used, ",\"bss_stores\":{\"count\":%lu,\"words\":[",
                      (unsigned long)outcome->bss_store_count);
    for (i = 0u; i < outcome->bss_store_count && i < 8u; ++i) {
        if (outcome->bss_store_known[i]) {
            ok &= json_append(buf, cap, &used, "%s{\"va\":%lu,\"value\":%lu}",
                              i == 0u ? "" : ",", (unsigned long)outcome->bss_store_va[i],
                              (unsigned long)outcome->bss_store_value[i]);
        } else {
            ok &= json_append(buf, cap, &used, "%s{\"va\":%lu,\"value\":null}",
                              i == 0u ? "" : ",", (unsigned long)outcome->bss_store_va[i]);
        }
    }
    ok &= json_append(buf, cap, &used, "]}");

    /* Data word observed by the LDR on the prefix path.  Reported only when
     * valid; value is never fabricated from an unobserved read. */
    ok &= json_append(buf, cap, &used, ",\"data_word\":{\"valid\":%u",
                      (unsigned int)outcome->data_word_valid);
    if (outcome->data_word_valid) {
        ok &= json_append(buf, cap, &used, ",\"va\":%lu,\"value\":%lu}",
                          (unsigned long)outcome->data_word_va,
                          (unsigned long)outcome->data_word_value);
    } else {
        ok &= json_append(buf, cap, &used, ",\"va\":null,\"value\":null}");
    }

    /* Bounded SVC witness: at most 8 records.  "cpu" is the per-field CPU
     * snapshot comparison across the seam call and "commit" is the explicit
     * receipt that the answer's registry+register writes really happened.  The
     * legacy uint32 return buffer exists only on the v1 (ctx-less) seam: there
     * "rbuf" is 1 and ret_b/ret_a/chg are its real observations; on the v2 seam
     * "rbuf" is 0 and those three are null (not applicable), never a constant
     * canary presented as evidence. */
    ok &= json_append(buf, cap, &used, ",\"svc\":{\"attempts\":%lu,\"count\":%u,\"records\":[",
                      (unsigned long)outcome->svc_attempts,
                      (unsigned int)outcome->svc_record_count);
    for (i = 0u; i < (uint32_t)outcome->svc_record_count && i < GR_ENTRY_SVC_WITNESS; ++i) {
        const gr_entry_svc_record *rec = &outcome->svc_records[i];
        unsigned ri;

        ok &= json_append(buf, cap, &used,
                          "%s{\"svc\":%lu,\"pc\":%lu,\"r_known\":%lu,\"r\":[",
                          i == 0u ? "" : ",", (unsigned long)rec->svc_number,
                          (unsigned long)rec->pc, (unsigned long)rec->r_known_mask);
        for (ri = 0u; ri < 4u; ++ri) {
            if ((rec->r_known_mask >> ri) & 1u) {
                ok &= json_append(buf, cap, &used, "%s%lu", ri == 0u ? "" : ",",
                                  (unsigned long)rec->r[ri]);
            } else {
                ok &= json_append(buf, cap, &used, "%snull", ri == 0u ? "" : ",");
            }
        }
        ok &= json_append(buf, cap, &used, "],\"r_after\":[");
        for (ri = 0u; ri < 4u; ++ri) {
            if ((rec->r_known_mask_after >> ri) & 1u) {
                ok &= json_append(buf, cap, &used, "%s%lu", ri == 0u ? "" : ",",
                                  (unsigned long)rec->r_after[ri]);
            } else {
                ok &= json_append(buf, cap, &used, "%snull", ri == 0u ? "" : ",");
            }
        }
        ok &= json_append(buf, cap, &used,
                          "],\"known_after\":%lu,\"out_v\":%lu,\"out_w\":%lu,\"handle\":",
                          (unsigned long)rec->r_known_mask_after,
                          (unsigned long)rec->out_value_mask,
                          (unsigned long)rec->out_write_mask);
        /* `handle` is printed as a NUMBER only when this record really published one
         * (handle_present).  A record that never had a handle -- SVC #0x02 publishes
         * no object -- is NOT APPLICABLE and is reported as null, exactly like the
         * other N/A fields above, instead of a fabricated 0 handle.  Key, key order
         * and the compact form are unchanged. */
        if (rec->handle_present != 0u) {
            ok &= json_append(buf, cap, &used, "%lu", (unsigned long)rec->handle);
        } else {
            ok &= json_append(buf, cap, &used, "null");
        }
        ok &= json_append(buf, cap, &used,
                          ",\"klive\":%lu,\"kcreated\":%lu,\"kclosed\":%lu,"
                          "\"hle\":%lu,\"commit\":%u,\"rbuf\":%u",
                          (unsigned long)rec->kernel_live,
                          (unsigned long)rec->kernel_created,
                          (unsigned long)rec->kernel_closed,
                          (unsigned long)rec->hle_result,
                          (unsigned int)rec->committed,
                          (unsigned int)rec->ret_buffer_present);
        if (rec->ret_buffer_present != 0u) {
            ok &= json_append(buf, cap, &used,
                              ",\"ret_b\":%lu,\"ret_a\":%lu,\"chg\":%u,\"cpu\":%u}",
                              (unsigned long)rec->ret_before, (unsigned long)rec->ret_after,
                              (unsigned int)rec->ret_buffer_changed,
                              (unsigned int)rec->cpu_unchanged);
        } else {
            ok &= json_append(buf, cap, &used,
                              ",\"ret_b\":null,\"ret_a\":null,\"chg\":null,\"cpu\":%u}",
                              (unsigned int)rec->cpu_unchanged);
        }
    }
    ok &= json_append(buf, cap, &used, "]}");

    /* Typed kernel object registry as the backend reported it (all zero when the
     * platform-prefix profile was used).  last_handle_live is a real lookup. */
    ok &= json_append(buf, cap, &used, ",\"kernel\":{\"profile\":%u",
                      (unsigned int)outcome->kernel_profile);
    ok &= json_append(buf, cap, &used, ",\"capacity\":%lu",
                      (unsigned long)outcome->kernel_capacity);
    ok &= json_append(buf, cap, &used, ",\"live\":%lu", (unsigned long)outcome->kernel_live);
    ok &= json_append(buf, cap, &used, ",\"created\":%lu",
                      (unsigned long)outcome->kernel_created);
    ok &= json_append(buf, cap, &used, ",\"closed\":%lu",
                      (unsigned long)outcome->kernel_closed);
    if (outcome->kernel_last_handle != 0u) {
        ok &= json_append(buf, cap, &used,
                          ",\"last_handle\":%lu,\"last_handle_live\":%u,\"last_kind\":%lu}",
                          (unsigned long)outcome->kernel_last_handle,
                          (unsigned int)outcome->kernel_last_handle_live,
                          (unsigned long)outcome->kernel_last_kind);
    } else {
        ok &= json_append(buf, cap, &used,
                          ",\"last_handle\":null,\"last_handle_live\":%u,\"last_kind\":null}",
                          (unsigned int)outcome->kernel_last_handle_live);
    }
    ok &= json_append(buf, cap, &used, ",\"log_available\":%d", log_available);
    ok &= json_append(buf, cap, &used, ",\"log_write_errors\":%d", log_errors);
    ok &= json_append(buf, cap, &used, ",\"reason\":\"");
    ok &= json_append_escaped(buf, cap, &used, outcome->reason);
    ok &= json_append(buf, cap, &used, "\",\"source_sha256\":\"");
    ok &= json_append_escaped(buf, cap, &used, source_sha);
    ok &= json_append(buf, cap, &used, "\",\"cc_version\":\"");
    ok &= json_append_escaped(buf, cap, &used, cc_version);
    ok &= json_append(buf, cap, &used, "\"}\n");

    /* A partial document is never published: either the whole thing fits with its
     * NUL, or the caller gets 0 and an empty buffer. */
    if (!ok || used + 1u > cap) {
        buf[0] = '\0';
        return 0u;
    }
    return used;
}
