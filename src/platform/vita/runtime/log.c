#include "log.h"

#include <stdarg.h>
#include <stdio.h>

void gr_log_emit(const gr_log *log, const char *fmt, ...)
{
    char line[GR_LOG_LINE_MAX];
    va_list args;
    int written;

    if (log == NULL || log->fn == NULL || fmt == NULL) {
        return;
    }
    va_start(args, fmt);
    written = vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    if (written < 0) {
        /* Formatting failed: say so on the same channel rather than dropping. */
        log->fn(log->ctx, "log: format failure");
        return;
    }
    /* vsnprintf truncated to the buffer; the line is still emitted as-is. */
    log->fn(log->ctx, line);
}
