// fsp-srv: save data, the SD card and one prepared direct-file asset root backed by native files.
// No RomFS image is built or scanned: the legacy romfs_base field names the real asset directory,
// which the SDK host-filesystem mount reaches through HostFs (cmd 17).  Synthetic-storage commands
// (200/202/203) are still refused with the log line below instead of a silent empty storage.
// Native I/O is the VitaSDK's sceIo interface (64-bit SceOff; SceUID 0 is a valid descriptor); a guest
// buffer is only ever reached through mhgu_aot_read/write, never cast to a host pointer.
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <psp2/io/devctl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2common/kernel/iofilemgr.h>

#include "hle.h"
#include "ipc.h"
#include "trace.h"

#define FS_PATH_NOT_FOUND MAKE_RESULT(2, 1)
#define FS_PATH_EXISTS MAKE_RESULT(2, 2)
#define FS_NOT_EMPTY MAKE_RESULT(2, 8)
#define FS_IO_ERROR MAKE_RESULT(2, 4000)
// The baseline's cmd 202 answer (references/MHGURecomp/runtime/services/fs.c:464) is exactly this kernel NotFound.
#define FS_KERNEL_NOT_FOUND MAKE_RESULT(2, 1001)
#define FS_INVALID_ARG MAKE_RESULT(2, 6001)

#define FS_ROOT_MAX 1024

// The bounded counters of the IFile lock trace in file() and of the allocation probe (fs.c's own budget).
static unsigned g_file_trace_in, g_file_trace_locked, g_fs_alloc_trace;
#define FS_PATH_MAX 2048
#define FS_IO_CHUNK 65536u
#define TMP_EXT ".mhgu-tmp"
#define COMMIT_EXT ".mhgu-commit"
#define MAX_PENDING 16
#define MAX_CLOSE_PENDING 64  // active + pending native owners share one fixed table
#define MAX_JOURNAL_ROOTS 8
#define RECOVER_MAX_DEPTH 32

// One log line per interface/command, mirroring am_note in am.c: the first sight of a pair logs one
// line, later calls stay silent. The neutral all-zero answer is the reference's "nothing to report"
// value, not a claim that the command is implemented. The 64-entry table is the bound; a pair that
// arrives after it is full is silent.
typedef struct { uint32_t cmd; const char *iface; } FsSeen;
#define FS_SEEN_MAX 64
static FsSeen g_fs_seen[FS_SEEN_MAX];
static int g_fs_seen_n;

static void fs_note(const char *iface, uint32_t cmd) {
    for (int i = 0; i < g_fs_seen_n; i++)
        if (g_fs_seen[i].cmd == cmd && strcmp(g_fs_seen[i].iface, iface) == 0) return;
    if (g_fs_seen_n < FS_SEEN_MAX) {
        g_fs_seen[g_fs_seen_n].cmd = cmd;
        g_fs_seen[g_fs_seen_n].iface = iface;
        g_fs_seen_n++;
    } else {
        return;  // the bound is the contract: a new pair that no longer fits is not logged
    }
    LOG("[fs] %s cmd %u: neutral all-zero answer\n", iface, (unsigned)cmd);
}

// Checked scalar access to the request payload and the response buffer: memcpy, never an unaligned
// direct cast, and every access is bounded by the declared window (the 0x200-byte response data area).
static bool req_read(IpcReq *req, uint32_t off, void *out, uint32_t n) {
    if (!req || !out || off > req->data_size || n > req->data_size - off) return false;
    if (n) memcpy(out, req->data + off, n);
    return true;
}
static bool req_u8(IpcReq *req, uint32_t off, uint8_t *v) { return req_read(req, off, v, 1); }
static bool req_u32(IpcReq *req, uint32_t off, uint32_t *v) { return req_read(req, off, v, 4); }
static bool req_u64(IpcReq *req, uint32_t off, uint64_t *v) { return req_read(req, off, v, 8); }
static bool req_i64(IpcReq *req, uint32_t off, int64_t *v) { return req_read(req, off, v, 8); }

static bool resp_put(IpcResp *resp, uint32_t off, const void *src, uint32_t n) {
    if (!resp || !src || off > (uint32_t)sizeof resp->data || n > (uint32_t)sizeof resp->data - off) return false;
    if (n) memcpy(resp->data + off, src, n);
    resp_size(resp, off + n);
    return true;
}
static bool resp_u32(IpcResp *resp, uint32_t off, uint32_t v) { return resp_put(resp, off, &v, 4); }
static bool resp_i64(IpcResp *resp, uint32_t off, int64_t v) { return resp_put(resp, off, &v, 8); }

// Guest buffers only through the real bridge; a failure is a real error, never a zero fill.
static bool guest_read(uint32_t addr, uint32_t n, void *dst) {
    mhgu_aot_result r = mhgu_aot_read(addr, n, dst);
    if (r.status != MHGU_AOT_OK) {
        LOG("[fs] guest read %08x+%x failed: status %d\n", addr, n, (int)r.status);
        return false;
    }
    return true;
}
static bool guest_write(uint32_t addr, uint32_t n, const void *src) {
    mhgu_aot_result r = mhgu_aot_write(addr, n, src);
    if (r.status != MHGU_AOT_OK) {
        LOG("[fs] guest write %08x+%x failed: status %d\n", addr, n, (int)r.status);
        return false;
    }
    return true;
}

// ------------------------------------------------------------------ native host-directory filesystem
// Save data is transactional: changes become real at Commit, and an unmount without one discards only
// this mount's own temp files.  A created file is written as <name>.mhgu-tmp beside it, a deleted one is
// only marked, and Commit applies them.  The commit point is the rename to <name>.mhgu-commit (complete
// data); its content is then copied over the real file in place and it is deleted.  At the first mount of
// a folder a leftover .mhgu-commit is applied and a leftover .mhgu-tmp is deleted.  Every step uses a real
// sceIo call and its real result; the SD card file system has no commit and writes directly.
typedef struct { char path[FS_PATH_MAX]; bool deleted, created; } Pending;
typedef struct ClosePending ClosePending;
typedef struct HostFs HostFs;
struct HostFs {
    char root[FS_ROOT_MAX];
    bool journal, journal_started, readonly, closed;
    int npending, refs, open_tmp;
    Pending pending[MAX_PENDING];
    ClosePending *owner_rec;  // the mount's own fixed owner slot, reserved before construction
    pthread_mutex_t lock;
};
typedef struct {
    SceUID fd;              // a real sceIo UID; 0 is valid, so "open" is a separate flag
    bool open, tmp;
    uint32_t mode;
    char path[FS_PATH_MAX];
    HostFs *owner;
    ClosePending *close_owner;  // reserved before sceIoOpen; never allocated at close time
    pthread_mutex_t lock;
} HostFile;
typedef struct {
    SceUID fd;
    bool open;
    char path[FS_PATH_MAX];
    int mode;
    HostFs *owner;
    ClosePending *close_owner;
    pthread_mutex_t lock;
} HostDir;

static void fs_discard(HostFs *fs);
static bool recover_marker(const char *path);
static ClosePending *owner_reserve(bool isdir, const char *path);
static SceUID owned_open(ClosePending *o, const char *path, int flags, int mode);
static SceUID owned_dopen(ClosePending *o, const char *path);
static int owned_close(ClosePending *o, const char *what);
static void owner_release(ClosePending *o);

static size_t name_len(const char *s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) n++;
    return n;
}
static bool ends_with(const char *s, const char *suffix) {
    size_t n = strlen(s), e = strlen(suffix);
    return n >= e && !strncasecmp(s + n - e, suffix, e);
}

// A native root is a device-absolute path ("ux0:/..."), normalized to single '/', with no "." or "..".
static bool canon_root(const char *in, char *out, size_t n) {
    if (!in || !out || n == 0) return false;
    size_t len = strlen(in);
    if (len == 0 || len >= n) return false;
    const char *colon = strchr(in, ':');
    if (!colon || colon == in || colon[1] != '/' || strchr(colon + 1, ':')) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c == '\\' || c < 0x20 || c == 0x7f) return false;
    }
    size_t w = 0;
    for (size_t i = 0; i < len;) {
        if (in[i] == '/') {
            while (i < len && in[i] == '/') i++;
            if (i == len) break;
            out[w++] = '/';
        } else {
            size_t start = i;
            while (i < len && in[i] != '/') i++;
            size_t clen = i - start;
            if ((clen == 1 && in[start] == '.') || (clen == 2 && in[start] == '.' && in[start + 1] == '.')) return false;
            if (w + clen >= n) return false;
            memcpy(out + w, in + start, clen);
            w += clen;
        }
    }
    if (w == 0 || w >= n) return false;
    out[w] = 0;
    return true;
}

// A guest path is relative under the mount root: no device, no '\\', no "."/"..", and no private
// transaction suffix (a guest may not address the .mhgu-tmp/.mhgu-commit names directly).
static bool guest_rel_path(char *inout) {
    if (!inout || !*inout) return false;
    size_t len = strlen(inout);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)inout[i];
        if (c == '\\' || c == ':' || c < 0x20 || c == 0x7f) return false;
    }
    size_t w = 0;
    for (size_t i = 0; i < len;) {
        if (inout[i] == '/') {
            while (i < len && inout[i] == '/') i++;
            if (i == len) break;
            inout[w++] = '/';
        } else {
            size_t start = i;
            while (i < len && inout[i] != '/') i++;
            size_t clen = i - start;
            if ((clen == 1 && inout[start] == '.') || (clen == 2 && inout[start] == '.' && inout[start + 1] == '.')) return false;
            if (w + clen > len) return false;
            memmove(inout + w, inout + start, clen);
            w += clen;
        }
    }
    if (w == 0) return false;
    inout[w] = 0;
    return !ends_with(inout, TMP_EXT) && !ends_with(inout, COMMIT_EXT);
}

static bool read_guest_path(IpcReq *req, int i, char *out, size_t n) {
    IpcBuf *b = i < req->nx ? &req->x[i] : i < req->na ? &req->a[i] : NULL;
    if (!b || b->addr > UINT32_MAX || b->size == 0 || b->size > UINT32_MAX) return false;
    size_t span = (size_t)b->size;
    size_t want = span < n ? span : n;
    if (want == 0) return false;
    if (!guest_read((uint32_t)b->addr, (uint32_t)want, out)) return false;
    size_t len = name_len(out, want);
    if (len == want || len == 0) return false;  // no NUL inside the declared span
    out[len] = 0;
    return true;
}
static bool guest_path_arg(IpcReq *req, int i, char *out, size_t n) {
    if (n == 0 || !read_guest_path(req, i, out, n)) return false;
    /* The SDK queries the parent of save:/system before creating it.
     * A sole slash is the mounted directory. Keep empty paths, private
     * names and every modifying operation subject to the original rules. */
    if (i == 0 && (req->cmd == 7u || req->cmd == 9u) && !strcmp(out, "/"))
        return true;
    return guest_rel_path(out);
}
static bool join_path(const char *root, const char *rel, char *out, size_t n) {
    int r = snprintf(out, n, "%s%s%s", root, rel[0] == '/' ? "" : "/", rel);
    return r >= 0 && (size_t)r < n;
}

static bool ensure_dir(const char *path) {
    SceIoStat st;
    memset(&st, 0, sizeof st);
    if (sceIoGetstat(path, &st) == 0) return SCE_S_ISDIR(st.st_mode) != 0;
    if (sceIoMkdir(path, 0777) == 0) return true;
    memset(&st, 0, sizeof st);
    return sceIoGetstat(path, &st) == 0 && SCE_S_ISDIR(st.st_mode) != 0;
}
static bool file_exists(const char *path) {
    SceIoStat st;
    memset(&st, 0, sizeof st);
    return sceIoGetstat(path, &st) == 0;
}

