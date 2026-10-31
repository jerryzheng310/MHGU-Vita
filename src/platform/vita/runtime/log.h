/* Logging seam.
 *
 * The runtime writes machine-checkable lines through this interface and never
 * calls printf/fopen itself, so a host test can capture exactly the same lines
 * the Vita build writes to ux0:data/mhxx/runtime.log.
 *
 * A NULL gr_log, or one with fn == NULL, is a valid "no sink" logger: logging
 * must never be able to fail the run on its own.
 */
#ifndef MHXX_LOG_H
#define MHXX_LOG_H

#include <stddef.h>

#define GR_LOG_LINE_MAX 192

typedef void (*gr_log_fn)(void *ctx, const char *line);

typedef struct {
    gr_log_fn fn;
    void *ctx;
} gr_log;

/* Formats one line (never more than GR_LOG_LINE_MAX incl. NUL) and hands it to
 * the sink without the trailing newline. Truncation is explicit, not silent. */
void gr_log_emit(const gr_log *log, const char *fmt, ...);

#endif /* MHXX_LOG_H */
