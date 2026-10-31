#include "log_file.h"

#include <stddef.h>
#include <string.h>

gr_status gr_log_file_open(gr_log_file *log, gr_log_io io, const char *path)
{
    int fd;

    if (log == NULL || path == NULL || io.open == NULL || io.write == NULL ||
        io.close == NULL) {
        return GR_E_INVALID_ARG;
    }
    log->io = io;
    log->fd = -1;
    /* Unavailable from the outset: "unknown", never "zero errors". */
    log->write_errors = -1;

    fd = io.open(io.ctx, path);
    if (fd < 0) {
        return GR_E_LOG_UNAVAILABLE;
    }
    log->fd = fd;
    log->write_errors = 0;
    return GR_OK;
}

void gr_log_file_line(void *ctx, const char *line)
{
    gr_log_file *log = (gr_log_file *)ctx;
    unsigned len;
    int written;

    if (log == NULL || line == NULL || log->fd < 0) {
        return; /* unavailable: nothing to write, state already says so */
    }
    len = (unsigned)strlen(line);
    if (len > 0u) {
        written = log->io.write(log->io.ctx, log->fd, line, len);
        if (written != (int)len) {
            /* Short or failed write: count it, never pretend it landed. */
            if (log->write_errors < 0) {
                log->write_errors = 0;
            }
            log->write_errors += 1;
            return;
        }
    }
    written = log->io.write(log->io.ctx, log->fd, "\n", 1u);
    if (written != 1) {
        if (log->write_errors < 0) {
            log->write_errors = 0;
        }
        log->write_errors += 1;
    }
}

gr_status gr_log_file_close(gr_log_file *log)
{
    int rc;

    if (log == NULL) {
        return GR_E_INVALID_ARG;
    }
    if (log->fd < 0) {
        return GR_E_LOG_UNAVAILABLE;
    }
    rc = log->io.close(log->io.ctx, log->fd);
    log->fd = -1;
    if (rc != 0) {
        if (log->write_errors < 0) {
            log->write_errors = 0;
        }
        log->write_errors += 1;
        return GR_E_LOG_UNAVAILABLE;
    }
    return GR_OK;
}