// 1 = state known (present/isdir filled), 0 = could not determine.  A failed stat is not automatically
// "not found": the parent directory is listed to distinguish an absent name from an I/O failure.
static int path_state(const char *path, bool *present, bool *isdir) {
    SceIoStat st;
    memset(&st, 0, sizeof st);
    if (sceIoGetstat(path, &st) == 0) {
        *present = true;
        *isdir = SCE_S_ISDIR(st.st_mode) != 0;
        return 1;
    }
    const char *slash = strrchr(path, '/');
    if (!slash || slash == path) return 0;
    size_t plen = (size_t)(slash - path);
    char parent[FS_PATH_MAX];
    if (plen >= sizeof parent) return 0;
    memcpy(parent, path, plen);
    parent[plen] = 0;
    const char *base = slash + 1;
    ClosePending *o = owner_reserve(true, parent);
    if (!o) return 0;
    SceUID d = owned_dopen(o, parent);
    if (d < 0) return 0;
    bool found = false, dir = false;
    for (;;) {
        SceIoDirent ent;
        memset(&ent, 0, sizeof ent);
        int r = sceIoDread(d, &ent);
        if (r < 0) { owned_close(o, "stat directory"); return 0; }
        if (r == 0) break;
        size_t nl = name_len(ent.d_name, sizeof ent.d_name);
        if (nl >= sizeof ent.d_name) { owned_close(o, "stat directory"); return 0; }
        if (nl == strlen(base) && !memcmp(ent.d_name, base, nl)) {
            found = true;
            dir = SCE_S_ISDIR(ent.d_stat.st_mode) != 0;
            break;
        }
    }
    if (owned_close(o, "stat directory") < 0) return 0;
    *present = found;
    *isdir = dir;
    return 1;
}
static uint32_t result_for_failed_open(const char *path, int error) {
    // sceIo reports errno in the low word with the 0x8001 facility.
    // A missing parent also makes a directory scan fail. Preserve the
    // original ENOENT/ENOTDIR as Switch PathNotFound in both cases.
    if ((uint32_t)error == 0x80010002u || (uint32_t)error == 0x80010014u)
        return FS_PATH_NOT_FOUND;
    bool present = false, isdir = false;
    if (path_state(path, &present, &isdir) == 1 && !present) return FS_PATH_NOT_FOUND;
    return FS_IO_ERROR;
}
static uint32_t result_for_failed_create(const char *path) {
    bool present = false, isdir = false;
    if (path_state(path, &present, &isdir) == 1 && present) return FS_PATH_EXISTS;
    return FS_IO_ERROR;
}
static uint32_t result_for_failed_delete(const char *path) {
    bool present = false, isdir = false;
    if (path_state(path, &present, &isdir) == 1 && !present) return FS_PATH_NOT_FOUND;
    return FS_IO_ERROR;
}
static uint32_t result_for_failed_rename(const char *from, const char *to) {
    bool present = false, isdir = false;
    if (path_state(from, &present, &isdir) == 1 && !present) return FS_PATH_NOT_FOUND;
    if (path_state(to, &present, &isdir) == 1 && present) return FS_PATH_EXISTS;
    return FS_IO_ERROR;
}
static uint32_t result_for_failed_rmdir(const char *path) {
    bool present = false, isdir = false;
    if (path_state(path, &present, &isdir) != 1) return FS_IO_ERROR;
    if (!present) return FS_PATH_NOT_FOUND;
    if (!isdir) return FS_IO_ERROR;
    ClosePending *o = owner_reserve(true, path);
    if (!o) return FS_IO_ERROR;
    SceUID d = owned_dopen(o, path);
    if (d >= 0) {
        bool any = false;
        for (;;) {
            SceIoDirent ent;
            memset(&ent, 0, sizeof ent);
            int r = sceIoDread(d, &ent);
            if (r < 0) { owned_close(o, "rmdir directory"); return FS_IO_ERROR; }
            if (r == 0) break;
            size_t nl = name_len(ent.d_name, sizeof ent.d_name);
            if (nl >= sizeof ent.d_name) { owned_close(o, "rmdir directory"); return FS_IO_ERROR; }
            if (nl == 0 || !strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) continue;
            any = true;
            break;
        }
        if (owned_close(o, "rmdir directory") < 0) return FS_IO_ERROR;
        if (any) return FS_NOT_EMPTY;
    }
    return FS_IO_ERROR;
}
static bool device_of(const char *root, char *out, size_t n) {
    const char *colon = strchr(root, ':');
    if (!colon) return false;
    size_t len = (size_t)(colon - root) + 1;
    if (len == 1 || len >= n) return false;
    memcpy(out, root, len);
    out[len] = 0;
    return true;
}

// Active journal roots: two live journal mounts of the same native root would race recovery and commit.
// The comparison follows the FAT/exFAT case-insensitive namespace; the owner is released only after all
// children and pending close owners are gone.
static pthread_mutex_t g_journal_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { bool used; char root[FS_ROOT_MAX]; } g_journal_roots[MAX_JOURNAL_ROOTS];

static bool journal_begin(const char *root) {
    pthread_mutex_lock(&g_journal_lock);
    int slot = -1;
    for (int i = 0; i < MAX_JOURNAL_ROOTS; i++) {
        if (!g_journal_roots[i].used) { if (slot < 0) slot = i; continue; }
        if (!strcasecmp(g_journal_roots[i].root, root)) {
            pthread_mutex_unlock(&g_journal_lock);
            LOG("[fs] %s: a journal mount of this root is already live\n", root);
            return false;
        }
    }
    if (slot < 0) {
        pthread_mutex_unlock(&g_journal_lock);
        LOG("[fs] %s: no journal-root owner slot is free\n", root);
        return false;
    }
    int w = snprintf(g_journal_roots[slot].root, sizeof g_journal_roots[slot].root, "%s", root);
    if (w < 0 || (size_t)w >= sizeof g_journal_roots[slot].root) {
        pthread_mutex_unlock(&g_journal_lock);
        return false;
    }
    g_journal_roots[slot].used = true;
    pthread_mutex_unlock(&g_journal_lock);
    return true;
}
static void journal_end(const char *root, bool keep) {
    if (keep) return;
    pthread_mutex_lock(&g_journal_lock);
    for (int i = 0; i < MAX_JOURNAL_ROOTS; i++)
        if (g_journal_roots[i].used && !strcasecmp(g_journal_roots[i].root, root)) {
            g_journal_roots[i].used = false;
            break;
        }
    pthread_mutex_unlock(&g_journal_lock);
}

// One fixed table owns every native descriptor/directory from before its open until its close and
// mutex disposal complete.  A slot is reserved before the native open, so a full table is an error
// before any UID exists, never a lost descriptor.  Retries only touch slots already marked pending.
struct ClosePending {
    bool used, isdir, pending, closing;
    SceUID fd;                  // -1: no native descriptor; 0 is a valid UID
    HostFile *file;
    HostDir *dir;
    HostFs *mount;
    char path[FS_PATH_MAX + 16];
};
static pthread_mutex_t g_close_lock = PTHREAD_MUTEX_INITIALIZER;
static ClosePending g_close_pending[MAX_CLOSE_PENDING];

static ClosePending *close_pending_alloc_locked(void) {
    for (int i = 0; i < MAX_CLOSE_PENDING; i++)
        if (!g_close_pending[i].used) {
            memset(&g_close_pending[i], 0, sizeof g_close_pending[i]);
            g_close_pending[i].used = true;
            g_close_pending[i].fd = -1;
            return &g_close_pending[i];
        }
    return NULL;
}
// A slot is taken before the native open, so an open can never race a later close owner.  The slot
// lives through active/opening, pending close, and only becomes free after the owner is fully retired.
static ClosePending *owner_reserve(bool isdir, const char *path) {
    ClosePending *p;
    if (!path) return NULL;
    pthread_mutex_lock(&g_close_lock);
    p = close_pending_alloc_locked();
    if (p) {
        int w = snprintf(p->path, sizeof p->path, "%s", path);
        if (w < 0 || (size_t)w >= sizeof p->path) {
            p->used = false;
            p = NULL;
        } else {
            p->isdir = isdir;
        }
    }
    pthread_mutex_unlock(&g_close_lock);
    if (!p) LOG("[fs] no native owner slot for %s\n", path);
    return p;
}
static void owner_release(ClosePending *p) {
    if (!p) return;
    pthread_mutex_lock(&g_close_lock);
    p->used = false;
    p->pending = false;
    p->closing = false;
    p->fd = -1;
    p->file = NULL;
    p->dir = NULL;
    p->mount = NULL;
    pthread_mutex_unlock(&g_close_lock);
}
// closing is claimed for the whole close/finalize sequence, so a concurrent retry can never close the
// same UID twice.  A pending-only claim is the only thing retry_failed_closes will ever take.
static bool owner_take(ClosePending *p, bool pending_only) {
    bool ok;
    if (!p) return false;
    pthread_mutex_lock(&g_close_lock);
    ok = p->used && !p->closing && (pending_only ? p->pending : !p->pending);
    if (ok) p->closing = true;
    pthread_mutex_unlock(&g_close_lock);
    return ok;
}
static void owner_unclaim(ClosePending *p) {
    if (!p) return;
    pthread_mutex_lock(&g_close_lock);
    p->closing = false;
    pthread_mutex_unlock(&g_close_lock);
}
static SceUID owned_open(ClosePending *o, const char *path, int flags, int mode) {
    SceUID fd;
    if (!o) return -1;
    fd = sceIoOpen(path, flags, mode);
    if (fd < 0) { owner_release(o); return fd; }
    pthread_mutex_lock(&g_close_lock);
    o->fd = fd;
    pthread_mutex_unlock(&g_close_lock);
    return fd;
}
static SceUID owned_dopen(ClosePending *o, const char *path) {
    SceUID fd;
    if (!o) return -1;
    fd = sceIoDopen(path);
    if (fd < 0) { owner_release(o); return fd; }
    pthread_mutex_lock(&g_close_lock);
    o->fd = fd;
    pthread_mutex_unlock(&g_close_lock);
    return fd;
}
// The caller has already claimed the slot with owner_take; closing stays set across the native close.
static int owner_close_native(ClosePending *o) {
    SceUID fd;
    bool isdir;
    int r;
    pthread_mutex_lock(&g_close_lock);
    fd = o->fd;
    isdir = o->isdir;
    pthread_mutex_unlock(&g_close_lock);
    if (fd < 0) return 0;
    r = isdir ? sceIoDclose(fd) : sceIoClose(fd);
    pthread_mutex_lock(&g_close_lock);
    if (r < 0) o->pending = true;
    else o->fd = -1;
    pthread_mutex_unlock(&g_close_lock);
    return r;
}
static int owned_close(ClosePending *o, const char *what) {
    int r;
    if (!o || !owner_take(o, false)) return 0;
    r = owner_close_native(o);
    if (r < 0) {
        LOG("[fs] %s close %s (fd %d) failed: %d; the UID stays tracked\n", what, o->path, o->fd, r);
        owner_unclaim(o);
        return r;
    }
    owner_release(o);
    return 0;
}

