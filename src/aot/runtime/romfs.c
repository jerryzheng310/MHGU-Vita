// Virtual RomFS image (romfs.h). Layout as a real image: a 0x50-byte header, file data from 0x200 (each file
// 16-byte aligned), then the directory hash table, directory entries, file hash table and file entries. The game's
// RomFS code walks the tables itself, finding entries by hash, so their order only has to be consistent.
#include "romfs.h"

#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2common/kernel/iofilemgr.h>

#include "rt.h"

#define EMPTY 0xFFFFFFFFu
#define DATA_START 0x200u

typedef struct Dir Dir;
typedef struct {
    char *name, *path;  // path: the native file, owned by this tree
    uint64_t size, data_off;
    uint32_t off;
    Dir *parent;
    char *rpath;        // path inside the RomFS
} File;
struct Dir {
    char *name;
    Dir *parent;
    Dir **dirs;
    File **files;
    int ndirs, nfiles, cdirs, cfiles;
    uint32_t off;
};

static int by_name_dir(const void *a, const void *b) { return strcmp((*(Dir *const *)a)->name, (*(Dir *const *)b)->name); }
static int by_name_file(const void *a, const void *b) { return strcmp((*(File *const *)a)->name, (*(File *const *)b)->name); }

static bool grow_dirs(Dir *d) {
    if (d->ndirs < d->cdirs) return true;
    int cap = d->cdirs ? d->cdirs * 2 : 8;
    if (cap <= d->cdirs) return false;
    Dir **p = realloc(d->dirs, sizeof *p * (size_t)cap);
    if (!p) return false;
    d->dirs = p;
    d->cdirs = cap;
    return true;
}
static bool add_dir(Dir *d, Dir *c) {
    if (!grow_dirs(d)) return false;
    d->dirs[d->ndirs++] = c;
    c->parent = d;
    return true;
}
static bool grow_files(Dir *d) {
    if (d->nfiles < d->cfiles) return true;
    int cap = d->cfiles ? d->cfiles * 2 : 16;
    if (cap <= d->cfiles) return false;
    File **p = realloc(d->files, sizeof *p * (size_t)cap);
    if (!p) return false;
    d->files = p;
    d->cfiles = cap;
    return true;
}
static bool add_file(Dir *d, File *f) {
    if (!grow_files(d)) return false;
    d->files[d->nfiles++] = f;
    f->parent = d;
    return true;
}

static size_t name_len(const char *s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) n++;
    return n;
}

static void free_tree(Dir *d) {
    if (!d) return;
    for (int i = 0; i < d->ndirs; i++) free_tree(d->dirs[i]);
    for (int i = 0; i < d->nfiles; i++) {
        File *f = d->files[i];
        if (!f) continue;
        free(f->name);
        free(f->path);
        free(f->rpath);
        free(f);
    }
    free(d->dirs);
    free(d->files);
    free(d->name);
    free(d);
}

static int romfs_owner_reserve(bool dir);
static SceUID romfs_owner_dopen(int owner, const char *path);
static int romfs_owner_close(int owner);

