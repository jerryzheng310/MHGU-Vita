// Virtual RomFS: the game's RomFS image, built in memory from the base folder's loose files.  Only the
// image's real tables live in memory; file data is read from the native file when the game reads that
// part of the image.  Overlays are not supported.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Builds the image from base_dir only.  A non-NULL overlay list or a non-zero count is refused (no merge).
bool romfs_open(const char *base_dir, const char *const *overlays, int noverlays);
uint64_t romfs_size(void);
// The explicit native status of one romfs_read call; a native failure keeps its raw sceIo value.
typedef enum RomfsIoStatus {
    ROMFS_IO_OK = 0,   // the whole requested range was read
    ROMFS_IO_RANGE,    // the range leaves the image
    ROMFS_IO_ERROR,    // a native sceIo call failed (native_error is its raw negative value)
    ROMFS_IO_SHORT,    // native EOF before the requested bytes (native_error is 0)
    ROMFS_IO_ALLOC,    // a native allocation failed
    ROMFS_IO_STATE     // the image is not open, or an invalid argument was passed
} RomfsIoStatus;
typedef struct RomfsIoResult {
    RomfsIoStatus status;
    int native_error;  // raw sceIo result for ROMFS_IO_ERROR, 0 otherwise
    uint64_t done;     // bytes really read before the result
} RomfsIoResult;
RomfsIoResult romfs_read(uint8_t *dst, uint64_t off, uint64_t size);
// The RomFS path (e.g. "nativeNX/arc/...") of the file holding image offset off, or NULL.
const char *romfs_file_at(uint64_t off);
// The native file behind a RomFS path ("nativeNX/movie/movie00.mp4", a leading '/' allowed), or NULL.
const char *romfs_host_path(const char *rpath);