// Copies src over dst in place and really flushes dst; a failure keeps src intact for recovery.
static bool copy_over(const char *src, const char *dst) {
    ClosePending *oi = owner_reserve(false, src);
    ClosePending *oo = owner_reserve(false, dst);
    if (!oi || !oo) {
        owner_release(oi);
        owner_release(oo);
        LOG("[fs] no native owner slot for copying %s\n", src);
        return false;
    }
    uint8_t *buf = malloc(FS_IO_CHUNK);
    if (!buf) { LOG("[fs] out of memory copying %s\n", src); owner_release(oi); owner_release(oo); return false; }
    SceUID in = owned_open(oi, src, SCE_O_RDONLY, 0);
    if (in < 0) { LOG("[fs] open %s: %d\n", src, in); owner_release(oo); free(buf); return false; }
    SceUID out = owned_open(oo, dst, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (out < 0) {
        LOG("[fs] open %s: %d\n", dst, out);
        owned_close(oi, "copy source");
        free(buf);
        return false;
    }
    bool ok = true;
    int64_t off = 0;
    while (ok) {
        int r = sceIoPread(in, buf, FS_IO_CHUNK, (SceOff)off);
        if (r < 0) { LOG("[fs] read %s: %d\n", src, r); ok = false; break; }
        if (r == 0) break;
        if (off > INT64_MAX - r) { ok = false; break; }
        int done = 0;
        while (done < r) {
            int w = sceIoPwrite(out, buf + done, (SceSize)(r - done), (SceOff)(off + done));
            if (w <= 0) { LOG("[fs] write %s: %d\n", dst, w); ok = false; break; }
            done += w;
        }
        off += r;
    }
    if (sceIoSyncByFd(out, 0) < 0) { LOG("[fs] sync %s failed\n", dst); ok = false; }
    if (owned_close(oi, "copy source") < 0) ok = false;
    if (owned_close(oo, "copy destination") < 0) ok = false;
    free(buf);
    return ok;
}
static bool sync_file(const char *path) {
    ClosePending *o = owner_reserve(false, path);
    if (!o) { LOG("[fs] no native owner slot for syncing %s\n", path); return false; }
    /* sceIoSyncByFd needs write access. Reopen only the existing journal
     * image and preserve all bytes written by the game before Commit. */
    SceUID fd = owned_open(o, path, SCE_O_RDWR, 0);
    if (fd < 0) { LOG("[fs] open %s for sync: %d\n", path, fd); return false; }
    int sr = sceIoSyncByFd(fd, 0);
    int cr = owned_close(o, "sync file");
    if (sr < 0) LOG("[fs] sync %s: %d\n", path, sr);
    return sr >= 0 && cr >= 0;
}

static bool hostfs_ref_locked(HostFs *fs) {
    if (fs->closed) return false;
    fs->refs++;
    return true;
}
static void hostfs_finalize(HostFs *fs) {
    ClosePending *o = fs->owner_rec;
    if (fs->npending) LOG("[fs] %s unmounted without a commit: %d change(s) dropped\n", fs->root, fs->npending);
    fs_discard(fs);
    if (pthread_mutex_destroy(&fs->lock) != 0) {
        LOG("[fs] %s: native mutex destroy failed; keeping the mount owner\n", fs->root);
        if (o) {
            pthread_mutex_lock(&g_close_lock);
            o->pending = true;
            o->closing = false;
            o->mount = fs;
            pthread_mutex_unlock(&g_close_lock);
        }
        return;
    }
    if (fs->journal_started) journal_end(fs->root, false);
    if (o) owner_release(o);
    free(fs);
}
static void hostfs_release(HostFs *fs) {
    pthread_mutex_lock(&fs->lock);
    if (fs->refs <= 0) {
        pthread_mutex_unlock(&fs->lock);
        LOG("[fs] %s: owner reference underflow\n", fs->root);
        return;
    }
    int left = --fs->refs;
    pthread_mutex_unlock(&fs->lock);
    if (left == 0) hostfs_finalize(fs);
}

// A later FS activity retries only owners already marked pending; a live descriptor or a close in
// progress is never touched.  Native closes and mutex destroys run outside g_close_lock.
static void retry_failed_closes(void) {
    for (int i = 0; i < MAX_CLOSE_PENDING; i++) {
        ClosePending *p = &g_close_pending[i];
        SceUID fd;
        bool isdir, was_tmp = false;
        HostFile *file;
        HostDir *dir;
        HostFs *mount;
        if (!owner_take(p, true)) continue;
        pthread_mutex_lock(&g_close_lock);
        fd = p->fd;
        isdir = p->isdir;
        file = p->file;
        dir = p->dir;
        mount = p->mount;
        pthread_mutex_unlock(&g_close_lock);
        if (fd >= 0) {
            int r = isdir ? sceIoDclose(fd) : sceIoClose(fd);
            pthread_mutex_lock(&g_close_lock);
            if (r < 0) {
                p->pending = true;
            } else {
                p->fd = -1;
                if (file && file->open) {
                    file->open = false;
                    was_tmp = file->tmp;
                } else if (dir) {
                    dir->open = false;
                }
            }
            pthread_mutex_unlock(&g_close_lock);
            if (r < 0) {
                LOG("[fs] %s: retry close (fd %d) failed: %d\n", p->path, fd, r);
                owner_unclaim(p);
                continue;
            }
        }
        if (was_tmp && file) {
            pthread_mutex_lock(&file->owner->lock);
            if (file->owner->open_tmp > 0) file->owner->open_tmp--;
            pthread_mutex_unlock(&file->owner->lock);
        }
        if (mount) {
            if (pthread_mutex_destroy(&mount->lock) != 0) {
                LOG("[fs] %s: mount mutex destroy is still failing; keeping the owner\n", p->path);
                owner_unclaim(p);
                continue;
            }
            if (mount->journal_started) journal_end(mount->root, false);
            owner_release(p);
            free(mount);
        } else if (file) {
            HostFs *owner = file->owner;
            if (pthread_mutex_destroy(&file->lock) != 0) {
                LOG("[fs] %s: file mutex destroy is still failing; keeping the owner\n", p->path);
                owner_unclaim(p);
                continue;
            }
            owner_release(p);
            hostfs_release(owner);
            free(file);
        } else if (dir) {
            HostFs *owner = dir->owner;
            if (pthread_mutex_destroy(&dir->lock) != 0) {
                LOG("[fs] %s: directory mutex destroy is still failing; keeping the owner\n", p->path);
                owner_unclaim(p);
                continue;
            }
            owner_release(p);
            hostfs_release(owner);
            free(dir);
        } else {
            owner_release(p);
        }
    }
}
static void hostfs_close(Service *s) {
    HostFs *fs = s->state;
    pthread_mutex_lock(&fs->lock);
    if (fs->closed || fs->refs <= 0) {
        pthread_mutex_unlock(&fs->lock);
        LOG("[fs] %s: duplicate mount close or owner reference underflow\n", fs->root);
        return;
    }
    fs->closed = true;
    int left = --fs->refs;
    pthread_mutex_unlock(&fs->lock);
    if (left == 0) hostfs_finalize(fs);
}

static Pending *pending_find(HostFs *fs, const char *p) {
    for (int i = 0; i < fs->npending; i++)
        if (!strcmp(fs->pending[i].path, p)) return &fs->pending[i];
    return NULL;
}
static Pending *pending_add(HostFs *fs, const char *p) {
    Pending *q = pending_find(fs, p);
    if (q) return q;
    if (fs->npending == MAX_PENDING) {
        LOG("[fs] %s: too many changes before a commit\n", p);
        return NULL;
    }
    q = &fs->pending[fs->npending];
    memset(q, 0, sizeof *q);
    int r = snprintf(q->path, sizeof q->path, "%s", p);
    if (r < 0 || (size_t)r >= sizeof q->path) return NULL;
    fs->npending++;
    return q;
}
static void pending_remove(HostFs *fs, Pending *q) {
    int i;
    if (!fs || !q) return;
    for (i = 0; i < fs->npending; i++) if (&fs->pending[i] == q) break;
    if (i == fs->npending) return;
    for (; i + 1 < fs->npending; i++) fs->pending[i] = fs->pending[i + 1];
    fs->npending--;
}
static bool tmp_path(const char *p, const char *ext, char *out, size_t n) {
    int r = snprintf(out, n, "%s%s", p, ext);
    return r >= 0 && (size_t)r < n;
}

static bool commit_created(const char *path, const char *tmp, const char *com, bool *drop) {
    bool has_com = false, has_tmp = false, isdir = false;
    *drop = false;
    if (path_state(com, &has_com, &isdir) != 1) {
        LOG("[fs] commit %s: cannot stat %s\n", path, com);
        return false;
    }
    if (path_state(tmp, &has_tmp, &isdir) != 1) {
        LOG("[fs] commit %s: cannot stat %s\n", path, tmp);
        return false;
    }
    if (has_com) {
        LOG("[fs] commit %s: applying the complete marker %s\n", path, com);
        if (!copy_over(com, path)) {
            LOG("[fs] commit %s: copy failed; complete data stays in %s\n", path, com);
            return false;
        }
        if (sceIoRemove(com) < 0) {
            LOG("[fs] commit %s: removing %s failed; it will be applied again\n", path, com);
            return false;
        }
    }
    if (!has_tmp) {
        if (has_com) { *drop = true; return true; }
        LOG("[fs] commit %s: no temp data; dropping the stale pending entry\n", path);
        *drop = true;
        return false;
    }
    if (!sync_file(tmp)) { LOG("[fs] commit %s: sync failed; data stays in %s\n", path, tmp); return false; }
    if (sceIoRename(tmp, com) < 0) {
        LOG("[fs] commit %s: publishing %s failed; data stays in %s\n", path, com, tmp);
        return false;
    }
    if (!copy_over(com, path)) {
        LOG("[fs] commit %s: copy failed; complete data stays in %s\n", path, com);
        return false;
    }
    if (sceIoRemove(com) < 0) {
        LOG("[fs] commit %s: removing %s failed; complete data stays in the marker\n", path, com);
        return false;
    }
    *drop = true;
    return true;
}
static bool commit_deleted(const char *path) {
    // A prior commit may have reached a complete marker and then failed to apply or clean it up.
    // Finish that old committed image first; only then is it safe to delete the real file.
    if (!recover_marker(path)) {
        LOG("[fs] commit: cannot resolve the previous marker for %s\n", path);
        return false;
    }
    if (sceIoRemove(path) >= 0) return true;
    bool present = false, isdir = false;
    if (path_state(path, &present, &isdir) != 1) {
        LOG("[fs] commit: cannot stat %s after a failed delete\n", path);
        return false;
    }
    if (!present) return true;
    LOG("[fs] commit: deleting %s failed\n", path);
    return false;
}
static bool fs_commit_locked(HostFs *fs) {
    if (fs->readonly) { LOG("[fs] %s: readonly mount refuses Commit\n", fs->root); return false; }
    if (fs->open_tmp != 0) {
        LOG("[fs] %s: Commit refused while %d temp IFile(s) are open\n", fs->root, fs->open_tmp);
        return false;
    }
    bool all = true;
    int keep = 0;
    for (int i = 0; i < fs->npending; i++) {
        Pending *q = &fs->pending[i];
        char tmp[FS_PATH_MAX + 16], com[FS_PATH_MAX + 16];
        bool drop = false;
        bool ok = tmp_path(q->path, TMP_EXT, tmp, sizeof tmp) &&
                  tmp_path(q->path, COMMIT_EXT, com, sizeof com);
        if (!ok) {
            LOG("[fs] commit %s: path too long\n", q->path);
        } else if (q->created) {
            ok = commit_created(q->path, tmp, com, &drop);
        } else if (q->deleted) {
            ok = commit_deleted(q->path);
            drop = ok;
        } else {
            LOG("[fs] commit %s: pending entry has no operation\n", q->path);
            drop = true;
            ok = false;
        }
        if (!ok) all = false;
        if (drop) continue;
        if (keep != i) fs->pending[keep] = *q;
        keep++;
    }
    fs->npending = keep;
    return all;
}

static bool recover_marker(const char *path) {
    char tmp[FS_PATH_MAX + 16], com[FS_PATH_MAX + 16];
    bool present = false, isdir = false;
    if (!tmp_path(path, TMP_EXT, tmp, sizeof tmp) ||
        !tmp_path(path, COMMIT_EXT, com, sizeof com)) return false;
    if (path_state(com, &present, &isdir) != 1) return false;
    if (present) {
        if (!copy_over(com, path)) { LOG("[fs] %s: cannot finish the marker %s\n", path, com); return false; }
        if (sceIoRemove(com) < 0) { LOG("[fs] %s: cannot remove %s\n", path, com); return false; }
        LOG("[fs] %s: finished an interrupted save\n", path);
    }
    if (path_state(tmp, &present, &isdir) != 1) return false;
    if (present) {
        if (sceIoRemove(tmp) < 0 && file_exists(tmp)) {
            LOG("[fs] %s: cannot remove the orphan temp %s\n", path, tmp);
            return false;
        }
        LOG("[fs] %s: removed an orphan temp\n", path);
    }
    return true;
}

// Unmounted without a commit: remove only this mount's own never-committed temp files.  A .mhgu-commit
// is left alone: it is the complete marker a recovery applies, never something to delete.
static void fs_discard(HostFs *fs) {
    for (int i = 0; i < fs->npending; i++) {
        if (!fs->pending[i].created) continue;
        char tmp[FS_PATH_MAX + 16];
        if (!tmp_path(fs->pending[i].path, TMP_EXT, tmp, sizeof tmp)) continue;
        if (sceIoRemove(tmp) < 0 && file_exists(tmp)) LOG("[fs] %s: removing %s failed\n", fs->root, tmp);
    }
    fs->npending = 0;
}

// Every journal mount scans its whole tree: finish interrupted commits and drop never-committed temp files
// at every depth.  The scan is bounded; a failed marker fails the mount, so a later mount retries instead
// of a process-lifetime cache hiding a leftover marker.
static pthread_mutex_t g_recover_lock = PTHREAD_MUTEX_INITIALIZER;

static bool recover_dir(const char *dir, int depth) {
    if (depth > RECOVER_MAX_DEPTH) { LOG("[fs] recovery %s: depth limit\n", dir); return false; }
    ClosePending *o = owner_reserve(true, dir);
    if (!o) { LOG("[fs] recovery %s: no native owner slot\n", dir); return false; }
    SceUID d = owned_dopen(o, dir);
    if (d < 0) { LOG("[fs] cannot open %s for recovery: %d\n", dir, d); return false; }
    bool ok = true;
    for (;;) {
        SceIoDirent ent;
        memset(&ent, 0, sizeof ent);
        int r = sceIoDread(d, &ent);
        if (r < 0) { LOG("[fs] recovery readdir %s: %d\n", dir, r); ok = false; break; }
        if (r == 0) break;
        size_t nl = name_len(ent.d_name, sizeof ent.d_name);
        if (nl >= sizeof ent.d_name) { LOG("[fs] recovery %s: entry without NUL\n", dir); ok = false; break; }
        if (nl == 0 || !strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) continue;
        char p[FS_PATH_MAX + 16], real[FS_PATH_MAX];
        int pr = snprintf(p, sizeof p, "%s/%s", dir, ent.d_name);
        if (pr < 0 || (size_t)pr >= sizeof p) { ok = false; break; }
        bool is_com = ends_with(ent.d_name, COMMIT_EXT);
        if (is_com || ends_with(ent.d_name, TMP_EXT)) {
            const char *ext = is_com ? COMMIT_EXT : TMP_EXT;
            size_t plen = strlen(p), elen = strlen(ext);
            if (plen <= elen || plen - elen >= sizeof real) { ok = false; break; }
            memcpy(real, p, plen - elen);
            real[plen - elen] = 0;
            if (!recover_marker(real)) { LOG("[fs] %s: recovery failed\n", real); ok = false; break; }
        } else if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            if (!recover_dir(p, depth + 1)) { ok = false; break; }
        }
    }
    int cr = owned_close(o, "recovery");
    if (cr < 0) {
        LOG("[fs] recovery close %s: %d\n", dir, cr);
        ok = false;
    }
    return ok;
}

