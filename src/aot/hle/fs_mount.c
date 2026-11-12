// nn::fs MountRom compatibility over the SDK's real MountHost.
//
// The native runtime serves a prepared direct-file tree.  nn::fs::MountRom's public ABI (mount name,
// caller cache, cache size) is kept, but the cache is not a RomFS image: it holds a small AFS1
// descriptor plus the configured UTF-8 direct root at +16, and the mount itself is forwarded to the
// SDK's own nn::fs::MountHost(name, root).  MountHost constructs the real SDK FileSystemAccessor /
// MountTable; this HLE creates no SDK object, handle or UID.
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "hle.h"

#define FS_MOUNT_DESC_SIZE 16u
#define FS_MOUNT_DESC_MAGIC 0x31534641u  // "AFS1" in little-endian byte order
#define FS_MOUNT_DESC_VERSION 1u
#define FS_MOUNT_NAME_MAX 0x100u
#define FS_IO_ERROR MAKE_RESULT(2, 4000)
#define FS_INVALID_ARG MAKE_RESULT(2, 6001)

static bool fs_guest_read(uint32_t addr, uint32_t n, void *dst) {
    mhgu_aot_result r = mhgu_aot_read(addr, n, dst);
    return r.status == MHGU_AOT_OK;
}

static bool fs_guest_write(uint32_t addr, uint32_t n, const void *src) {
    mhgu_aot_result r = mhgu_aot_write(addr, n, src);
    return r.status == MHGU_AOT_OK;
}

// The cache size this adapter really needs: a 16-byte descriptor followed by the NUL-terminated root,
// rounded up to 16 bytes; the 0x20 minimum is the descriptor-plus-shortest-path floor.  This is not a
// claim about a RomFS cache.
static bool fs_required_cache(const char *root, uint32_t *out) {
    if (!root || !out) return false;
    uint64_t bytes = (uint64_t)FS_MOUNT_DESC_SIZE + (uint64_t)strlen(root) + 1u;
    bytes = (bytes + 15u) & ~15ull;
    if (bytes < 0x20u) bytes = 0x20u;
    if (bytes > UINT32_MAX) return false;
    *out = (uint32_t)bytes;
    return true;
}

// Validate the guest mount name without a native dereference: a NUL must appear inside the bound.
static bool fs_read_name(uint32_t addr, char *out, size_t cap) {
    if (!out || cap == 0 || addr == 0) return false;
    for (size_t i = 0; i < cap; i++) {
        if ((uint64_t)addr + i >= GUEST_SPACE) return false;
        uint8_t ch = 0;
        if (!fs_guest_read((uint32_t)((uint64_t)addr + i), 1, &ch)) return false;
        out[i] = (char)ch;
        if (ch == 0) return i != 0;
    }
    return false;
}

// Call one SDK guest function with the current Cpu.  The whole Cpu is snapshotted first, so
// r4-r11, SP, LR, PC and flags return unchanged; only the callee's Result is kept in r0.
static void fs_call_result(Cpu *c, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t *result) {
    Cpu saved = *c;
    c->r[0] = a0;
    c->r[1] = a1;
    guest_call(c, fn);
    uint32_t r0 = c->r[0];
    *c = saved;
    c->r[0] = r0;
    if (result) *result = r0;
}

HLE_FUNC("_ZN2nn2fs22QueryMountRomCacheSizeEPj", fs_query_mount_rom_cache_size) {
    const char *root = rt_fs_asset_root();
    if (!root) { RET(FS_IO_ERROR); return; }
    uint32_t need = 0;
    if (!fs_required_cache(root, &need)) { RET(FS_IO_ERROR); return; }
    uint32_t out = c->r[0];
    if (out == 0 || (uint64_t)out + 4u > GUEST_SPACE) { RET(FS_INVALID_ARG); return; }
    if (!fs_guest_write(out, 4, &need)) { RET(FS_INVALID_ARG); return; }
    RET(0);
}

HLE_FUNC("_ZN2nn2fs8MountRomEPKcPvj", fs_mount_rom) {
    uint32_t name = c->r[0], cache = c->r[1], cache_size = c->r[2];
    const char *root = rt_fs_asset_root();
    if (!root) { RET(FS_IO_ERROR); return; }
    char local_name[FS_MOUNT_NAME_MAX];
    if (!fs_read_name(name, local_name, sizeof local_name)) { RET(FS_INVALID_ARG); return; }
    uint32_t need = 0;
    if (!fs_required_cache(root, &need)) { RET(FS_IO_ERROR); return; }
    if (cache == 0 || cache_size < need ||
        (uint64_t)cache + need > GUEST_SPACE) { RET(FS_INVALID_ARG); return; }

    // The SDK's own name rule is authoritative (it only scans to the NUL verified above).
    uint32_t check = loader_find_symbol("_ZN2nn2fs6detail14CheckMountNameEPKc");
    if (!check) { RET(FS_IO_ERROR); return; }
    uint32_t result = 0;
    fs_call_result(c, check, name, 0, &result);
    if (result != 0) { RET(result); return; }

    // The caller-owned cache records the real direct root that this adapter mounts.  It is not a
    // RomFS image and never holds a host pointer.
    uint32_t path_bytes = (uint32_t)strlen(root) + 1u;
    uint32_t desc[4] = {FS_MOUNT_DESC_MAGIC, FS_MOUNT_DESC_VERSION, path_bytes, 1u};
    if (!fs_guest_write(cache, FS_MOUNT_DESC_SIZE, desc)) { RET(FS_INVALID_ARG); return; }
    if (!fs_guest_write(cache + FS_MOUNT_DESC_SIZE, path_bytes, root)) {
        RET(FS_INVALID_ARG);
        return;
    }

    // Forward the original nn::fs::MountHost(name, root@cache+16); its Result is returned unchanged.
    uint32_t host = loader_find_symbol("_ZN2nn2fs9MountHostEPKcS2_");
    if (!host) { RET(FS_IO_ERROR); return; }
    fs_call_result(c, host, name, cache + FS_MOUNT_DESC_SIZE, &result);
    RET(result);
}
