/* Exact-length reader with an EOF probe.
 *
 * Why this exists as a portable module: the length gate used to be decided only
 * from the size observed before opening the file.  A file that grows after the
 * stat (or a path that is swapped for the correct pinned prefix plus a trailer)
 * would then be read as "exactly expected bytes" and accepted.  The gate has to
 * be decided on the *same open file descriptor*: read exactly `len` bytes, then
 * try one more byte.
 *
 *   read one more byte -> 0  : EOF right after the expected size  => GR_OK
 *                      -> >0 : the file is longer than expected   => OVERLARGE
 *                      -> <0 : the read failed                    => IO error
 *
 * The byte source is injected so the exact logic that runs on the Vita (over
 * sceIo) is the same logic the host test drives, instead of a re-implemented
 * look-alike.  Nothing here knows about paths or files.
 */
#ifndef MHXX_ASSET_READ_H
#define MHXX_ASSET_READ_H

#include "runtime.h"

#include <stdint.h>

/* Marks the presence of this module for tests. */
#define GR_HAVE_READ_HELPER 1

/* Byte source. read() must return:
 *   > 0  number of bytes placed in dst (never more than len)
 *   = 0  end of input
 *   < 0  I/O error
 * It may return fewer bytes than requested at any time. */
typedef struct {
    void *ctx;
    int (*read)(void *ctx, uint8_t *dst, uint32_t len);
} gr_byte_reader;

/* Reads exactly len bytes and then proves EOF.
 *   GR_OK                : len bytes read and the next read saw EOF
 *   GR_E_ASSET_TRUNCATED : EOF before len bytes
 *   GR_E_ASSET_OVERLARGE : a further byte was readable after len bytes
 *   GR_E_ASSET_IO        : the source reported an error
 * *got (optional) always receives the number of bytes actually read. */
gr_status gr_read_exact(gr_byte_reader *reader, uint8_t *dst, uint32_t len, uint32_t *got);

/* Scripted byte source for tests: yields `remaining` bytes in chunks of at most
 * `chunk`, and fails with a negative return on the Nth call (error_at < 0 means
 * never).  Driving the real gr_read_exact this way covers short reads, exact
 * EOF, a one-byte trailer and negative errors without touching a filesystem. */
typedef struct {
    uint32_t chunk;      /* max bytes per read call, 0 means "no limit"  */
    uint32_t remaining;  /* bytes still available before EOF             */
    int error_at;        /* 0-based call index that returns -1, or <0    */
    int calls;           /* advanced by the source                       */
} gr_scripted_reader;

void gr_byte_reader_scripted(gr_byte_reader *reader, gr_scripted_reader *script);

#endif /* MHXX_ASSET_READ_H */