static bool fs_recover(const char *root) {
    pthread_mutex_lock(&g_recover_lock);
    bool ok = recover_dir(root, 0);
    pthread_mutex_unlock(&g_recover_lock);
    if (!ok) LOG("[fs] recovery of %s did not finish; a later mount will retry\n", root);
    return ok;
}

static void file(Service *s, IpcReq *req, IpcResp *resp) {
    HostFile *f = s->state;
    retry_failed_closes();
    // Bounded trace of the two locks this handler takes: an "enter" without a "locked" line is a block
    // on f->lock or f->owner->lock, and the printed pointer is the object the caller actually handed in.
    if (g_file_trace_in < 64u) {
        g_file_trace_in++;
        trace_event("file f=%08x cmd=%u", (unsigned)(uintptr_t)f, (unsigned)req->cmd);
    }
    pthread_mutex_lock(&f->lock);
    pthread_mutex_lock(&f->owner->lock);  // IFile I/O and mount Commit share this order
    if (g_file_trace_locked < 64u) {
        g_file_trace_locked++;
        trace_event("file f=%08x locked", (unsigned)(uintptr_t)f);
    }
    switch (req->cmd) {
    case 0: {  // Read(option, offset, size) -> B
        int64_t off, size;
        if (!req_i64(req, 8, &off) || !req_i64(req, 16, &size) || off < 0 || size < 0 ||
            off > INT64_MAX - size) {
            resp->result = FS_INVALID_ARG;
            break;
        }
        IpcBuf *b = out_buf(req, 0);
        if (!b || (uint64_t)size > b->size || b->addr > UINT32_MAX) { resp->result = FS_INVALID_ARG; break; }
        if (!f->open) { resp->result = FS_IO_ERROR; break; }
        if (!(f->mode & 1u)) { resp->result = FS_IO_ERROR; break; }
        uint8_t *buf = malloc(FS_IO_CHUNK);
        if (!buf) { resp->result = FS_IO_ERROR; break; }
        int64_t done = 0;
        bool ok = true;
        while (done < size) {
            int64_t left = size - done;
            uint32_t chunk = left > (int64_t)FS_IO_CHUNK ? FS_IO_CHUNK : (uint32_t)left;
            int r = sceIoPread(f->fd, buf, chunk, (SceOff)(off + done));
            if (r < 0) {
                LOG("[fs] reading %s +%lld: %d\n", f->path, (long long)(off + done), r);
                ok = false;
                break;
            }
            if (r == 0) break;  // real EOF: the completed count is the result
            uint64_t ga = b->addr + (uint64_t)done;
            if (ga > UINT32_MAX || !guest_write((uint32_t)ga, (uint32_t)r, buf)) { ok = false; break; }
            done += r;
        }
        free(buf);
        if (!ok) resp->result = FS_IO_ERROR;
        if (!resp_i64(resp, 0, ok ? done : 0)) resp->failed = true;
        if (ENV("MHGU_LOG_FILES"))
            LOG("[fs] read %s +%llx %llx -> guest %08x\n", f->path, (unsigned long long)off,
                (unsigned long long)size, (uint32_t)b->addr);
        break;
    }
    case 1: {  // Write(option, offset, size) <- A
        int64_t off, size;
        if (!req_i64(req, 8, &off) || !req_i64(req, 16, &size) || off < 0 || size < 0 ||
            off > INT64_MAX - size) {
            resp->result = FS_INVALID_ARG;
            break;
        }
        IpcBuf *a = in_buf(req, 0);
        if (!a || (uint64_t)size > a->size || a->addr > UINT32_MAX) { resp->result = FS_INVALID_ARG; break; }
        if (!f->open) { resp->result = FS_IO_ERROR; break; }
        if (!(f->mode & 2u)) { resp->result = FS_IO_ERROR; break; }
        uint8_t *buf = malloc(FS_IO_CHUNK);
        if (!buf) { resp->result = FS_IO_ERROR; break; }
        int64_t done = 0;
        bool ok = true;
        while (done < size) {
            int64_t left = size - done;
            uint32_t chunk = left > (int64_t)FS_IO_CHUNK ? FS_IO_CHUNK : (uint32_t)left;
            uint64_t ga = a->addr + (uint64_t)done;
            if (ga > UINT32_MAX || !guest_read((uint32_t)ga, chunk, buf)) { ok = false; break; }
            int w = 0;
            while (w < (int)chunk) {
                int r = sceIoPwrite(f->fd, buf + w, (SceSize)(chunk - (uint32_t)w), (SceOff)(off + done + w));
                if (r <= 0) {
                    LOG("[fs] writing %s +%lld: %d\n", f->path, (long long)(off + done + w), r);
                    ok = false;
                    break;
                }
                w += r;
            }
            if (!ok) break;
            done += chunk;
        }
        free(buf);
        if (!ok) resp->result = FS_IO_ERROR;
        if (ENV("MHGU_LOG_FILES"))
            LOG("[fs] write %s +%llx %llx <- guest %08x\n", f->path, (unsigned long long)off,
                (unsigned long long)size, (uint32_t)a->addr);
        break;
    }
    case 2: {  // Flush
        int r = f->open ? sceIoSyncByFd(f->fd, 0) : -1;
        if (r < 0) { LOG("[fs] flush %s: %d\n", f->path, r); resp->result = FS_IO_ERROR; }
        break;
    }
    case 3: {  // SetSize(size): a real SCE_CST_SIZE chstat, never an open+TRUNC guess
        int64_t size;
        if (!req_i64(req, 0, &size) || size < 0) { resp->result = FS_INVALID_ARG; break; }
        if (!f->open) { resp->result = FS_IO_ERROR; break; }
        if (!(f->mode & 2u)) { resp->result = FS_IO_ERROR; break; }
        SceIoStat st;
        memset(&st, 0, sizeof st);
        st.st_size = (SceOff)size;
        int r = sceIoChstatByFd(f->fd, &st, SCE_CST_SIZE);
        if (r < 0) { LOG("[fs] set size %s %lld: %d\n", f->path, (long long)size, r); resp->result = FS_IO_ERROR; }
        break;
    }
    case 4: {  // GetSize
        if (!f->open) { resp->result = FS_IO_ERROR; break; }
        SceIoStat st;
        memset(&st, 0, sizeof st);
        int r = sceIoGetstatByFd(f->fd, &st);
        if (r < 0 || st.st_size < 0) {
            LOG("[fs] get size %s: %d\n", f->path, r);
            resp->result = FS_IO_ERROR;
            break;
        }
        if (!resp_i64(resp, 0, st.st_size)) resp->failed = true;
        break;
    }
    default:
        LOG("[fs] IFile cmd %u (unsupported)\n", req->cmd);
        resp->result = FS_IO_ERROR;
        break;
    }
    pthread_mutex_unlock(&f->owner->lock);
    pthread_mutex_unlock(&f->lock);
}

