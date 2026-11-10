/* etc1_store -- see the header for the policy.  Implementation notes:
 *
 * The manifest is JSONL with flat string/number values, written by
 * json.dumps(sort_keys=True).  The parser below does not parse JSON in
 * general: it finds the exact key literals of the converter's schema and
 * reads their values with bounded scans.  A line that does not carry
 * status "ok" is counted unresolved as-is, without interpretation.
 * Lines are split from 64 KiB chunk reads, never one-byte reads.
 * No heap, no stdio: sceIo and bounded buffers only.
 */
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>

#include "etc1_store.h"

#define MANIFEST_CHUNK 0x10000u   /* 64 KiB: the only read size used */

/* The caller (aot_main) provides this: hardware IO over 22k blobs takes minutes, and
 * the device has no console -- without progress lines the black screen is
 * indistinguishable from a hang (measured need: a real-device log stopped after the
 * stamp line while the scan was still the only thing running). */
extern void mhgu_etc1_progress(unsigned rows, unsigned ok);

/* -- tiny bounded value readers -------------------------------------------------- */

/* Local substring search and length: the SDK's sceClibStrstr/sceClibStrnlen proved
 * unreliable in the Vita3K HLE (the first v15 device run parsed 0 of 22,289 rows
 * that the same logic in Python parses fully), so this file keeps no dependency on
 * them.  sceClibMemset/Memcpy/Snprintf stay: the same run proved those work. */
static const char *find_sub(const char *hay, const char *needle)
{
    const char n0 = needle[0];
    if (n0 == 0)
        return hay;
    for (const char *p = hay; *p; p++) {
        if (*p == n0) {
            const char *q = p;
            const char *r = needle;
            while (*r && *q && *q == *r) {
                q++;
                r++;
            }
            if (*r == 0)
                return p;
        }
    }
    return NULL;
}

static unsigned local_strnlen(const char *s, unsigned cap)
{
    unsigned n = 0;
    while (n < cap && s[n] != 0)
        n++;
    return n;
}

static const char *find_key(const char *line, const char *key_quoted)
{
    const char *p = find_sub(line, key_quoted);
    return p ? p + local_strnlen(key_quoted, 64) : NULL;
}

static int read_number(const char *line, const char *key_quoted, SceSize *out)
{
    /* key_quoted is like `"color_bytes": ` -- the exact spacing of json.dumps. */
    const char *p = find_key(line, key_quoted);
    SceSize v = 0;
    int seen = 0;
    if (!p)
        return -1;
    while (*p >= '0' && *p <= '9') {
        v = v * 10u + (SceSize)(*p - '0');
        p++;
        seen = 1;
    }
    if (!seen)
        return -1;
    *out = v;
    return 0;
}

static int read_quoted(const char *line, const char *key_quoted,
                       char *out, unsigned out_cap)
{
    /* `"sha256": "6416..."` -- copies the raw bytes between the quotes, capped.
     * Backslashes in member names arrive JSON-escaped; they are copied verbatim
     * because the value is display-only. */
    const char *p = find_key(line, key_quoted);
    unsigned n = 0;
    /* the key pattern already ends with the value's opening quote: p is the first
     * value byte, and the scan ends at the closing quote.  (Requiring a second
     * opening quote here made every quoted read fail; the host replica of the real
     * manifest caught it after the device could not parse a single row.) */
    if (!p)
        return -1;
    while (*p && *p != '"' && n + 1u < out_cap) {
        out[n++] = *p++;
    }
    if (*p != '"')
        return -1;
    out[n] = 0;
    return 0;
}

/* -- row parsing ----------------------------------------------------------------- */

static int row_parse(const char *line, Etc1Row *row)
{
    char sha64[72];
    if (find_sub(line, "\"status\": \"ok\"") == NULL)
        return -1;
    if (read_quoted(line, "\"sha256\": \"", sha64, sizeof sha64) != 0
        || local_strnlen(sha64, sizeof sha64) < ETC1_SHA16_LEN)
        return -1;
    if (read_number(line, "\"color_bytes\": ", &row->color_bytes) != 0
        || read_number(line, "\"alpha_bytes\": ", &row->alpha_bytes) != 0)
        return -1;
    /* "side": "960x960" -- two decimal numbers separated by x */
    {
        const char *p = find_key(line, "\"side\": \"");
        int w = 0, h = 0;
        if (!p)
            return -1;
        while (*p >= '0' && *p <= '9')
            w = w * 10 + (*p++ - '0');
        if (*p != 'x')
            return -1;
        p++;
        while (*p >= '0' && *p <= '9')
            h = h * 10 + (*p++ - '0');
        if (*p != '"')
            return -1;
        row->w = w;
        row->h = h;
    }
    {
        SceSize tier = 0;
        row->tier = read_number(line, "\"tier\": ", &tier) == 0 ? (int)tier : 0;
    }
    (void)read_quoted(line, "\"member\": \"", row->member, ETC1_MEMBER_MAX);
    sceClibMemset(row->sha16, 0, sizeof row->sha16);
    sceClibMemcpy(row->sha16, sha64, ETC1_SHA16_LEN);
    return 0;
}

/* -- blob verification ----------------------------------------------------------- */

