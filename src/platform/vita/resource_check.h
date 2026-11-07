/* Resource validation for the experimental VPK: see resource_check.c for what is verified and why.
 * C only: this project's Vita side has no C++ translation unit, so no extern "C" guard is needed. */
#ifndef MHGU_RESOURCE_CHECK_H
#define MHGU_RESOURCE_CHECK_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    RES_OK = 0,
    RES_MISSING,   /* a required path does not exist or is not the expected kind of entry */
    RES_EMPTY,     /* the romfs tree exists but holds no entry at all */
    RES_MISMATCH,  /* a required file exists but is not the image this port was built from */
} ResStatus;

/* Verifies the resource root under data_root ("ux0:/data/mhxx/data") and writes a human-readable
 * reason to `why` when it does not pass.  Read-only: nothing is created, moved or deleted. */
ResStatus res_validate(const char *data_root, char *why, size_t why_cap);

/* True when `path` names an existing directory. */
bool res_path_is_dir(const char *path);

/* Short stable name of a status ("ok", "missing", "empty", "mismatch"). */
const char *res_status_name(ResStatus s);

#endif /* MHGU_RESOURCE_CHECK_H */