static void file_close(Service *s) {
    HostFile *f = s->state;
    ClosePending *o = f ? f->close_owner : NULL;
    bool closed = true, was_tmp = false;
    if (!f || !owner_take(o, false)) {
        LOG("[fs] file close: the owner slot is not active\n");
        return;
    }
    pthread_mutex_lock(&f->lock);
    if (f->open) {
        int r = owner_close_native(o);
        if (r < 0) {
            LOG("[fs] close %s: %d\n", f->path, r);
            closed = false;
        } else {
            f->open = false;
            was_tmp = f->tmp;
        }
    }
    pthread_mutex_unlock(&f->lock);
    if (closed && was_tmp) {
        pthread_mutex_lock(&f->owner->lock);
        if (f->owner->open_tmp > 0) f->owner->open_tmp--;
        pthread_mutex_unlock(&f->owner->lock);
    }
    if (!closed) {
        owner_unclaim(o);
        return;
    }
    if (pthread_mutex_destroy(&f->lock) != 0) {
        LOG("[fs] %s: file mutex destroy failed; keeping the owner\n", f->path);
        pthread_mutex_lock(&g_close_lock);
        o->pending = true;
        o->closing = false;
        pthread_mutex_unlock(&g_close_lock);
        return;
    }
    owner_release(o);
    hostfs_release(f->owner);
    free(f);
}

static void directory(Service *s, IpcReq *req, IpcResp *resp) {
    HostDir *d = s->state;
    retry_failed_closes();
    pthread_mutex_lock(&d->lock);
    switch (req->cmd) {
    case 0: {  // Read -> B buffer of 0x310-byte entries
        IpcBuf *b = out_buf(req, 0);
        if (!b || b->addr > UINT32_MAX || b->size > (uint64_t)INT64_MAX) { resp->result = FS_INVALID_ARG; break; }
        if (!d->open) { resp->result = FS_IO_ERROR; break; }
        int64_t max = (int64_t)(b->size / 0x310);
        int64_t n = 0;
        bool ok = true;
        while (n < max) {
            SceIoDirent ent;
            memset(&ent, 0, sizeof ent);
            int r = sceIoDread(d->fd, &ent);
            if (r < 0) {
                LOG("[fs] reading directory %s: %d\n", d->path, r);
                ok = false;
                break;
            }
            if (r == 0) break;  // real directory EOF
            size_t nl = name_len(ent.d_name, sizeof ent.d_name);
            if (nl >= sizeof ent.d_name) {
                LOG("[fs] %s: directory entry without a NUL name\n", d->path);
                ok = false;
                break;
            }
            if (nl == 0 || !strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) continue;
            if (ends_with(ent.d_name, TMP_EXT) || ends_with(ent.d_name, COMMIT_EXT)) continue;
            bool isdir = SCE_S_ISDIR(ent.d_stat.st_mode) != 0;
            if ((isdir && !(d->mode & 1)) || (!isdir && !(d->mode & 2))) continue;
            uint8_t out[0x310];
            memset(out, 0, sizeof out);
            memcpy(out, ent.d_name, nl);
            out[0x304] = isdir ? 0 : 1;
            if (!isdir) {
                int64_t sz = ent.d_stat.st_size;
                memcpy(out + 0x308, &sz, 8);
            }
            uint64_t ga = b->addr + (uint64_t)n * 0x310u;
            if (ga > UINT32_MAX || !guest_write((uint32_t)ga, (uint32_t)sizeof out, out)) { ok = false; break; }
            n++;
        }
        if (!ok) resp->result = FS_IO_ERROR;
        if (ok && !resp_i64(resp, 0, n)) resp->failed = true;
        break;
    }
    case 1: {  // GetEntryCount: an independent DIR pass, so the game's cursor is never moved
        if (!d->open) { resp->result = FS_IO_ERROR; break; }
        ClosePending *o = owner_reserve(true, d->path);
        if (!o) { LOG("[fs] counting %s: no native owner slot\n", d->path); resp->result = FS_IO_ERROR; break; }
        SceUID rd = owned_dopen(o, d->path);
        if (rd < 0) { LOG("[fs] reopening %s: %d\n", d->path, rd); resp->result = FS_IO_ERROR; break; }
        int64_t n = 0;
        bool ok = true;
        for (;;) {
            SceIoDirent ent;
            memset(&ent, 0, sizeof ent);
            int r = sceIoDread(rd, &ent);
            if (r < 0) { LOG("[fs] counting %s: %d\n", d->path, r); ok = false; break; }
            if (r == 0) break;
            size_t nl = name_len(ent.d_name, sizeof ent.d_name);
            if (nl >= sizeof ent.d_name) { ok = false; break; }
            if (nl == 0 || !strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) continue;
            if (ends_with(ent.d_name, TMP_EXT) || ends_with(ent.d_name, COMMIT_EXT)) continue;
            bool isdir = SCE_S_ISDIR(ent.d_stat.st_mode) != 0;
            if ((isdir && !(d->mode & 1)) || (!isdir && !(d->mode & 2))) continue;
            n++;
        }
        if (owned_close(o, "directory count") < 0) {
            LOG("[fs] closing count DIR %s failed\n", d->path);
            ok = false;
        }
        if (!ok) resp->result = FS_IO_ERROR;
        else if (!resp_i64(resp, 0, n)) resp->failed = true;
        break;
    }
    default:
        LOG("[fs] IDirectory cmd %u (unsupported)\n", req->cmd);
        resp->result = FS_IO_ERROR;
        break;
    }
    pthread_mutex_unlock(&d->lock);
}

static void directory_close(Service *s) {
    HostDir *d = s->state;
    ClosePending *o = d ? d->close_owner : NULL;
    bool closed = true;
    if (!d || !owner_take(o, false)) {
        LOG("[fs] directory close: the owner slot is not active\n");
        return;
    }
    pthread_mutex_lock(&d->lock);
    if (d->open) {
        int r = owner_close_native(o);
        if (r < 0) {
            LOG("[fs] close directory %s: %d\n", d->path, r);
            closed = false;
        } else {
            d->open = false;
        }
    }
    pthread_mutex_unlock(&d->lock);
    if (!closed) {
        owner_unclaim(o);
        return;
    }
    if (pthread_mutex_destroy(&d->lock) != 0) {
        LOG("[fs] %s: directory mutex destroy failed; keeping the owner\n", d->path);
        pthread_mutex_lock(&g_close_lock);
        o->pending = true;
        o->closing = false;
        pthread_mutex_unlock(&g_close_lock);
        return;
    }
    owner_release(o);
    hostfs_release(d->owner);
    free(d);
}

static bool remove_tree(const char *p, bool keep_root) {
    ClosePending *o = owner_reserve(true, p);
    if (!o) { LOG("[fs] %s: no native owner slot for removing a directory\n", p); return false; }
    SceUID d = owned_dopen(o, p);
    if (d < 0) {
        if (keep_root) return false;  // only a directory can be cleaned
        return sceIoRemove(p) >= 0;
    }
    bool ok = true;
    for (;;) {
        SceIoDirent ent;
        memset(&ent, 0, sizeof ent);
        int r = sceIoDread(d, &ent);
        if (r < 0) { LOG("[fs] recursive readdir %s: %d\n", p, r); ok = false; break; }
        if (r == 0) break;
        size_t nl = name_len(ent.d_name, sizeof ent.d_name);
        if (nl >= sizeof ent.d_name) { LOG("[fs] %s: entry without NUL\n", p); ok = false; break; }
        if (nl == 0 || !strcmp(ent.d_name, ".") || !strcmp(ent.d_name, "..")) continue;
        char child[FS_PATH_MAX + 16];
        int cr = snprintf(child, sizeof child, "%s/%s", p, ent.d_name);
        if (cr < 0 || (size_t)cr >= sizeof child) { ok = false; break; }
        if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            if (!remove_tree(child, false)) { ok = false; break; }
        } else if (sceIoRemove(child) < 0) {
            LOG("[fs] removing %s failed\n", child);
            ok = false;
            break;
        }
    }
    if (owned_close(o, "recursive delete") < 0) {
        LOG("[fs] closing %s failed\n", p);
        ok = false;
    }
    if (!ok) return false;
    if (keep_root) return true;
    return sceIoRmdir(p) >= 0;
}
static bool path_within(const char *path, const char *dir) {
    size_t n = strlen(dir);
    return n > 0 && !strncasecmp(path, dir, n) && (path[n] == 0 || path[n] == '/');
}
static bool pending_conflicts_rename(HostFs *fs, const char *from, const char *to) {
    for (int i = 0; i < fs->npending; i++) {
        const char *p = fs->pending[i].path;
        if (path_within(p, from) || path_within(p, to) ||
            path_within(from, p) || path_within(to, p)) return true;
    }
    return false;
}

// The native asset root already consumes five of the ten ux0 path components.
// Match the packer's directory names only on the read-only asset mount, after
// guest path validation. Keep the original path for the Switch-side protocol.
static bool join_mount_path(const HostFs *fs, const char *rel, char *out, size_t n) {
    static const struct { const char *guest, *disk; } dirs[] = {
        {"nativeNX/eng/GUI/02_common/font", "nativeNX/eng/GUI/02_common_font"},
        {"nativeNX/ger/GUI/02_common/font", "nativeNX/ger/GUI/02_common_font"},
        {"nativeNX/sound/bgm/title/wav", "nativeNX/sound/bgm/title_wav"},
        {"nativeNX/arc/player/com", "player"},
        {"nativeNX/system/swkbd/iwnn", "kbd"},
    };
    if (!strcmp(rel, "/")) {
        size_t len = strlen(fs->root);
        if (!len || len >= n) return false;
        memcpy(out, fs->root, len + 1u);
        return true;
    }
    if (fs->readonly && !fs->journal) {
        const char *name = rel[0] == '/' ? rel + 1 : rel;
        for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
            size_t len = strlen(dirs[i].guest);
            if (strncmp(name, dirs[i].guest, len) != 0 ||
                (name[len] != '\0' && name[len] != '/')) continue;
            int written = snprintf(out, n, "%s/%s%s", fs->root, dirs[i].disk, name + len);
            return written >= 0 && (size_t)written < n;
        }
    }
    return join_path(fs->root, rel, out, n);
}

