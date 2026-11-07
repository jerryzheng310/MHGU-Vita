/* Resource validation for the experimental VPK.
 *
 * The game's inputs are the five exefs blobs and the romfs tree, and the VPK carries none of them: the
 * user extracts the resource pack to ux0:/data/mhxx/data.  This check runs once, before the boot, and
 * answers with a concrete reason instead of letting a missing or wrong resource become a crash deep
 * inside the loader or the guest.
 *
 * What is verified, and why each one is a real property rather than a guess:
 *   - the resource root is a directory (otherwise every later open fails);
 *   - main, sdk, main.npdm, rtld, subsdk0 exist as files with their exact expected byte sizes, which are
 *     the sizes of the same-named files in the matching 1.4.0 dump this port is built against;
 *   - romfs is a directory that currently holds at least one entry (an empty tree cannot serve a single
 *     archive the game asks for).
 * The sizes are a mismatch test, not a hash test: hashing 12 GiB of romfs on the device would cost more
 * than the boot itself, so the cheap identity check is the exefs set, whose whole content the generated
 * code was built from.
 */
#include "resource_check.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

typedef struct {
    const char *name;
    uint32_t bytes;
} RequiredFile;

/* The matching 1.4.0 exefs set (references/repacks/switch_pack/updated/exefs).  The port's generated C
 * was produced from exactly these bytes, so a different size means a different game image. */
static const RequiredFile REQUIRED[] = {
    {"main", 14291042u},
    {"sdk", 4139430u},
    {"main.npdm", 1476u},
    {"rtld", 7004u},
    {"subsdk0", 3276847u},
};

static void why_set(char *why, size_t cap, const char *fmt, ...) {
    va_list ap;
    if (why == NULL || cap == 0u) return;
    va_start(ap, fmt);
    (void)vsnprintf(why, cap, fmt, ap);
    va_end(ap);
}

bool res_path_is_dir(const char *path) {
    SceIoStat st;
    memset(&st, 0, sizeof st);
    if (sceIoGetstat(path, &st) < 0) return false;
    return SCE_S_ISDIR(st.st_mode);
}

ResStatus res_validate(const char *data_root, char *why, size_t why_cap) {
    char path[256];
    int r;

    if (data_root == NULL) {
        why_set(why, why_cap, "internal: no data root");
        return RES_MISSING;
    }
    r = snprintf(path, sizeof path, "%s", data_root);
    if (r < 0 || (size_t)r >= sizeof path) {
        why_set(why, why_cap, "data root path is too long");
        return RES_MISSING;
    }
    if (!res_path_is_dir(path)) {
        why_set(why, why_cap, "%s is missing or not a directory", path);
        return RES_MISSING;
    }

    for (unsigned i = 0; i < sizeof REQUIRED / sizeof REQUIRED[0]; i++) {
        SceIoStat st;
        memset(&st, 0, sizeof st);
        r = snprintf(path, sizeof path, "%s/%s", data_root, REQUIRED[i].name);
        if (r < 0 || (size_t)r >= sizeof path) {
            why_set(why, why_cap, "path too long for %s", REQUIRED[i].name);
            return RES_MISSING;
        }
        if (sceIoGetstat(path, &st) < 0) {
            why_set(why, why_cap, "%s is missing", path);
            return RES_MISSING;
        }
        if (SCE_S_ISDIR(st.st_mode)) {
            why_set(why, why_cap, "%s is a directory, not the game image", path);
            return RES_MISMATCH;
        }
        if ((uint32_t)st.st_size != REQUIRED[i].bytes) {
            why_set(why, why_cap, "%s is %u bytes, expected %u", path, (unsigned)st.st_size,
                    (unsigned)REQUIRED[i].bytes);
            return RES_MISMATCH;
        }
    }

    r = snprintf(path, sizeof path, "%s/romfs", data_root);
    if (r < 0 || (size_t)r >= sizeof path) {
        why_set(why, why_cap, "romfs path too long");
        return RES_MISSING;
    }
    if (!res_path_is_dir(path)) {
        why_set(why, why_cap, "%s is missing or not a directory", path);
        return RES_MISSING;
    }
    {
        SceUID d = sceIoDopen(path);
        SceIoDirent ent;
        int seen = 0;
        if (d < 0) {
            why_set(why, why_cap, "%s cannot be opened (%d)", path, (int)d);
            return RES_MISSING;
        }
        for (;;) {
            memset(&ent, 0, sizeof ent);
            if (sceIoDread(d, &ent) <= 0) break;
            if (ent.d_name[0] == '.' && (ent.d_name[1] == 0 ||
                                         (ent.d_name[1] == '.' && ent.d_name[2] == 0)))
                continue;
            seen++;
        }
        (void)sceIoDclose(d);
        if (seen == 0) {
            why_set(why, why_cap, "%s is empty: no game archive can be served", path);
            return RES_EMPTY;
        }
    }

    return RES_OK;
}

const char *res_status_name(ResStatus s) {
    switch (s) {
    case RES_OK: return "ok";
    case RES_MISSING: return "missing";
    case RES_EMPTY: return "empty";
    case RES_MISMATCH: return "mismatch";
    default: return "unknown";
    }
}