static Dir *scan(const char *path, const char *name, int depth) {
    if (depth > 32) return NULL;
    int owner = romfs_owner_reserve(true);
    if (owner < 0) { LOG("[romfs] no native owner slot for %s\n", path); return NULL; }
    SceUID dd = romfs_owner_dopen(owner, path);
    if (dd < 0) { LOG("[romfs] cannot open %s: %d\n", path, dd); return NULL; }
    Dir *dir = calloc(1, sizeof *dir);
    if (!dir) {
        LOG("[romfs] out of memory for %s\n", path);
        romfs_owner_close(owner);
        return NULL;
    }
    dir->name = strdup(name);
    bool bad = dir->name == NULL;
    if (bad) LOG("[romfs] out of memory for the name of %s\n", path);
    while (!bad) {
        SceIoDirent ent;
        memset(&ent, 0, sizeof ent);
        int r = sceIoDread(dd, &ent);
        if (r < 0) { LOG("[romfs] reading %s: %d\n", path, r); bad = true; break; }
        if (r == 0) break;
        size_t nl = name_len(ent.d_name, sizeof ent.d_name);
        if (nl >= sizeof ent.d_name) { LOG("[romfs] %s: entry without a NUL name\n", path); bad = true; break; }
        if (nl == 0 || ent.d_name[0] == '.') continue;
        size_t plen = strlen(path);
        if (plen > SIZE_MAX - nl - 2) { LOG("[romfs] %s: path length overflow\n", path); bad = true; break; }
        size_t need = plen + nl + 2;
        char *p = malloc(need);
        if (!p) { LOG("[romfs] out of memory for the path of %s/%s (%llu bytes)\n", path, ent.d_name,
                       (unsigned long long)need); bad = true; break; }
        int w = snprintf(p, need, "%s/%s", path, ent.d_name);
        if (w < 0 || (size_t)w >= need) { LOG("[romfs] %s: formatted path did not fit %zu bytes\n", path, need); free(p); bad = true; break; }
        if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            Dir *c = scan(p, ent.d_name, depth + 1);
            free(p);
            if (!c) { LOG("[romfs] %s: subdirectory scan failed\n", ent.d_name); bad = true; break; }
            if (!add_dir(dir, c)) { LOG("[romfs] out of memory growing the directory list of %s\n", path); free_tree(c); bad = true; break; }
        } else if (SCE_S_ISREG(ent.d_stat.st_mode)) {
            if (ent.d_stat.st_size < 0) { free(p); bad = true; break; }
            File *f = calloc(1, sizeof *f);
            if (!f) { LOG("[romfs] out of memory for %s\n", p); free(p); bad = true; break; }
            f->name = strdup(ent.d_name);
            f->path = p;
            f->size = (uint64_t)ent.d_stat.st_size;
            if (!f->name) { LOG("[romfs] out of memory for the name of %s\n", p); free(f); free(p); bad = true; break; }
            if (!add_file(dir, f)) {
                LOG("[romfs] out of memory growing the file list of %s\n", path);
                free(f->name);
                free(f->path);
                free(f);
                bad = true;
                break;
            }
        } else {
            free(p);
        }
    }
    int cr = romfs_owner_close(owner);
    if (cr < 0) {
        LOG("[romfs] closing %s failed: %d\n", path, cr);
        bad = true;
    }
    if (bad) { free_tree(dir); return NULL; }
    return dir;
}

static void sort_tree(Dir *d) {
    if (d->ndirs) qsort(d->dirs, d->ndirs, sizeof *d->dirs, by_name_dir);
    if (d->nfiles) qsort(d->files, d->nfiles, sizeof *d->files, by_name_file);
    for (int i = 0; i < d->ndirs; i++) sort_tree(d->dirs[i]);
}

typedef struct { uint64_t ndirs, nfiles; } Counts;
static void count_tree(Dir *d, Counts *c) {
    c->ndirs++;
    c->nfiles += (uint64_t)d->nfiles;
    for (int i = 0; i < d->ndirs; i++) count_tree(d->dirs[i], c);
}
static void fill_tree(Dir *d, Dir **dirs, File **files, uint64_t *nd, uint64_t *nf) {
    for (int i = 0; i < d->nfiles; i++) files[(*nf)++] = d->files[i];
    for (int i = 0; i < d->ndirs; i++) dirs[(*nd)++] = d->dirs[i];
    for (int i = 0; i < d->ndirs; i++) fill_tree(d->dirs[i], dirs, files, nd, nf);
}

static uint32_t name_hash(uint32_t parent, const char *name) {
    uint32_t h = parent ^ 123456789u;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) h = ((h >> 5) | (h << 27)) ^ *p;
    return h;
}
static uint32_t bucket_count(uint32_t n) {
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    uint32_t c = n;
    while (c % 2 == 0 || c % 3 == 0 || c % 5 == 0 || c % 7 == 0 || c % 11 == 0 || c % 13 == 0 || c % 17 == 0) {
        if (c == UINT32_MAX) return 0;
        c++;
    }
    return c;
}
static uint32_t align4(uint32_t x) { return (x + 3) & ~3u; }
static uint64_t align16(uint64_t x) { return (x + 15) & ~15ull; }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static bool add64(uint64_t a, uint64_t b, uint64_t *out) {
    if (a > UINT64_MAX - b) return false;
    *out = a + b;
    return true;
}