static void filesystem(Service *s, IpcReq *req, IpcResp *resp) {
    HostFs *fs = s->state;
    retry_failed_closes();
    if (fs->readonly && (req->cmd <= 6 || req->cmd == 10 || req->cmd == 13)) {
        LOG("[fs] %s: readonly mount refuses cmd %u\n", fs->root, req->cmd);
        resp->result = FS_IO_ERROR;
        return;
    }
    char rel[FS_PATH_MAX] = {0}, path[FS_PATH_MAX] = {0};
    char rel2[FS_PATH_MAX] = {0}, path2[FS_PATH_MAX] = {0};
    bool need_path = req->cmd != 10 && req->cmd != 11 && req->cmd != 12;
    if (need_path &&
        (!guest_path_arg(req, 0, rel, sizeof rel) || !join_mount_path(fs, rel, path, sizeof path))) {
        LOG("[fs] rejected path for cmd %u mount %s (first byte %02x)\n",
            (unsigned)req->cmd, fs->root, (unsigned)(uint8_t)rel[0]);
        resp->result = FS_INVALID_ARG;
        return;
    }
    if ((req->cmd == 5 || req->cmd == 6) &&
        (!guest_path_arg(req, 1, rel2, sizeof rel2) || !join_mount_path(fs, rel2, path2, sizeof path2))) {
        resp->result = FS_INVALID_ARG;
        return;
    }
    if (ENV("MHGU_LOG_FILES")) LOG("[fs] IFileSystem cmd %u %s\n", req->cmd, need_path ? path : "-");
    pthread_mutex_lock(&fs->lock);
    switch (req->cmd) {
    case 0: {  // CreateFile(option, size)
        uint32_t option;
        int64_t size;
        if (!req_u32(req, 0, &option) || !req_i64(req, 8, &size) || size < 0) {
            resp->result = FS_INVALID_ARG;
            break;
        }
        (void)option;
        char tmp[FS_PATH_MAX + 16];
        const char *target = path;
        Pending *q = NULL;
        bool added = false, had_created = false;
        if (fs->journal) {
            bool present = false, isdir = false;
            if (path_state(path, &present, &isdir) == 0) { resp->result = FS_IO_ERROR; break; }
            q = pending_find(fs, path);
            if (q ? q->created : present) { resp->result = FS_PATH_EXISTS; break; }
            had_created = q && q->created;
            if (!q) {
                q = pending_add(fs, path);
                if (!q) { resp->result = FS_IO_ERROR; break; }
                added = true;
            }
            if (!tmp_path(path, TMP_EXT, tmp, sizeof tmp)) {
                if (added) fs->npending--;
                resp->result = FS_IO_ERROR;
                break;
            }
            target = tmp;
        }
        ClosePending *o = owner_reserve(false, target);
        if (!o) {
            LOG("[fs] creating %s: no native owner slot\n", target);
            if (added) fs->npending--;
            resp->result = FS_IO_ERROR;
            break;
        }
        SceUID fd = owned_open(o, target, SCE_O_CREAT | (fs->journal ? SCE_O_TRUNC : SCE_O_EXCL) | SCE_O_RDWR, 0666);
        if (fd < 0) {
            LOG("[fs] creating %s: %d\n", target, fd);
            if (added) fs->npending--;
            resp->result = fs->journal ? FS_IO_ERROR : result_for_failed_create(path);
            break;
        }
        SceIoStat st;
        memset(&st, 0, sizeof st);
        st.st_size = (SceOff)size;
        int sr = sceIoChstatByFd(fd, &st, SCE_CST_SIZE);
        int cr = owned_close(o, "created file");
        if (sr < 0 || cr < 0) {
            LOG("[fs] creating %s: set size %d close %d\n", target, sr, cr);
            if (fs->journal && !had_created) {
                if (sceIoRemove(target) < 0 && file_exists(target))
                    LOG("[fs] creating %s: removing the failed temp failed\n", target);
                if (added) fs->npending--;
            }
            resp->result = FS_IO_ERROR;
            break;
        }
        if (q) q->created = true;
        break;
    }
    case 1: {  // DeleteFile
        if (fs->journal) {
            bool present = false, isdir = false;
            // A prior commit may have left a complete .mhgu-commit after its apply/copy/cleanup
            // failed.  Resolve that committed image first; deleting only the tmp would let the
            // old complete marker resurrect the file at the next mount.
            if (!recover_marker(path)) { resp->result = FS_IO_ERROR; break; }
            if (path_state(path, &present, &isdir) != 1) { resp->result = FS_IO_ERROR; break; }
            if (present && isdir) { resp->result = FS_PATH_NOT_FOUND; break; }
            bool real = present;
            Pending *q = pending_find(fs, path);
            if (q && q->created) {
                // recover_marker has already disposed of this round's uncommitted tmp; if a
                // complete marker existed it is now the real committed file.
                q->created = false;
                q->deleted = real;
                if (!real) pending_remove(fs, q);
                break;
            }
            if (q && q->deleted) break;  // already pending; Commit owns the real delete
            if (!real) {
                if (q) pending_remove(fs, q);
                resp->result = FS_PATH_NOT_FOUND;
                break;
            }
            if (!q) {
                q = pending_add(fs, path);
                if (!q) { resp->result = FS_IO_ERROR; break; }
            }
            q->deleted = true;
            break;
        }
        if (sceIoRemove(path) < 0) {
            LOG("[fs] deleting %s failed\n", path);
            resp->result = result_for_failed_delete(path);
        }
        break;
    }
    case 2:
        if (sceIoMkdir(path, 0777) < 0) {
            LOG("[fs] mkdir %s failed\n", path);
            resp->result = result_for_failed_create(path);
        }
        break;
    case 3:
        if (sceIoRmdir(path) < 0) {
            LOG("[fs] rmdir %s failed\n", path);
            resp->result = result_for_failed_rmdir(path);
        }
        break;
    case 4: {
        if (fs->journal) {
            LOG("[fs] recursive delete of %s is refused on a journal mount\n", path);
            resp->result = FS_IO_ERROR;
            break;
        }
        bool present = false, isdir = false;
        if (path_state(path, &present, &isdir) != 1) { resp->result = FS_IO_ERROR; break; }
        if (!present) { resp->result = FS_PATH_NOT_FOUND; break; }
        if (!isdir) { resp->result = FS_IO_ERROR; break; }
        if (!remove_tree(path, false)) {
            LOG("[fs] recursive delete %s failed\n", path);
            resp->result = result_for_failed_delete(path);
        }
        break;
    }
    case 5:
    case 6:
        if (fs->journal && pending_conflicts_rename(fs, path, path2)) {
            LOG("[fs] rename of an uncommitted path is refused: %s -> %s\n", path, path2);
            resp->result = FS_IO_ERROR;
            break;
        }
        if (sceIoRename(path, path2) < 0) {
            LOG("[fs] rename %s -> %s failed\n", path, path2);
            resp->result = result_for_failed_rename(path, path2);
        }
        break;
    case 7: {  // GetEntryType
        Pending *q = fs->journal ? pending_find(fs, path) : NULL;
        if (q && (q->created || q->deleted)) {
            if (!q->created) { resp->result = FS_PATH_NOT_FOUND; break; }
            if (!resp_u32(resp, 0, 1)) resp->failed = true;
            break;
        }
        SceIoStat st;
        memset(&st, 0, sizeof st);
        int status = sceIoGetstat(path, &st);
        if (status < 0) { resp->result = result_for_failed_open(path, status); break; }
        if (!strcmp(rel, "/"))
            LOG("[fs] GetEntryType root %s directory %u\n", path,
                (unsigned)(SCE_S_ISDIR(st.st_mode) != 0));
        if (!resp_u32(resp, 0, SCE_S_ISDIR(st.st_mode) ? 0u : 1u)) resp->failed = true;
        break;
    }
    case 8: {  // OpenFile(mode)
        uint32_t mode;
        if (!req_u32(req, 0, &mode)) { resp->result = FS_INVALID_ARG; break; }
        if (mode == 0 || (mode & ~7u) || ((mode & 4u) && !(mode & 2u))) {
            resp->result = FS_INVALID_ARG;
            break;
        }
        if (fs->readonly && (mode & 2u)) { resp->result = FS_IO_ERROR; break; }
        Pending *q = fs->journal ? pending_find(fs, path) : NULL;
        if (q && !q->created && q->deleted) { resp->result = FS_PATH_NOT_FOUND; break; }
        char tmp[FS_PATH_MAX + 16];
        const char *target = path;
        bool on_tmp = false;
        if (q && q->created) {
            if (!tmp_path(path, TMP_EXT, tmp, sizeof tmp)) { resp->result = FS_IO_ERROR; break; }
            target = tmp;
            on_tmp = true;
        }
        ClosePending *o = owner_reserve(false, target);
        if (!o) {
            LOG("[fs] open %s: no native owner slot\n", target);
            resp->result = FS_IO_ERROR;
            break;
        }
        int flags = (mode & 2u) ? ((mode & 1u) ? SCE_O_RDWR : SCE_O_WRONLY) : SCE_O_RDONLY;
        SceUID fd = owned_open(o, target, flags, 0);
        if (fd < 0) {
            LOG("[fs] open %s: %d\n", target, fd);
            resp->result = result_for_failed_open(path, fd);
            break;
        }
        HostFile *f = calloc(1, sizeof *f);
        if (g_fs_alloc_trace < 96u) {
            g_fs_alloc_trace++;
            trace_event("fs alloc file=%08x size=%u lockoff=%u", (unsigned)(uintptr_t)f,
                        (unsigned)sizeof *f, (unsigned)(uintptr_t)&f->lock - (uintptr_t)f);
        }
        if (!f || pthread_mutex_init(&f->lock, NULL) != 0) {
            LOG("[fs] open %s: native object allocation failed\n", path);
            if (f) free(f);
            owned_close(o, "open rollback");
            resp->result = FS_IO_ERROR;
            break;
        }
        f->fd = fd;
        f->open = true;
        f->tmp = on_tmp;
        f->mode = mode;
        f->owner = fs;
        f->close_owner = o;
        snprintf(f->path, sizeof f->path, "%s", path);
        if (!hostfs_ref_locked(fs)) {
            pthread_mutex_destroy(&f->lock);
            f->close_owner = NULL;
            owned_close(o, "open rollback");
            free(f);
            resp->result = FS_IO_ERROR;
            break;
        }
        pthread_mutex_lock(&g_close_lock);
        o->file = f;
        pthread_mutex_unlock(&g_close_lock);
        if (on_tmp) fs->open_tmp++;
        pthread_mutex_unlock(&fs->lock);
        Service *svc = service_new("IFile", file, f);
        svc->on_close = file_close;
        ipc_return_object(resp, svc);
        return;
    }
    case 9: {  // OpenDirectory(mode)
        uint32_t mode;
        if (!req_u32(req, 0, &mode)) { resp->result = FS_INVALID_ARG; break; }
        if (mode == 0 || (mode & ~3u)) { resp->result = FS_INVALID_ARG; break; }
        ClosePending *o = owner_reserve(true, path);
        if (!o) {
            LOG("[fs] opendir %s: no native owner slot\n", path);
            resp->result = FS_IO_ERROR;
            break;
        }
        SceUID fd = owned_dopen(o, path);
        if (fd < 0) {
            LOG("[fs] opendir %s: %d\n", path, fd);
            resp->result = result_for_failed_open(path, fd);
            break;
        }
        HostDir *d = calloc(1, sizeof *d);
        if (g_fs_alloc_trace < 96u) {
            g_fs_alloc_trace++;
            trace_event("fs alloc dir=%08x size=%u", (unsigned)(uintptr_t)d, (unsigned)sizeof *d);
        }
        if (!d || pthread_mutex_init(&d->lock, NULL) != 0) {
            LOG("[fs] opendir %s: native object allocation failed\n", path);
            if (d) free(d);
            owned_close(o, "opendir rollback");
            resp->result = FS_IO_ERROR;
            break;
        }
        d->fd = fd;
        d->open = true;
        d->mode = (int)mode;
        d->owner = fs;
        d->close_owner = o;
        snprintf(d->path, sizeof d->path, "%s", path);
        if (!hostfs_ref_locked(fs)) {
            pthread_mutex_destroy(&d->lock);
            d->close_owner = NULL;
            owned_close(o, "opendir rollback");
            free(d);
            resp->result = FS_IO_ERROR;
            break;
        }
        pthread_mutex_lock(&g_close_lock);
        o->dir = d;
        pthread_mutex_unlock(&g_close_lock);
        pthread_mutex_unlock(&fs->lock);
        Service *svc = service_new("IDirectory", directory, d);
        svc->on_close = directory_close;
        ipc_return_object(resp, svc);
        return;
    }
    case 10:  // Commit
        if (fs->journal && !fs_commit_locked(fs)) resp->result = FS_IO_ERROR;
        break;
    case 11:
    case 12: {  // GetFreeSpaceSize / GetTotalSpaceSize: the SDK's own 0x3001 devctl example
        SceIoDevInfo info;
        memset(&info, 0, sizeof info);
        char dev[16];
        if (!device_of(fs->root, dev, sizeof dev)) { resp->result = FS_IO_ERROR; break; }
        int r = sceIoDevctl(dev, 0x3001, NULL, 0, &info, (int)sizeof info);
        if (r < 0) {
            LOG("[fs] devctl %s 0x3001: %d\n", dev, r);
            resp->result = FS_IO_ERROR;
            break;
        }
        int64_t value = req->cmd == 11 ? info.free_size : info.max_size;
        if (value < 0 || !resp_i64(resp, 0, value)) resp->result = FS_IO_ERROR;
        break;
    }
    case 13:
        if (fs->journal) {
            LOG("[fs] CleanDirectory %s is refused on a journal mount\n", path);
            resp->result = FS_IO_ERROR;
            break;
        }
        if (!remove_tree(path, true)) {
            LOG("[fs] clean %s failed\n", path);
            resp->result = result_for_failed_delete(path);
        }
        break;
    case 14:  // GetFileTimeStampRaw: the 0x20 zero fill is the reference's answer for this title;
        // a real timestamp ABI can replace it later
        fs_note("IFileSystem", req->cmd);
        memset(resp->data, 0, 0x20);
        resp_size(resp, 0x20);
        break;
    default:
        LOG("[fs] IFileSystem cmd %u (unsupported)\n", req->cmd);
        resp->result = FS_IO_ERROR;
        break;
    }
    pthread_mutex_unlock(&fs->lock);
}

