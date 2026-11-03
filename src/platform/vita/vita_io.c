#include "vita_io.h"

#include <stdint.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>

#include "asset_read.h"

/* Permission bits used by sceIoMkdir/sceIoOpen, written in hex to avoid octal
 * literals: 0x1FF == 0777, 0x1B6 == 0666. */
#define GR_DIR_MODE 0x1FF
#define GR_FILE_MODE 0x1B6

/* ---- asset access (D) ---------------------------------------------------- */

/* One open descriptor, so the expected-length check and the EOF probe below
 * happen on the same file the bytes came from. */
typedef struct {
    SceUID fd;
} vita_read_ctx;

static int vita_sce_read(void *ctx, uint8_t *dst, uint32_t len)
{
    vita_read_ctx *rc = (vita_read_ctx *)ctx;

    if (rc == NULL || rc->fd < 0) {
        return -1;
    }
    /* sceIoRead may return fewer bytes than asked; 0 is EOF, < 0 is an error. */
    return sceIoRead(rc->fd, dst, len);
}

static gr_status vita_read_full(void *ctx, const char *path, uint8_t *dst, uint32_t len,
                                uint32_t *got)
{
    vita_read_ctx rc;
    gr_byte_reader reader;
    gr_status status;

    (void)ctx;
    if (got != NULL) {
        *got = 0u;
    }
    if (path == NULL || dst == NULL) {
        return GR_E_INVALID_ARG;
    }
    rc.fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (rc.fd < 0) {
        return GR_E_ASSET_IO;
    }
    reader.ctx = &rc;
    reader.read = vita_sce_read;

    /* Reads exactly len bytes, then probes one more byte on the SAME descriptor:
     * GR_E_ASSET_OVERLARGE if the file grew or was swapped for a longer file,
     * GR_E_ASSET_TRUNCATED if it is short, GR_E_ASSET_IO on a read error. */
    status = gr_read_exact(&reader, dst, len, got);

    (void)sceIoClose(rc.fd); /* close path kept on every outcome */
    return status;
}

static gr_status vita_probe(void *ctx, const char *path, uint32_t *size)
{
    SceIoStat st;
    int rc;

    (void)ctx;
    if (path == NULL || size == NULL) {
        return GR_E_INVALID_ARG;
    }
    memset(&st, 0, sizeof(st));
    rc = sceIoGetstat(path, &st);
    if (rc < 0) {
        /* The size gate is now only a pre-check; the authoritative decision is
         * taken on the descriptor by vita_read_full(). */
        return GR_E_ASSET_MISSING;
    }
    if (st.st_size < 0) {
        return GR_E_ASSET_IO;
    }
    if ((uint64_t)st.st_size > 0xFFFFFFFFull) {
        return GR_E_ASSET_OVERLARGE;
    }
    *size = (uint32_t)st.st_size;
    return GR_OK;
}

gr_status gr_vita_asset_source_init(gr_asset_source *source)
{
    if (source == NULL) {
        return GR_E_INVALID_ARG;
    }
    source->ctx = NULL;
    source->probe = vita_probe;
    source->read_full = vita_read_full;
    return GR_OK;
}

/* ---- logging (E) -------------------------------------------------------- */

static int vita_log_open(void *ctx, const char *path)
{
    (void)ctx;
    if (path == NULL) {
        return -1;
    }
    /* Already existing is the normal case; the sceIoOpen below is what decides. */
    (void)sceIoMkdir("ux0:data/mhxx", GR_DIR_MODE);
    return sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, GR_FILE_MODE);
}

static int vita_log_write(void *ctx, int fd, const char *buf, unsigned len)
{
    (void)ctx;
    if (fd < 0 || buf == NULL) {
        return -1;
    }
    return sceIoWrite(fd, buf, (SceSize)len);
}

static int vita_log_close(void *ctx, int fd)
{
    (void)ctx;
    if (fd < 0) {
        return -1;
    }
    return sceIoClose(fd);
}

gr_log_io gr_vita_log_io(void)
{
    gr_log_io io;

    io.ctx = NULL;
    io.open = vita_log_open;
    io.write = vita_log_write;
    io.close = vita_log_close;
    return io;
}
