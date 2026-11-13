/* Offline movie resource-key catalog for the MHGU Vita runtime.
 *
 * The host tool tools/mhxx/vita_media_catalog.py validates the successful
 * mhgu-vita-movie-store-set/1 producer set, copies only the three native store
 * files per clip into <root>/clips/<sha256(resourceKey)>/, and writes
 * <root>/catalog.bin.  This module reads only that catalog:
 *
 *   header 16 bytes, little-endian <4sHHII>:
 *     magic "MVMC", version 1, headerBytes 16, count, recordBytes 160
 *   record 160 bytes:
 *     key[64] + dir[96], each UTF-8 NUL-terminated with all bytes after the
 *     NUL zero.  key is the canonical relative resource key
 *     nativeNX/movie/<name>.mp4.  dir is exactly "clips/" followed by the full
 *     lowercase SHA-256 hex of the key's UTF-8 bytes (70 bytes, not truncated).
 *     The host tool computes that digest and recomputes it during catalog
 *     read-back.  This reader validates the canonical key and the
 *     clips/<64 lower hex> path shape; the catalog has no separate checksum
 *     field and carries no media checksum.
 *   records are strictly ascending by key bytes and unique.
 *   1..4096 records are supported by this format.  A count outside that range
 *   is an unsupported catalog format (MOVIE_CATALOG_FORMAT), not a hidden
 *   fallback.
 *
 * The catalog contains no host path, original MP4/ROMFS data, ZIP/VPK data or
 * media checksum.  It is not a decoder, an Extractor, an AvPlayer, an audio
 * output path, a GXM path or a guest handle provider.  A successful lookup
 * only binds a key to a directory; it does not open clip.idx/video.h264/
 * audio.aac and must not be reported as runtime-ready.
 *
 * Lookup key contract:
 *  - the canonical relative key nativeNX/movie/<name>.mp4;
 *  - the same key with the actual mount name prefix "app:/"; or
 *  - the same key with one leading '/'.
 * "app" is the only namespace stripped.  Other namespaces are not peeled.
 * Comparisons are byte-exact and case-sensitive.  A valid unknown key returns
 * MOVIE_CATALOG_NOT_FOUND.  A malformed key (including "..", repeated slashes,
 * a colon, a non-canonical name or an absent NUL) returns MOVIE_CATALOG_FORMAT.
 *
 * Result/native-error contract:
 *  - result is one of the local outcomes below.
 *  - native_error is the real negative sceIoGetstat/sceIoOpen/sceIoPread/
 *    sceIoClose rc when the result is NATIVE_IO, otherwise 0.  A local format,
 *    range, allocation or state failure is never disguised as an SceIo error.
 *  - bytes_read is the actual partial byte count from a short Pread when the
 *    result is NATIVE_IO; it is 0 when a Pread was not short.  A short read is
 *    never treated as a successful catalog.  There is no retry.
 *
 * Ownership/concurrency contract (single caller; no concurrent close, lookup
 * or info call):
 *  - a successful open owns one SceUID, one entry array and one private copy of
 *    the caller-supplied root.  The caller must call movie_catalog_close.
 *  - SceUID 0 is a valid FD; the object keeps an independent fd_open flag, so 0
 *    is never used as a closed sentinel.
 *  - open with out_catalog==NULL or *out_catalog!=NULL returns STATE without
 *    touching the existing object.  On a successful open *out_catalog is set.
 *  - if open fails after acquiring resources, cleanup runs.  If cleanup close
 *    fails, *out_catalog is left non-NULL and not ready; the caller must close
 *    it later and must not lookup.  If cleanup close succeeds, *out_catalog is
 *    NULL.
 *  - close success clears the FD flag, frees the object and sets
 *    *catalog=NULL.  A close failure returns NATIVE_IO, keeps *catalog
 *    non-NULL, keeps the fd_open flag and keeps ownership so a later close can
 *    retry only what remains.  The object is never freed on a close failure.
 *  - lookup only reads the validated entry array and the root copy.  It never
 *    changes the root or accepts a record path outside "clips/<64 lower hex>".
 *    out_directory capacity includes the terminating NUL.  Too small a
 *    capacity returns RANGE without writing a partial path.
 */
#ifndef MHGU_VITA_MOVIE_CATALOG_H
#define MHGU_VITA_MOVIE_CATALOG_H

#include <stdint.h>

#define MOVIE_CATALOG_MAGIC "MVMC"
#define MOVIE_CATALOG_VERSION 1u
#define MOVIE_CATALOG_HEADER_BYTES 16u
#define MOVIE_CATALOG_RECORD_BYTES 160u
#define MOVIE_CATALOG_KEY_BYTES 64u
#define MOVIE_CATALOG_DIR_BYTES 96u
#define MOVIE_CATALOG_DIR_VALUE_BYTES 70u
#define MOVIE_CATALOG_MIN_ENTRIES 1u
#define MOVIE_CATALOG_MAX_ENTRIES 4096u
#define MOVIE_CATALOG_KEY_PREFIX "nativeNX/movie/"
#define MOVIE_CATALOG_DIR_PREFIX "clips/"
#define MOVIE_CATALOG_PATH_MAX 1024u

typedef enum MovieCatalogResult {
    MOVIE_CATALOG_OK = 0,
    MOVIE_CATALOG_FORMAT = 1,
    MOVIE_CATALOG_RANGE = 2,
    MOVIE_CATALOG_ALLOC = 3,
    MOVIE_CATALOG_STATE = 4,
    MOVIE_CATALOG_NOT_FOUND = 5,
    MOVIE_CATALOG_NATIVE_IO = 6
} MovieCatalogResult;

typedef struct MovieCatalogStatus {
    MovieCatalogResult result;
    int native_error;             /* real negative SceIo rc for NATIVE_IO, else 0 */
    uint32_t bytes_read;          /* actual short Pread bytes, else 0 */
} MovieCatalogStatus;

typedef struct MovieCatalog MovieCatalog;

/* root is caller-supplied (for example ux0:/data/mhxx/data/native/media).  It
 * is copied into the catalog and is never embedded in catalog.bin. */
MovieCatalogResult movie_catalog_open(const char *root,
                                      MovieCatalog **out_catalog,
                                      MovieCatalogStatus *status);

/* On success out_directory receives root + '/' + the record's clips/<hash>
 * directory, NUL-terminated, with no trailing slash.  It is only a directory
 * binding; no payload, decoder or Extractor is opened. */
MovieCatalogResult movie_catalog_lookup(const MovieCatalog *catalog,
                                        const char *key,
                                        char *out_directory,
                                        uint32_t capacity,
                                        MovieCatalogStatus *status);

/* Reports the validated entry count without opening any media file. */
MovieCatalogResult movie_catalog_info_count(const MovieCatalog *catalog,
                                            uint32_t *out_count,
                                            MovieCatalogStatus *status);

MovieCatalogResult movie_catalog_close(MovieCatalog **catalog,
                                       MovieCatalogStatus *status);

#endif /* MHGU_VITA_MOVIE_CATALOG_H */