static pthread_mutex_t g_root_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_roots_ready;
static char g_save_root[FS_ROOT_MAX];
static char g_sdcard_root[FS_ROOT_MAX];
static char g_asset_root[FS_ROOT_MAX];

bool rt_fs_ready(void) {
    pthread_mutex_lock(&g_root_lock);
    bool ready = g_roots_ready;
    pthread_mutex_unlock(&g_root_lock);
    return ready;
}

// The ready asset root is process-lifetime: once g_roots_ready is published, rt_fs_set_roots refuses
// every second call before touching these arrays, so the returned pointer stays immutable.
const char *rt_fs_asset_root(void) {
    pthread_mutex_lock(&g_root_lock);
    const char *root = (g_roots_ready && g_asset_root[0]) ? g_asset_root : NULL;
    pthread_mutex_unlock(&g_root_lock);
    return root;
}

// ---- the one local user's save identity: the single directory fsp-srv and AM agree on
//
// Every offset and value below comes from this title's own files, not from a guess:
//   * references/repacks/switch_pack/updated/exefs/sdk exports, at 0x24deb70,
//     _nn_sf_sync_EnsureSaveData(nn::sf::Out<long long,void>, nn::account::Uid const&) -- recorded in
//     build/native-title-v243/evidence/save-service-symbols-v1/stdout.bin.  AM's EnsureSaveData carries a
//     16-byte nn::account::Uid in and answers an 8-byte signed integer (Itanium `long long`); no buffer.
//   * references/repacks/switch_pack/updated/exefs/main.npdm: ACI0 + 0x10 is 0x0100770008dd8000, this
//     title's program id.  A client may also name 0 for "the current process".
//   * the save-data attribute of OpenSaveDataFileSystem / OpenReadOnlySaveDataFileSystem is raw payload
//     starting at +0x8 of a request of at least 0x48 bytes: program id +0x8, Uid +0x10 (16 bytes), system
//     save data id +0x20 (u64), type byte +0x28.  The old code read +0x20 -- the low byte of the system
//     save data id -- as the type, which is how this build's save directory got its name.
// rank (+0x29), index (+0x2A) and the rest of the 0x40-byte attribute have no proven meaning in this
// build, and they are neither named nor claimed to be implemented -- but neither are they ignored.  The
// attribute constructor this title links zeroes the whole 0x40 bytes and then fills only the program id,
// Uid, system save data id and type, so the one supported shape of an attribute has every remaining byte
// zero.  Raw bytes [0x29,0x48) are read through req_read and any nonzero byte is a clear FS_INVALID_ARG:
// nonzero extension/rank/index attributes are unsupported, refused rather than alias onto save_0.
#define FSP_SPACE_ID_USER 1u         // SaveDataSpaceId::User
#define FSP_SAVE_TYPE_ACCOUNT 1u     // SaveDataType::Account, the application save data type
#define FSP_SAVE_RAW_MIN 0x48u       // the space-id slot at +0 plus the 0x40-byte attribute at +0x8
#define FSP_SAVE_PROGRAM_ID_OFF 0x8u   // attribute +0x0
#define FSP_SAVE_UID_OFF 0x10u         // attribute +0x8
#define FSP_SAVE_SYSTEM_ID_OFF 0x20u   // attribute +0x18
#define FSP_SAVE_TYPE_OFF 0x28u        // attribute +0x20
#define FSP_SAVE_EXT_OFF 0x29u         // attribute +0x21: first raw byte past the proven fields
#define FSP_SAVE_EXT_SIZE (FSP_SAVE_RAW_MIN - FSP_SAVE_EXT_OFF)  // 31 bytes, the rest of the 0x40 attribute
#define FSP_TITLE_PROGRAM_ID UINT64_C(0x0100770008dd8000)  // main.npdm ACI0 + 0x10
// Legacy local path mapping: this build has always kept the one local user's data in <save_root>/save_0,
// reached through the misread byte above.  A correctly parsed type == Account keeps that exact directory;
// nothing is renamed, copied or created next to it.  No other type has a supported root here, so none is
// aliased onto this directory either.
#define FSP_LOCAL_SAVE_DIR "save_0"

extern const uint8_t g_user_id[16];  // src/aot/hle/misc.c: the one user acc:u0 answers with; never copied

static int g_fs_save_log, g_fs_save_bad_log;  // this entry point's own bounded log budget
#define FS_SAVE_LOG_MAX 4                     // the bound both counters share
static pthread_mutex_t g_fs_save_log_lock = PTHREAD_MUTEX_INITIALIZER;

// Budget check for the two counters above.  These entry points run on more than one thread, so the compare
// and the increment share one lock: an unlocked ++ would be a data race and "at most FS_SAVE_LOG_MAX lines"
// would not hold.  The lock covers the counter only -- every caller logs after it is released, never inside.
static bool fs_save_log_allow(int *counter) {
    if (!counter) return false;
    pthread_mutex_lock(&g_fs_save_log_lock);
    bool allow = *counter < FS_SAVE_LOG_MAX;
    if (allow) (*counter)++;
    pthread_mutex_unlock(&g_fs_save_log_lock);
    return allow;
}

// The shared root: the published, immutable g_save_root plus the legacy directory name.  rt_fs_set_roots
// refuses every second call once ready, so the string cannot change here, and no lock is held while this
// function or one of its callers reaches sceIo.
static bool local_save_root(char *out, size_t n) {
    if (!rt_fs_ready() || !g_save_root[0]) return false;
    return join_path(g_save_root, FSP_LOCAL_SAVE_DIR, out, n);
}

// The one identity both AM EnsureSaveData and fsp-srv accept: the existing g_user_id object, compared.
// Any other Uid is refused -- a Uid is never mapped onto this directory.
static bool save_uid_is_local(const uint8_t uid[16]) {
    return uid && memcmp(uid, g_user_id, sizeof g_user_id) == 0;
}

// The entry point for AM IApplicationFunctions::EnsureSaveData.  It makes the real directory exist and
// answers a real uint32 Result.  Nothing else happens here: no HostFs mount, no journal, no mount slot,
// no save file, no save-data id string, no quota or pre-allocation claim, and no delete/rename/rollback
// of user data.  An absent root or a failed real mkdir is a failure, never a zero.
uint32_t rt_fs_ensure_local_save_data(const uint8_t uid[16]) {
    char root[FS_ROOT_MAX];

    if (!save_uid_is_local(uid)) {
        if (fs_save_log_allow(&g_fs_save_bad_log)) {
            LOG("[fs] ensure save data: an id that is not the local user's, refusing\n");
        }
        return FS_INVALID_ARG;
    }
    if (!local_save_root(root, sizeof root)) {
        if (fs_save_log_allow(&g_fs_save_log)) {
            LOG("[fs] ensure save data: no native save root is published yet\n");
        }
        return FS_IO_ERROR;
    }
    // ensure_dir: a real sceIoGetstat first, a real sceIoMkdir only while the name is absent, and a name
    // that exists but is not a directory stays a failure.
    if (!ensure_dir(root)) {
        if (fs_save_log_allow(&g_fs_save_log)) {
            LOG("[fs] ensure save data: %s could not be created/verified\n", root);
        }
        return FS_IO_ERROR;
    }
    return 0;
}

// The raw identity of a save-data open request: every field through req_read's checked copy (never an
// unaligned IN()), bounded by the declared payload.  Trailing HIPC padding past 0x48 is allowed, and so
// is the alignment gap between the space id at +0 and the attribute at +0x8 -- that gap is not a field.
// A buffer, handle or domain input is not part of this command; an unproven space, type, system save data
// id, program id or Uid is a real FS_INVALID_ARG rather than a mapping onto the supported directory.
static bool fsp_local_save_identity(IpcReq *req, char *root, size_t root_n) {
    uint8_t space = 0, type = 0, uid[16], ext[FSP_SAVE_EXT_SIZE];
    uint64_t program_id = 0, system_id = 0;

    if (req->na || req->nx || req->nb || req->nc || req->ncopy || req->nmove || req->ndomain_in) return false;
    if (req->data_size < FSP_SAVE_RAW_MIN) return false;
    if (!req_u8(req, 0, &space) || !req_u64(req, FSP_SAVE_PROGRAM_ID_OFF, &program_id) ||
        !req_read(req, FSP_SAVE_UID_OFF, uid, sizeof uid) ||
        !req_u64(req, FSP_SAVE_SYSTEM_ID_OFF, &system_id) || !req_u8(req, FSP_SAVE_TYPE_OFF, &type) ||
        !req_read(req, FSP_SAVE_EXT_OFF, ext, sizeof ext)) {
        return false;
    }
    /* The attribute is memset to zero before its four fields are written, so an attribute this build can
       answer has every byte past the proven type byte still zero.  A nonzero one is an attribute whose
       extension/rank/index meaning is unproven here: refused, never mapped onto the supported directory. */
    for (size_t i = 0; i < sizeof ext; i++)
        if (ext[i] != 0) return false;
    if (space != FSP_SPACE_ID_USER || type != FSP_SAVE_TYPE_ACCOUNT || system_id != 0) return false;
    if (program_id != 0 && program_id != FSP_TITLE_PROGRAM_ID) return false;
    if (!save_uid_is_local(uid)) return false;
    return local_save_root(root, root_n);
}

bool rt_fs_set_roots(const RtFsRoots *roots) {
    char save[FS_ROOT_MAX], sdcard[FS_ROOT_MAX], asset[FS_ROOT_MAX];
    if (!roots || !roots->romfs_base || !roots->save_root || !roots->sdcard_root) return false;
    if (!canon_root(roots->romfs_base, asset, sizeof asset)) {
        LOG("[fs] prepared asset root is not a canonical device path\n");
        return false;
    }
    if (!canon_root(roots->save_root, save, sizeof save) ||
        !canon_root(roots->sdcard_root, sdcard, sizeof sdcard)) {
        LOG("[fs] native roots are not canonical device paths\n");
        return false;
    }
    pthread_mutex_lock(&g_root_lock);
    if (g_roots_ready) {
        pthread_mutex_unlock(&g_root_lock);
        LOG("[fs] native roots are already active; refusing to reconfigure a live mount\n");
        return false;
    }
    bool ok = true;
    /* The legacy romfs_base is the prepared direct-file tree: it must already be a real directory.
       This never scans it, builds an image, or creates a missing asset directory. */
    SceIoStat asset_st;
    memset(&asset_st, 0, sizeof asset_st);
    if (sceIoGetstat(asset, &asset_st) < 0 || !SCE_S_ISDIR(asset_st.st_mode)) {
        LOG("[fs] prepared asset root %s is missing or not a directory\n", asset);
        ok = false;
    }
    if (ok && !ensure_dir(save)) {
        LOG("[fs] save root %s could not be created/verified\n", save);
        ok = false;
    }
    if (ok && !ensure_dir(sdcard)) {
        LOG("[fs] sdcard root %s could not be created/verified\n", sdcard);
        ok = false;
    }
    if (ok) {
        snprintf(g_save_root, sizeof g_save_root, "%s", save);
        snprintf(g_sdcard_root, sizeof g_sdcard_root, "%s", sdcard);
        snprintf(g_asset_root, sizeof g_asset_root, "%s", asset);
        g_roots_ready = true;
    }
    pthread_mutex_unlock(&g_root_lock);
    return ok;
}