static int blob_size(const char *root, const Etc1Row *row, int alpha,
                     SceSize *out_bytes)
{
    char path[96];
    SceIoStat st;
    int rc;
    /* Sharded two-hex directories: a flat 33k-entry directory makes FAT metadata
     * lookups pathological on real cards (measured: >6 minutes without reaching
     * row 4096 of the scan); ~130 files per shard keeps them flat. */
    sceClibSnprintf(path, sizeof path, "%s/blobs/%.2s/%s%s.etc1", root,
                    row->sha16, row->sha16, alpha ? ".a" : "");
    rc = sceIoGetstat(path, &st);
    if (rc < 0)
        return rc;
    *out_bytes = (SceSize)st.st_size;
    return 0;
}

static void row_account(const char *root, Etc1Totals *t, const Etc1Row *row,
                        Etc1Row *sample, unsigned want, unsigned *collected,
                        SceSize max_sample_bytes)
{
    SceSize sz = 0;
    t->ok++;
    t->ok_bytes += row->color_bytes + row->alpha_bytes;
    if (blob_size(root, row, 0, &sz) != 0) {
        t->blob_missing++;
        return;
    }
    if (sz != row->color_bytes) {
        t->size_mismatch++;
        return;
    }
    if (row->alpha_bytes > 0) {
        SceSize asz = 0;
        if (blob_size(root, row, 1, &asz) != 0)
            t->alpha_missing++;
        else if (asz != row->alpha_bytes)
            t->size_mismatch++;
    }
    if (sample && *collected < want
        && row->color_bytes <= max_sample_bytes) {
        sample[(*collected)++] = *row;
    }
}

/* -- public ---------------------------------------------------------------------- */

bool etc1_store_scan(const char *root, Etc1Totals *t, Etc1Row *sample,
                     unsigned want, SceSize max_sample_bytes, unsigned *got)
{
    char path[80];
    static char chunk[MANIFEST_CHUNK];
    char line[640];
    SceUID fd;
    SceSize fill = 0;      /* bytes of the current partial line */
    SceSize carry = 0;     /* unconsumed bytes at the head of chunk */
    unsigned collected = 0;

    sceClibMemset(t, 0, sizeof *t);
    *got = 0;
    if (sample && want == 0)
        return false;
    sceClibSnprintf(path, sizeof path, "%s/manifest.jsonl", root);
    fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0)
        return false;   /* the manifest itself is not there: the caller reports it */
    for (;;) {
        SceSize rd = sceIoRead(fd, chunk, MANIFEST_CHUNK);
        SceSize pos;
        if (rd == 0)
            break;
        if (rd > MANIFEST_CHUNK)
            break;   /* refused size: treated as end, the tail line still flushes */
        pos = 0;
        for (;;) {
            /* find the next newline in chunk[pos .. rd) */
            SceSize nl = pos;
            while (nl < rd && chunk[nl] != '\n')
                nl++;
            if (fill + (nl - pos) + 1u > sizeof line) {
                /* an oversized line is refused as unresolved, counted, skipped */
                t->unresolved++;
                if (nl < rd)
                    nl++;   /* consume the newline itself */
                pos = nl;
                fill = 0;
                if (pos >= rd)
                    break;
                continue;
            }
            if (nl < rd) {
                /* a complete line: append, parse, reset */
                sceClibMemcpy(line + fill, chunk + pos, nl - pos);
                fill += nl - pos;
                line[fill] = 0;
                {
                    Etc1Row row;
                    sceClibMemset(&row, 0, sizeof row);
                    if (row_parse(line, &row) != 0)
                        t->unresolved++;
                    else
                        row_account(root, t, &row, sample, want, &collected,
                                    max_sample_bytes);
                    t->rows++;
                    if (t->rows == 256u || t->rows == 1024u || t->rows % 4096u == 0u)
                        mhgu_etc1_progress((unsigned)t->rows, (unsigned)t->ok);
                }
                fill = 0;
                pos = nl + 1;
                if (pos >= rd)
                    break;
                continue;
            }
            /* no newline left: carry the tail into the next read */
            sceClibMemcpy(line + fill, chunk + pos, rd - pos);
            fill += rd - pos;
            break;
        }
        carry = 0;
        (void)carry;
        if (rd < MANIFEST_CHUNK) {
            /* short read: the file is exhausted; flush any final line without \n */
            if (fill > 0) {
                line[fill] = 0;
                {
                    Etc1Row row;
                    sceClibMemset(&row, 0, sizeof row);
                    if (row_parse(line, &row) != 0)
                        t->unresolved++;
                    else
                        row_account(root, t, &row, sample, want, &collected,
                                    max_sample_bytes);
                    t->rows++;
                }
            }
            break;
        }
    }
    sceIoClose(fd);
    *got = collected;
    return true;
}

bool etc1_store_load(const char *root, const Etc1Row *row, void *buf,
                     SceSize buf_bytes, SceSize *read_bytes)
{
    char path[80];
    SceUID fd;
    SceSize done = 0;
    *read_bytes = 0;
    if (row->color_bytes > buf_bytes)
        return false;
    sceClibSnprintf(path, sizeof path, "%s/blobs/%.2s/%s.etc1", root,
                    row->sha16, row->sha16);
    fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0)
        return false;
    while (done < row->color_bytes) {
        SceSize chunk = row->color_bytes - done;
        if (chunk > MANIFEST_CHUNK)
            chunk = MANIFEST_CHUNK;
        {
            SceSize rc = sceIoRead(fd, (char *)buf + done, chunk);
            if (rc == 0)
                break;
            if (rc > chunk)
                break;   /* refused count: stop, the caller reports the shortfall */
            done += rc;
        }
    }
    sceIoClose(fd);
    *read_bytes = done;
    return done == row->color_bytes;
}
