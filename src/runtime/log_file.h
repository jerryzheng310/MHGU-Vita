/* Portable log-file sink with injected IO.
 *
 * Two bugs motivated this module:
 *   1. the "log is healthy" flag was derived from the context pointer instead of
 *      from the descriptor, so a run whose log file could never be opened still
 *      reported 0 write errors -- i.e. it claimed the log was fine;
 *   2. nothing distinguished "the guest did nothing" from "we could not report".
 *
 * Both are about honesty of reporting, so the sink tracks its own state and the
 * exit-code mapping is a separate, portable function (see runtime_run.h) that
 * refuses to hide a reporting failure behind a normal-looking run outcome.
 *
 * IO is injected so the exact device logic is exercised by the host test.
 */
#ifndef MHXX_LOG_FILE_H
#define MHXX_LOG_FILE_H

#include "runtime.h"

#include <stddef.h>

#define GR_HAVE_LOG_FILE 1

/* Underlying IO. Return conventions mirror the C library and sceIo:
 *   open  : >= 0 handle on success, < 0 on failure
 *   write : number of bytes written (== len on success), < 0 on failure
 *   close : 0 on success, != 0 on failure */
typedef struct {
    void *ctx;
    int (*open)(void *ctx, const char *path);
    int (*write)(void *ctx, int fd, const char *buf, unsigned len);
    int (*close)(void *ctx, int fd);
} gr_log_io;

/* Log file state.
 *   fd          < 0            => unavailable; write_errors is -1, never 0
 *   fd          >= 0           => open; write_errors counts real failures
 * write_errors is therefore distinguishable from a healthy zero. */
typedef struct {
    gr_log_io io;
    int fd;
    int write_errors;
} gr_log_file;

/* Opens the log.  On failure the sink is left unavailable (fd < 0,
 * write_errors = -1) and GR_E_LOG_UNAVAILABLE is returned. */
gr_status gr_log_file_open(gr_log_file *log, gr_log_io io, const char *path);

/* gr_log_fn-compatible sink; a no-op when the log is unavailable. */
void gr_log_file_line(void *ctx, const char *line);

/* Closes the log; a failing close is surfaced, not swallowed. */
gr_status gr_log_file_close(gr_log_file *log);

#endif /* MHXX_LOG_FILE_H */