static Service *open_host_fs(const char *root, bool journal, bool readonly) {
    char path[FS_ROOT_MAX];
    int r = snprintf(path, sizeof path, "%s", root);
    if (r < 0 || (size_t)r >= sizeof path) { LOG("[fs] mount path too long\n"); return NULL; }
    if (readonly) {
        SceIoStat st;
        memset(&st, 0, sizeof st);
        if (sceIoGetstat(path, &st) < 0 || !SCE_S_ISDIR(st.st_mode)) {
            LOG("[fs] readonly mount %s is missing or not a directory\n", path);
            return NULL;
        }
    } else if (!ensure_dir(path)) {
        LOG("[fs] cannot create/verify %s\n", path);
        return NULL;
    }
    retry_failed_closes();
    ClosePending *mount_owner = owner_reserve(false, path);
    if (!mount_owner) { LOG("[fs] mount %s: no native owner slot\n", path); return NULL; }
    HostFs *fs = calloc(1, sizeof *fs);
    if (g_fs_alloc_trace < 96u) {
        g_fs_alloc_trace++;
        trace_event("fs alloc mount=%08x size=%u lockoff=%u", (unsigned)(uintptr_t)fs, (unsigned)sizeof *fs,
                    fs ? (unsigned)((uintptr_t)&fs->lock - (uintptr_t)fs) : 0u);
    }
    if (!fs) { LOG("[fs] out of memory for %s\n", path); owner_release(mount_owner); return NULL; }
    fs->owner_rec = mount_owner;
    snprintf(fs->root, sizeof fs->root, "%s", path);
    if (pthread_mutex_init(&fs->lock, NULL) != 0) {
        owner_release(mount_owner);
        free(fs);
        return NULL;
    }
    fs->journal = journal;
    fs->readonly = readonly;
    fs->refs = 1;
    if (journal && !journal_begin(fs->root)) {
        hostfs_finalize(fs);
        return NULL;
    }
    fs->journal_started = journal;
    if (journal && !readonly && !fs_recover(fs->root)) {
        LOG("[fs] recovery failed for %s\n", fs->root);
        hostfs_finalize(fs);
        return NULL;
    }
    Service *svc = service_new("IFileSystem", filesystem, fs);
    svc->on_close = hostfs_close;
    LOG("[fs] mounted native directory %s (%s)\n", fs->root, readonly ? "readonly" : "writable");
    return svc;
}

// ------------------------------------------------------------------ fsp-srv
// One fsp-srv service records the single guest process identity at SetCurrentProcess.  The native lock
// protects that state; the last session reference releases it.
typedef struct {
    pthread_mutex_t lock;
    bool initialized;
    uint64_t pid;
} FspState;
static pthread_mutex_t g_fsp_state_lock = PTHREAD_MUTEX_INITIALIZER;

static void fsp_state_close(Service *s) {
    FspState *st = s->state;
    if (!st) return;
    s->state = NULL;
    if (pthread_mutex_destroy(&st->lock) != 0)
        LOG("[fs] fsp-srv: session mutex destroy failed; freeing the state\n");
    free(st);
}
static FspState *fsp_state_lookup(Service *s) {
    FspState *st;
    pthread_mutex_lock(&g_fsp_state_lock);
    st = s->state;
    pthread_mutex_unlock(&g_fsp_state_lock);
    return st;
}
static FspState *fsp_state_create(Service *s) {
    FspState *st;
    pthread_mutex_lock(&g_fsp_state_lock);
    st = s->state;
    if (!st) {
        st = calloc(1, sizeof *st);
        if (st && pthread_mutex_init(&st->lock, NULL) != 0) { free(st); st = NULL; }
        if (st) {
            s->state = st;
            s->on_close = fsp_state_close;
        }
    }
    pthread_mutex_unlock(&g_fsp_state_lock);
    return st;
}

SERVICE("fsp-srv", fsp_srv) {
    if (req->cmd == 1) {  // SetCurrentProcess(pid): checked 8-byte payload, session identity only
        uint64_t client_pid = 0;
        if (!req_u64(req, 0, &client_pid)) { resp->result = FS_INVALID_ARG; return; }
        (void)client_pid;  // a ClientProcessId placeholder is never the trusted identity
        if (req->pid != KERNEL_GUEST_PROCESS_ID) {
            LOG("[fs] SetCurrentProcess: request pid %llu is not the shared guest process\n",
                (unsigned long long)req->pid);
            resp->result = FS_INVALID_ARG;
            return;
        }
        FspState *st = fsp_state_create(s);
        if (!st) { resp->result = FS_IO_ERROR; return; }
        pthread_mutex_lock(&st->lock);
        if (st->initialized && st->pid != req->pid) {
            pthread_mutex_unlock(&st->lock);
            LOG("[fs] SetCurrentProcess: a different process is already bound\n");
            resp->result = FS_INVALID_ARG;
            return;
        }
        st->initialized = true;
        st->pid = req->pid;
        pthread_mutex_unlock(&st->lock);
        return;
    }
    FspState *st = fsp_state_lookup(s);
    if (!st) {
        LOG("[fs] fsp-srv cmd %u before SetCurrentProcess\n", req->cmd);
        resp->result = FS_IO_ERROR;
        return;
    }
    pthread_mutex_lock(&st->lock);
    bool ready = st->initialized && st->pid == KERNEL_GUEST_PROCESS_ID;
    pthread_mutex_unlock(&st->lock);
    if (!ready) {
        LOG("[fs] fsp-srv cmd %u before SetCurrentProcess\n", req->cmd);
        resp->result = FS_IO_ERROR;
        return;
    }
    switch (req->cmd) {
    case 17: {  // detail::OpenHostFileSystem: the SDK host-filesystem mount reaches this path
        if (!rt_fs_ready()) { resp->result = FS_IO_ERROR; break; }
        const char *asset = rt_fs_asset_root();
        if (!asset) { resp->result = FS_IO_ERROR; break; }
        /* BufferArgumentInfo<0,25,769>: one X descriptor, a fixed 0x301-byte path.
         * No InRaw; data_size may include SDK CMIF tail padding. */
        if (req->nx != 1 || req->x[0].size != 0x301u ||
            req->x[0].addr > UINT32_MAX || req->x[0].size > GUEST_SPACE - req->x[0].addr) {
            resp->result = FS_INVALID_ARG;
            break;
        }
        char path[0x301], canon[FS_ROOT_MAX];
        if (!guest_read((uint32_t)req->x[0].addr, 0x301, path)) {
            resp->result = FS_IO_ERROR;
            break;
        }
        size_t len = name_len(path, sizeof path);
        if (len == 0 || len == sizeof path) { resp->result = FS_INVALID_ARG; break; }
        path[len] = 0;
        if (!canon_root(path, canon, sizeof canon)) { resp->result = FS_INVALID_ARG; break; }
        /* The SDK's host-mount path formatter prepends a '/' (the request canon keeps it) while the
           configured asset root is canon'd without one: normalize one leading slash on both sides
           before the comparison, and log both strings when they still differ (the ObserveB run
           refused the game's own MountRom-forwarded mount on exactly this string-form difference:
           canon "/ux0:/data/mhxx/data/native/cpu" vs asset "ux0:/data/mhxx/data/native/cpu"). */
        {
            const char *creq = canon[0] == '/' ? canon + 1 : canon;
            const char *casset = asset[0] == '/' ? asset + 1 : asset;
            if (strcmp(creq, casset) != 0) {
                LOG("[fs] host filesystem path %s is not the configured asset root %s\n", canon, asset);
                resp->result = FS_INVALID_ARG;
                break;
            }
        }
        Service *svc = open_host_fs(asset, false, true);
        if (!svc) resp->result = FS_IO_ERROR;
        else ipc_return_object(resp, svc);
        break;
    }
    case 18: {  // OpenSdCardFileSystem
        if (!rt_fs_ready()) { resp->result = FS_IO_ERROR; break; }
        Service *svc = open_host_fs(g_sdcard_root, false, false);
        if (!svc) resp->result = FS_IO_ERROR;
        else ipc_return_object(resp, svc);
        break;
    }
    case 22:  // CreateSaveDataFileSystem: no proven create protocol, never a silent success.
        // This client's create ABI is not proven yet, so the command is stated as unsupported outright:
        // no layout is guessed and no create is pretended.
        LOG("[fs] CreateSaveDataFileSystem is unsupported: no proven create ABI\n");
        resp->result = FS_IO_ERROR;
        break;
    case 51:
    case 53: {  // OpenSaveDataFileSystem / OpenReadOnlySaveDataFileSystem(space, attribute)
        char root[FS_ROOT_MAX];
        if (!rt_fs_ready()) { resp->result = FS_IO_ERROR; break; }
        if (!fsp_local_save_identity(req, root, sizeof root)) {
            if (fs_save_log_allow(&g_fs_save_bad_log)) {
                LOG("[fs] fsp-srv cmd %u: not the supported save-data identity (%u raw bytes)\n",
                    (unsigned)req->cmd, (unsigned)req->data_size);
            }
            resp->result = FS_INVALID_ARG;
            break;
        }
        // open_host_fs keeps its existing meanings: 51 writable with the journal this root already uses,
        // 53 readonly -- a missing directory fails there and creates nothing.
        Service *svc = open_host_fs(root, true, req->cmd == 53);
        if (!svc) resp->result = FS_IO_ERROR;
        else ipc_return_object(resp, svc);
        break;
    }
    case 200:
    case 203: {  // OpenDataStorageByCurrentProcess / OpenPatchDataStorageByCurrentProcess
        /* The RomFS layer is deleted: there is no storage to hand out, and a made-up service
           would only move the failure to the first read.  The original error semantics
           (FS_IO_ERROR) are kept; only the reason is now the deletion itself. */
        LOG("[fs] romfs layer deleted: refusing IFileSystem cmd %u\n", (unsigned)req->cmd);
        resp->result = FS_IO_ERROR;
        break;
    }
    case 202: {  // OpenDataStorageByDataId(storage_id, data_id): no RomFS to answer with
        uint8_t sid = 0;
        uint64_t did = 0;
        (void)req_u8(req, 0x0, &sid);
        (void)req_u64(req, 0x8, &did);
        LOG("[fs] romfs layer deleted: refusing OpenDataStorageByDataId storage_id=%u "
            "data_id=%016llx: answering kernel NotFound (2,1001) per baseline\n",
            (unsigned)sid, (unsigned long long)did);
        resp->result = FS_KERNEL_NOT_FOUND;
        break;
    }
    case 1005:  // GetGlobalAccessLogMode: this build keeps no access log, and 0 is that real mode
        OUT(uint32_t, 0) = 0;
        resp_size(resp, 4);
        break;
    case 1003:  // the informational fsp-srv commands the reference answers with success; an unknown
    case 1004:  // id still falls to the FS_IO_ERROR default below -- deliberately: a made-up success
    case 1006:  // for a mutating command such as CreateFile would be worse than an honest error
    case 1011:
        fs_note("fsp-srv", req->cmd);
        resp_size(resp, 0x10);
        break;
    default:
        LOG("[fs] fsp-srv cmd %u (unsupported)\n", req->cmd);
        resp->result = FS_IO_ERROR;
        break;
    }
}
