/* Vita target adapters for the two portable seams.
 *
 *   * asset access: sceIo, driven through the portable gr_read_exact() so the
 *     exact-length + EOF-probe logic is the same code the host test exercises.
 *   * logging: a gr_log_io table backed by sceIo, consumed by gr_log_file.
 *
 * Nothing here runs on the host.  No decryption, no keys, no asset copying: the
 * runtime only ever opens files the user placed in ux0:data/mhxx/ themselves.
 */
#ifndef MHXX_VITA_IO_H
#define MHXX_VITA_IO_H

#include "asset_io.h"
#include "log_file.h"
#include "runtime.h"

/* gr_log_io implemented with sceIoOpen/sceIoWrite/sceIoClose.  It also creates
 * ux0:data/mhxx first, because the log path lives inside it. */
gr_log_io gr_vita_log_io(void);

/* Populates a sceIo-backed asset source. */
gr_status gr_vita_asset_source_init(gr_asset_source *source);

#endif /* MHXX_VITA_IO_H */
