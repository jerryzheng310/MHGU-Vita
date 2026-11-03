/* Asset access seam.
 *
 * The loader never calls fopen/sceIo directly: it drives this small interface.
 * That keeps the load/validate/error logic fully portable (so it can be unit
 * tested on the host with injected short reads) while the Vita target supplies
 * a sceIo-backed implementation in vita_io.c.
 *
 * Contract:
 *   probe     -> GR_OK and *size on success; never writes *size on failure.
 *   read_full -> must attempt to read exactly len bytes and report how many it
 *                actually got in *got; a short read is a real failure, not a
 *                truncated success (partial-read loop lives in the target impl).
 */
#ifndef MHXX_ASSET_IO_H
#define MHXX_ASSET_IO_H

#include "runtime.h"

#include <stdint.h>

typedef struct gr_asset_source {
    void *ctx;
    gr_status (*probe)(void *ctx, const char *path, uint32_t *size);
    gr_status (*read_full)(void *ctx, const char *path, uint8_t *dst, uint32_t len, uint32_t *got);
} gr_asset_source;

#endif /* MHXX_ASSET_IO_H */