// ------------------------------------------------------------------ the image
static uint8_t g_hdr[DATA_START];
static uint8_t *g_tables;          // dir hash, dir meta, file hash, file meta (contiguous)
static uint64_t g_tables_off, g_tables_size, g_size;
static File **g_files;             // by data offset
static int g_nfiles;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_ready;

// Every open file/directory owns one fixed table slot from before its native open until its close
// really succeeds.  A failed close stays here as pending; retry only touches those pending slots.
// The table is sized for the bounded recursive scan (32 deep) plus the descriptor cache.
#define ROMFS_CLOSE_MAX 64
static struct { SceUID fd; bool used, dir, pending, closing; } g_romfs_close[ROMFS_CLOSE_MAX];

static int romfs_owner_reserve(bool dir) {
    for (int i = 0; i < ROMFS_CLOSE_MAX; i++) {
        if (g_romfs_close[i].used) continue;
        memset(&g_romfs_close[i], 0, sizeof g_romfs_close[i]);
        g_romfs_close[i].used = true;
        g_romfs_close[i].fd = -1;
        g_romfs_close[i].dir = dir;
        return i;
    }
    return -1;
}
static void romfs_owner_release(int owner) {
    if (owner < 0 || owner >= ROMFS_CLOSE_MAX) return;
    memset(&g_romfs_close[owner], 0, sizeof g_romfs_close[owner]);
    g_romfs_close[owner].fd = -1;
}
static SceUID romfs_owner_open(int owner, const char *path) {
    SceUID fd;
    if (owner < 0 || owner >= ROMFS_CLOSE_MAX || !g_romfs_close[owner].used) return -1;
    fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) { romfs_owner_release(owner); return fd; }
    g_romfs_close[owner].fd = fd;
    return fd;
}
static SceUID romfs_owner_dopen(int owner, const char *path) {
    SceUID fd;
    if (owner < 0 || owner >= ROMFS_CLOSE_MAX || !g_romfs_close[owner].used) return -1;
    fd = sceIoDopen(path);
    if (fd < 0) { romfs_owner_release(owner); return fd; }
    g_romfs_close[owner].fd = fd;
    return fd;
}
static int romfs_owner_close(int owner) {
    int r;
    if (owner < 0 || owner >= ROMFS_CLOSE_MAX || !g_romfs_close[owner].used) return 0;
    if (g_romfs_close[owner].fd < 0) { romfs_owner_release(owner); return 0; }
    g_romfs_close[owner].closing = true;
    r = g_romfs_close[owner].dir ? sceIoDclose(g_romfs_close[owner].fd)
                                 : sceIoClose(g_romfs_close[owner].fd);
    g_romfs_close[owner].closing = false;
    if (r < 0) {
        g_romfs_close[owner].pending = true;
        return r;
    }
    romfs_owner_release(owner);
    return 0;
}
static void romfs_retry_closes(void) {
    for (int i = 0; i < ROMFS_CLOSE_MAX; i++) {
        int r;
        if (!g_romfs_close[i].used || !g_romfs_close[i].pending || g_romfs_close[i].closing) continue;
        g_romfs_close[i].closing = true;
        r = g_romfs_close[i].dir ? sceIoDclose(g_romfs_close[i].fd) : sceIoClose(g_romfs_close[i].fd);
        g_romfs_close[i].closing = false;
        if (r >= 0) romfs_owner_release(i);
    }
}

static char *rel_path(File *f) {
    char *parts[40];
    int n = 0;
    for (Dir *d = f->parent; d && d->parent && n < 40; d = d->parent) parts[n++] = d->name;
    size_t len = strlen(f->name) + 1;
    for (int i = 0; i < n; i++) {
        size_t nl = strlen(parts[i]);
        if (len > SIZE_MAX - nl - 1) return NULL;
        len += nl + 1;
    }
    char *s = malloc(len);
    if (!s) return NULL;
    s[0] = 0;
    for (int i = n - 1; i >= 0; i--) { strcat(s, parts[i]); strcat(s, "/"); }
    strcat(s, f->name);
    return s;
}

