/* etc1_store -- the ETC1-native resource layer (diagnostic v15).
 *
 * The Switch-romfs compatibility layer is deleted from this build: the port no
 * longer parses or serves the original romfs to the guest.  What it consumes
 * instead is the converted store this project produces offline
 * (tools/mhxx/etc1_convert.py): a directory holding manifest.jsonl plus
 * blobs/<sha16>.etc1 (+ .a.etc1 twins), deployed at ux0:/data/mhxx/etc1store.
 *
 * This module is the device-side half: it scans the manifest with the real
 * sceIo calls, counts every row the build-time ledger counted, verifies each
 * ok row's blob by name and exact byte size, and hands fully-loaded color
 * blobs to the GXM display path.  Nothing is guessed: a blob that is missing,
 * short or oversized is a counted finding, never a silently accepted one.
 */
#ifndef MHGU_ETC1_STORE_H
#define MHGU_ETC1_STORE_H

#include <psp2/types.h>

#include <stdbool.h>
#include <stddef.h>

#define ETC1_STORE_ROOT   "ux0:/data/mhxx/etc1store"
#define ETC1_MEMBER_MAX   96u
#define ETC1_SHA16_LEN    16u

typedef struct Etc1Row {
    char sha16[ETC1_SHA16_LEN + 1u];  /* blobs/<sha16>.etc1 stem */
    char member[ETC1_MEMBER_MAX];     /* the origin member name, display only */
    SceSize color_bytes;              /* the manifest's ledger number */
    SceSize alpha_bytes;              /* 0 when no twin was emitted */
    int w, h;                         /* converted level-0 dims, from "side" */
    int tier;                         /* the tier the conversion applied */
} Etc1Row;

typedef struct Etc1Totals {
    SceSize rows;             /* every manifest line */
    SceSize ok;               /* status == "ok" */
    SceSize unresolved;       /* any other status */
    SceSize blob_missing;     /* ok rows whose color blob stat failed */
    SceSize size_mismatch;    /* ok rows whose blob size != ledger */
    SceSize alpha_missing;    /* ok rows with a twin that is not there */
    unsigned long long ok_bytes;   /* color+alpha over all ok rows: the on-device ledger */
} Etc1Totals;

/* One pass over <root>/manifest.jsonl.  Fills totals, verifies every ok row's
 * blob by stat, and collects the first `want` ok rows whose color blob is at
 * most max_sample_bytes into `sample` (got may be smaller).  Returns false
 * only when the manifest itself cannot be opened or read: blob problems are
 * counted findings. */
bool etc1_store_scan(const char *root, Etc1Totals *t, Etc1Row *sample,
                     unsigned want, SceSize max_sample_bytes, unsigned *got);

/* Full byte load of one color blob into buf (buf_bytes >= color_bytes).
 * *read_bytes receives the count actually read. */
bool etc1_store_load(const char *root, const Etc1Row *row, void *buf,
                     SceSize buf_bytes, SceSize *read_bytes);

#endif /* MHGU_ETC1_STORE_H */
