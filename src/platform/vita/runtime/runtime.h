/* MHXX PSV runtime — shared status/constants.
 *
 * This translation unit family is the *deployable Vita target* (arm-vita-eabi).
 * Everything except vita_main.c / vita_io.c is portable C11 so the same bytes
 * can be compiled and tested on the host.
 *
 * Nothing here embeds game assets.  The pinned lengths/hashes below are public
 * facts about the user-supplied input (see README.md); the loader compares
 * against them but never ships them.
 */
#ifndef MHXX_RUNTIME_H
#define MHXX_RUNTIME_H

/* This header intentionally declares no integer types, so it pulls no C
 * library headers at all: the guest-VA/length facts below are macros used in
 * constant contexts.  Translation units that need uintN_t include <stdint.h>
 * themselves (guest_map.h does).  Anything included from here resolves through
 * the project-local newlib target-header overlay described in README.md; the
 * host glibc headers are broken and must not be used for this tree. */

/* 9 characters: MHGU probe/demo ids must not be reused. */
#define GR_TITLE_ID "MHXXPORT1"

/* Guest virtual layout (CTR ARM11). Only the code image is mapped this round;
 * the other ranges are declared so lookups fail closed instead of aliasing. */
#define GR_CODE_VA            0x00100000u /* documented text base of the .code image  */
/* CONFIG_MEMORY page. Base and size are NOT derived from the gap to the TLS
 * area: they are the values this repository already fixed in its own sources --
 * tools/mhxx/system_3ds.py (CONFIG_MEMORY_VADDR = 0x1FF80000,
 * CONFIG_MEMORY_SIZE = 0x00001000) and docs/formats/code-boot.md. The page is
 * exactly one 0x1000 page at 0x1FF80000, never the neighbouring 0x1FF81000
 * shared-time page. */
#define GR_CONFIG_MEMORY_VA   0x1FF80000u /* CONFIG_MEMORY page (unit_info lives in it) */
#define GR_CONFIG_MEMORY_LEN  0x00001000u /* CONFIG_MEMORY_SIZE, per system_3ds.py   */
/* The shared-time page sits directly above CONFIG_MEMORY. It is documented here
 * only so the boundary is explicit; it is deliberately NOT registered in the
 * guest map this round and must never be answered as known memory. */
#define GR_SHARED_PAGE_VA     0x1FF81000u
#define GR_SHARED_PAGE_LEN    0x00001000u
/* TLS_AREA_VADDR, per system_3ds.py; the config page must not overlap it. */
#define GR_TLS_SLOT_VA        0x1FF82000u /* first TLS slot observed on the host      */
#define GR_TLS_SLOT_LEN       0x00000200u

/* Pinned facts about the user-supplied input files (byte lengths). */
#define GR_CODE_BYTES     12996608u /* decrypted/exefs/code.decompressed.bin */
#define GR_EXHEADER_BYTES 1024u     /* decrypted/exheader.bin                 */
#define GR_CRS_BYTES      49152u    /* romfs/modules_MasterRelease/static.crs */

typedef enum {
    GR_OK = 0,
    GR_E_INVALID_ARG = 1,
    GR_E_ASSET_MISSING = 2,
    GR_E_ASSET_TRUNCATED = 3,
    GR_E_ASSET_OVERLARGE = 4,
    GR_E_ASSET_IO = 5,
    GR_E_OUT_OF_MEMORY = 6,
    GR_E_HASH_MISMATCH = 7,
    GR_E_MAP_WRAP = 8,
    GR_E_MAP_UNMAPPED = 9,
    GR_E_MAP_OVERLAP = 10,
    GR_E_MAP_INVALID = 11,
    GR_E_BACKEND_NOT_IMPLEMENTED = 12,
    GR_E_HLE_UNIMPLEMENTED = 13,
    GR_E_LOG_UNAVAILABLE = 14,
    /* Segmented guest memory: explicit permission/knownness refusals. */
    GR_E_MAP_READONLY = 15, /* store into a backed read-only region              */
    GR_E_MAP_UNKNOWN = 16,  /* read of tracked bytes no guest store established  */
    /* Bounded entry-backend stop reasons.  NONE of these means "game running". */
    GR_E_BACKEND_BUDGET = 17,         /* semantic budget exhausted mid-path       */
    GR_E_BACKEND_ENTRY_COMPLETE = 18, /* BX returned to 0x00100004; next block unsupported */
    GR_E_BACKEND_PIN_MISMATCH = 19,   /* pinned original bytes/literals differ    */
    GR_E_BACKEND_FAULT = 20,          /* fail-closed guest-state/memory fault      */
    GR_E_BACKEND_UNSUPPORTED = 21     /* unsupported mode/target (e.g. Thumb)      */
} gr_status;

const char *gr_status_name(gr_status status);

#endif /* MHXX_RUNTIME_H */