bool romfs_open(const char *base_dir, const char *const *overlays, int noverlays) {
    Dir *root = NULL;
    Dir **dirs = NULL;
    File **files = NULL;
    uint8_t *tables = NULL;
    bool ok = false;
    if (!base_dir) return false;
    pthread_mutex_lock(&g_lock);
    romfs_retry_closes();
    if (g_ready) { LOG("[romfs] already open\n"); goto out; }
    if (overlays != NULL || noverlays != 0) {
        LOG("[romfs] overlays are not supported: base-only image\n");
        goto out;
    }
    root = scan(base_dir, "", 0);
    if (!root) { LOG("[romfs] cannot read %s\n", base_dir); goto out; }
    // The game looks its files up by their exact names, and some dump tools (yuzu's) spell the top folder NativeNX:
    // the image calls it nativeNX whatever its spelling on disk (issue #147; main.c's game_files_problem catches
    // wrong capitals further in)
    for (int i = 0; i < root->ndirs; i++)
        if (!strcasecmp(root->dirs[i]->name, "nativeNX") && strcmp(root->dirs[i]->name, "nativeNX")) {
            LOG("[romfs] the game files' %s folder is used as nativeNX\n", root->dirs[i]->name);
            char *spelled = strdup("nativeNX");
            if (!spelled) goto out;
            free(root->dirs[i]->name);
            root->dirs[i]->name = spelled;
        }
    sort_tree(root);
    Counts cnt = {0, 0};
    count_tree(root, &cnt);
    if (cnt.ndirs == 0 || cnt.ndirs > UINT32_MAX || cnt.ndirs > (uint64_t)INT_MAX ||
        cnt.nfiles > UINT32_MAX || cnt.nfiles > (uint64_t)INT_MAX) {
        LOG("[romfs] image entry count is out of range\n");
        goto out;
    }
    if (cnt.ndirs > SIZE_MAX / sizeof *dirs || cnt.nfiles > SIZE_MAX / sizeof *files) goto out;
    dirs = malloc(sizeof *dirs * (size_t)cnt.ndirs);
    files = malloc(sizeof *files * (cnt.nfiles ? (size_t)cnt.nfiles : 1));
    if (!dirs || !files) { LOG("[romfs] out of memory for the image lists\n"); goto out; }
    uint64_t nd = 0, nf = 0;
    dirs[nd++] = root;
    fill_tree(root, dirs, files, &nd, &nf);
    if (nd != cnt.ndirs || nf != cnt.nfiles) { LOG("[romfs] image list mismatch\n"); goto out; }

    uint32_t dsize = 0, fsize = 0;
    for (uint64_t i = 0; i < nd; i++) {
        size_t nl = strlen(dirs[i]->name);
        if (nl > (size_t)UINT32_MAX - 0x18u - 3u) goto out;
        uint32_t add = 0x18u + align4((uint32_t)nl);
        if (dsize > UINT32_MAX - add) goto out;
        dirs[i]->off = dsize;
        dsize += add;
    }
    for (uint64_t i = 0; i < nf; i++) {
        size_t nl = strlen(files[i]->name);
        if (nl > (size_t)UINT32_MAX - 0x20u - 3u) goto out;
        uint32_t add = 0x20u + align4((uint32_t)nl);
        if (fsize > UINT32_MAX - add) goto out;
        files[i]->off = fsize;
        fsize += add;
    }
    uint64_t data = 0;
    for (uint64_t i = 0; i < nf; i++) {
        if (data > UINT64_MAX - 15u) goto out;
        data = align16(data);
        files[i]->data_off = data;
        files[i]->rpath = rel_path(files[i]);
        if (!files[i]->rpath) goto out;
        if (files[i]->size > UINT64_MAX - data) goto out;
        data += files[i]->size;
    }
    uint32_t nbd = bucket_count((uint32_t)nd), nbf = bucket_count((uint32_t)nf);
    if (nbd == 0 || nbf == 0) goto out;
    uint64_t dhash_off = 0, dmeta_off = 0, fhash_off = 0, fmeta_off = 0, tables_size = 0;
    if (data > UINT64_MAX - DATA_START - 3u) goto out;
    dhash_off = (DATA_START + data + 3u) & ~3ull;
    if (!add64(dhash_off, 4ull * nbd, &dmeta_off) || !add64(dmeta_off, dsize, &fhash_off) ||
        !add64(fhash_off, 4ull * nbf, &fmeta_off) || !add64(fmeta_off, fsize, &tables_size)) goto out;
    // tables_size is the VIRTUAL end offset (DATA_START + the byte sum of every file + metadata):
    // 12.3 GB for this title, so it can never fit a 32-bit size_t, and the old
    // `tables_size > SIZE_MAX` guard rejected every Switch build SILENTLY -- that is exactly why a
    // boot stopped here with no [romfs] line at all.  What must fit in memory is the metadata tail.
    if (tables_size <= dhash_off) {
        LOG("[romfs] image layout degenerated (end %llu <= tables %llu)\n",
            (unsigned long long)tables_size, (unsigned long long)dhash_off);
        goto out;
    }
    // DATA_START + data is a VIRTUAL offset space: `data` is the byte sum of every romfs file
    // (12.3 GB in this title), and the guest reads file content through the device path in
    // read_file(), never out of this buffer.  Only the metadata tail [dhash_off, tables_size) is
    // real memory, and every pointer below is derived as tables + (off - dhash_off), so tables IS
    // the base at dhash_off.  Allocating tables_size instead asked for the whole 12.3 GB image and
    // could not succeed on the Vita (512 MB); it also made the g_tables_size bound check at the
    // read path meaningless, because that check compares against the length of this allocation.
    uint64_t meta_size = tables_size - dhash_off;
    if (meta_size > SIZE_MAX) {
        LOG("[romfs] image metadata is out of range: %llu bytes\n", (unsigned long long)meta_size);
        goto out;
    }
    tables = calloc(1, (size_t)meta_size);
    if (!tables) { LOG("[romfs] out of memory for the image tables (%llu bytes of metadata)\n",
                       (unsigned long long)meta_size); goto out; }
    uint32_t *dbuckets = (uint32_t *)tables;
    uint32_t *fbuckets = (uint32_t *)(tables + (size_t)(fhash_off - dhash_off));
    uint8_t *dtab = tables + (size_t)(dmeta_off - dhash_off);
    uint8_t *ftab = tables + (size_t)(fmeta_off - dhash_off);
    for (uint32_t i = 0; i < nbd; i++) dbuckets[i] = EMPTY;
    for (uint32_t i = 0; i < nbf; i++) fbuckets[i] = EMPTY;
    for (uint64_t i = 0; i < nd; i++) {
        Dir *d = dirs[i];
        uint8_t *e = dtab + d->off;
        uint32_t parent = d->parent ? d->parent->off : 0, nl = (uint32_t)strlen(d->name), sib = EMPTY;
        if (d->parent)
            for (int k = 0; k + 1 < d->parent->ndirs; k++)
                if (d->parent->dirs[k] == d) sib = d->parent->dirs[k + 1]->off;
        uint32_t h = name_hash(parent, d->name) % nbd;
        put32(e, parent);
        put32(e + 4, sib);
        put32(e + 8, d->ndirs ? d->dirs[0]->off : EMPTY);
        put32(e + 12, d->nfiles ? d->files[0]->off : EMPTY);
        put32(e + 16, dbuckets[h]);
        put32(e + 20, nl);
        memcpy(e + 0x18, d->name, nl);
        dbuckets[h] = d->off;
    }
    for (uint64_t i = 0; i < nf; i++) {
        File *f = files[i];
        uint8_t *e = ftab + f->off;
        uint32_t nl = (uint32_t)strlen(f->name), sib = EMPTY;
        for (int k = 0; k + 1 < f->parent->nfiles; k++)
            if (f->parent->files[k] == f) sib = f->parent->files[k + 1]->off;
        uint32_t h = name_hash(f->parent->off, f->name) % nbf;
        put32(e, f->parent->off);
        put32(e + 4, sib);
        put64(e + 8, f->data_off);
        put64(e + 16, f->size);
        put32(e + 24, fbuckets[h]);
        put32(e + 28, nl);
        memcpy(e + 0x20, f->name, nl);
        fbuckets[h] = f->off;
    }
    uint8_t hdr[DATA_START] = {0};
    uint64_t hv[10] = {0x50, dhash_off, 4ull * nbd, dmeta_off, dsize, fhash_off, 4ull * nbf, fmeta_off, fsize, DATA_START};
    memcpy(hdr, hv, sizeof hv);
    memcpy(g_hdr, hdr, sizeof hdr);
    g_tables = tables;
    g_tables_off = dhash_off;
    g_tables_size = meta_size;  // the allocated length, not the virtual end offset (see the bounds check in read)
    g_size = fmeta_off + fsize;
    g_files = files;
    g_nfiles = (int)nf;
    g_ready = true;
    tables = NULL;
    files = NULL;
    ok = true;
    LOG("[romfs] %d files, %d folders, image %.1f GB\n", g_nfiles, (int)nd, g_size / 1e9);
out:
    pthread_mutex_unlock(&g_lock);
    if (!ok) {
        // A failure reaching this line without a specific [romfs] message above would be
        // undiagnosable, and that is exactly how the 12.3 GB size guard cost a device run: it bailed
        // out silently.  Report how far the build got and the numbers the later guards compare.
        LOG("[romfs] image build failed: dirs=%llu files=%llu dsize=%u fsize=%u\n",
            (unsigned long long)nd, (unsigned long long)nf, dsize, fsize);
        free_tree(root);
        free(dirs);
        free(files);
        free(tables);
    } else {
        free(dirs);
    }
    return ok;
}

