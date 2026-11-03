/* Portable JSON assembly for the runtime state report.
 *
 * WHY THIS IS ITS OWN TRANSLATION UNIT
 *   The document is a pure function of a gr_outcome plus a few build strings, so
 *   it lives here with no VitaSDK, SceUID, file-I/O or psp2 dependency at all.
 *   src/app/vita_main.c keeps the file I/O and the SDK calls; the host test links
 *   this exact formatter, so the document that ships and the document the fixture
 *   validates are produced by the same code -- there is no test-only formatter.
 *
 * OUTPUT CONTRACT
 *   gr_state_json_format() writes a complete, NUL-terminated document or nothing.
 *   It returns the number of bytes written (excluding the terminating NUL) only
 *   when the WHOLE document fits in `cap`; otherwise it returns 0 after clearing
 *   buf[0].  A truncated document is never published as a success, so the
 *   required capacity is exactly `used + 1`: a buffer of `used` bytes is refused
 *   and a buffer of `used + 1` succeeds with byte-identical text.
 *
 * COMPACT DOCUMENT
 *   The JSON is emitted without any non-semantic whitespace: indentation and
 *   spaces are gone, while the schema (every key, every value, the nesting and
 *   the field order) is unchanged.  That is what lets the worst legal report fit
 *   the bounded buffer without widening it or dropping a field.
 *
 * STRING SAFETY
 *   Every string that reaches the document is escaped ('"' -> \", '\\' -> \\,
 *   every byte below 0x20 -> \u00XX), so an unusual or hostile build/reason
 *   string can never produce invalid JSON.  Escaping never truncates: if the
 *   escaped document no longer fits, the whole document is refused.
 *
 * SCHEMA
 *   Every unknown guest value is printed as null according to the real
 *   have/knownness masks (a zeroed host slot is never printed as a guest-known
 *   0).  The v2 seam has no legacy uint32 return buffer, so its records carry
 *   "rbuf": 0 with ret_b/ret_a/chg as null, while the v1 seam reports its real
 *   buffer comparison ("rbuf": 1).  "commit" is the explicit receipt that a
 *   record's registry creation and register writes actually happened.
 */
#ifndef MHXX_STATE_JSON_H
#define MHXX_STATE_JSON_H

#include "runtime_run.h"

#include <stddef.h>

/* Bounded report: the whole document must stay far below 64 KiB (the record is
 * not a place to dump 117,081 BSS words or the knownness bitmap). */
#define GR_STATE_JSON_MAX 6144

/* The non-outcome inputs the document reports: the build identity baked into the
 * binary and the log's own availability.  Passing them in keeps this translation
 * unit free of the build defines and of any SDK type. */
typedef struct {
    const char *source_sha256; /* build source digest, or NULL / "" */
    const char *cc_version;    /* compiler identity, or NULL / "" */
    int log_available;
    int log_write_errors;
} gr_state_json_build;

/* Formats the complete document into `buf`.  Returns the byte count written
 * (without the NUL) on success, or 0 when the document does not fit, the output
 * buffer is unusable, or the outcome is NULL -- in which case buf[0] is cleared
 * and no partial document is left behind. */size_t gr_state_json_format(char *buf, size_t cap, const gr_outcome *outcome,
                            const gr_state_json_build *build);

#endif /* MHXX_STATE_JSON_H */