uint64_t romfs_size(void) {
    pthread_mutex_lock(&g_lock);
    uint64_t size = g_ready ? g_size : 0;
    pthread_mutex_unlock(&g_lock);
    return size;
}

// ---- native file descriptors (a small cache: the image has tens of thousands of files)
#define FDC 64
static struct { File *f; SceUID fd; int owner; uint64_t used; } fdc[FDC];
static uint64_t fdc_clock;

// g_lock is held by the caller for the whole lookup and pread: the cached descriptor can never be closed
// by another reader while it is in use, and there is no recursive lock.
static RomfsIoResult read_file(File *f, uint8_t *dst, uint64_t off, uint64_t n) {
    RomfsIoResult res;
    res.status = ROMFS_IO_OK;
    res.native_error = 0;
    res.done = 0;
    romfs_retry_closes();
    int slot = -1, oldest = 0;
    for (int i = 0; i < FDC; i++) {
        if (fdc[i].f == f) { slot = i; break; }
        if (fdc[i].used < fdc[oldest].used) oldest = i;
    }
    if (slot < 0) {
        slot = oldest;
        if (fdc[slot].f) {
            int c = romfs_owner_close(fdc[slot].owner);
            fdc[slot].f = NULL;
            fdc[slot].fd = -1;
            fdc[slot].owner = -1;
            if (c < 0) {
                LOG("[romfs] closing a cached file failed: %d\n", c);
                res.status = ROMFS_IO_ERROR;
                res.native_error = c;
                return res;
            }
        }
        int owner = romfs_owner_reserve(false);
        if (owner < 0) {
            LOG("[romfs] no native owner slot for %s\n", f->path);
            res.status = ROMFS_IO_ERROR;
            return res;
        }
        SceUID fd = romfs_owner_open(owner, f->path);
        if (fd < 0) {
            LOG("[romfs] cannot open %s: %d\n", f->path, fd);
            res.status = ROMFS_IO_ERROR;
            res.native_error = fd;
            return res;
        }
        fdc[slot].f = f;
        fdc[slot].fd = fd;
        fdc[slot].owner = owner;
    }
    fdc[slot].used = ++fdc_clock;
    SceUID fd = fdc[slot].fd;
    while (res.done < n) {
        uint64_t left = n - res.done;
        uint32_t chunk = left > 65536u ? 65536u : (uint32_t)left;
        if (off + res.done > (uint64_t)INT64_MAX) {
            res.status = ROMFS_IO_RANGE;
            return res;
        }
        int r = sceIoPread(fd, dst + (size_t)res.done, chunk, (SceOff)(off + res.done));
        if (r < 0) {
            LOG("[romfs] reading %s: %d\n", f->path, r);
            int c = romfs_owner_close(fdc[slot].owner);
            fdc[slot].f = NULL;
            fdc[slot].fd = -1;
            fdc[slot].owner = -1;
            if (c < 0) LOG("[romfs] closing %s failed: %d\n", f->path, c);
            res.status = ROMFS_IO_ERROR;
            res.native_error = r;
            return res;
        }
        if (r == 0) {
            res.status = ROMFS_IO_SHORT;  // real EOF before the requested bytes, not a native error
            return res;
        }
        res.done += (uint32_t)r;
    }
    return res;
}

static int file_at(uint64_t rel) {  // index of the file whose padded data range holds rel, or -1
    int lo = 0, hi = g_nfiles - 1, best = -1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (g_files[mid]->data_off <= rel) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return best;
}

const char *romfs_file_at(uint64_t off) {
    const char *rpath = NULL;
    pthread_mutex_lock(&g_lock);
    if (g_ready && off >= DATA_START) {
        int i = file_at(off - DATA_START);
        if (i >= 0 && off - DATA_START < g_files[i]->data_off + g_files[i]->size) rpath = g_files[i]->rpath;
    }
    pthread_mutex_unlock(&g_lock);
    return rpath;
}

const char *romfs_host_path(const char *rpath) {
    const char *path = NULL;
    if (!rpath) return NULL;
    while (*rpath == '/') rpath++;
    pthread_mutex_lock(&g_lock);
    if (g_ready)
        for (int i = 0; i < g_nfiles; i++)  // (rare: movies)
            if (!strcasecmp(g_files[i]->rpath, rpath)) { path = g_files[i]->path; break; }
    pthread_mutex_unlock(&g_lock);
    return path;
}

RomfsIoResult romfs_read(uint8_t *dst, uint64_t off, uint64_t size) {
    RomfsIoResult res;
    res.status = ROMFS_IO_STATE;
    res.native_error = 0;
    res.done = 0;
    // ROMFS_IO_ALLOC remains a header enum value but has no producer on this native path.
    if (size && !dst) { res.status = ROMFS_IO_STATE; return res; }
    if (size > (uint64_t)SIZE_MAX) { res.status = ROMFS_IO_STATE; return res; }
    pthread_mutex_lock(&g_lock);
    romfs_retry_closes();
    if (!g_ready) {
        pthread_mutex_unlock(&g_lock);
        return res;
    }
    if (off > g_size || size > g_size - off) {
        res.status = ROMFS_IO_RANGE;
        pthread_mutex_unlock(&g_lock);
        return res;
    }
    res.status = ROMFS_IO_OK;
    while (res.done < size) {
        uint64_t o = off + res.done;
        uint64_t n = size - res.done;
        if (o < DATA_START) {  // header
            if (n > DATA_START - o) n = DATA_START - o;
            memcpy(dst + (size_t)res.done, g_hdr + o, (size_t)n);
        } else if (o >= g_tables_off) {  // tables
            uint64_t rel = o - g_tables_off;
            if (rel > g_tables_size || n > g_tables_size - rel) {
                res.status = ROMFS_IO_RANGE;
                pthread_mutex_unlock(&g_lock);
                return res;
            }
            memcpy(dst + (size_t)res.done, g_tables + (size_t)rel, (size_t)n);
        } else {  // file data (and the padding between files)
            if (o + n > g_tables_off) n = g_tables_off - o;
            uint64_t rel = o - DATA_START;
            int i = file_at(rel);
            File *f = i >= 0 ? g_files[i] : NULL;
            if (f && rel < f->data_off + f->size) {
                uint64_t in = rel - f->data_off, avail = f->size - in;
                if (n > avail) n = avail;
                RomfsIoResult rr = read_file(f, dst + (size_t)res.done, in, n);
                if (rr.status != ROMFS_IO_OK) {
                    res.done += rr.done;
                    res.status = rr.status;
                    res.native_error = rr.native_error;
                    pthread_mutex_unlock(&g_lock);
                    return res;
                }
            } else {  // padding up to the next file
                uint64_t next = i + 1 < g_nfiles ? g_files[i + 1]->data_off : g_tables_off - DATA_START;
                if (rel > next) {
                    res.status = ROMFS_IO_RANGE;
                    pthread_mutex_unlock(&g_lock);
                    return res;
                }
                if (n > next - rel) n = next - rel;  // clamp only this in-image padding segment
                memset(dst + (size_t)res.done, 0, (size_t)n);
            }
        }
        res.done += n;
    }
    pthread_mutex_unlock(&g_lock);
    return res;
}
