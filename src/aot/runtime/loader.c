// NSO loading (AArch32 modules), REL relocation and symbol resolution -- Vita slice.
// Ported from MHGURecomp runtime/loader.c (MIT License, Copyright (c) 2026 Rokk).
// Adapted: no GUEST_BASE/plat_commit; every guest byte goes through the aot_memory bridge
// (map/read/write/borrow), each module becomes the same three views the upstream kernel_init
// registers, and only main + sdk are loaded.  subsdk/mod/NRO/plugin inputs are explicit
// unsupported failures in this slice, never silently skipped.
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/sysmem.h>

#include "aot_memory.h"
#include "os_mem.h"
#include "rt.h"

Module g_modules[MAX_MODULES];
int g_nmodules, g_nexefs;

enum { DT_NULL = 0, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7, DT_RELASZ = 8,
       DT_INIT = 12, DT_FINI = 13, DT_REL = 17, DT_RELSZ = 18, DT_PLTREL = 20, DT_JMPREL = 23,
       DT_INIT_ARRAY = 25, DT_FINI_ARRAY = 26, DT_INIT_ARRAYSZ = 27, DT_FINI_ARRAYSZ = 28 };
enum { R_ARM_NONE = 0, R_ARM_ABS32 = 2, R_ARM_TLS_TPOFF32 = 19, R_ARM_GLOB_DAT = 21, R_ARM_JUMP_SLOT = 22, R_ARM_RELATIVE = 23 };
enum { DT_STRSZ = 10 };
#define TLS_MODULE_SIZE 0x1000u   // the block of one module's __thread data (an NRO says no more about its TLS segment)
#define TLS_TOTAL_MAX 0x10000u    // a thread's block, all modules
static uint32_t tls_next = 8;     // the TCB (two words), then the modules' blocks
uint32_t loader_tls_block_size(void) { return tls_next > 8 ? tls_next : 0; }

typedef struct { uint32_t name, value, size; uint8_t info, other; uint16_t shndx; } Elf32Sym;

// MOD0 at mod0 (an offset in the image) -> the dynamic section's tables. Every offset must be inside the module's
// memory: a damaged NRO would otherwise read or write anywhere. false: they are not.
static bool in_module(const Module *m, uint32_t off, uint64_t n) { return off <= m->size && n <= m->size - off; }

static bool parse_dynamic(Module *m, uint32_t mod0) {
    if (!in_module(m, mod0, 8)) return false;
    if (LD32(m->base + mod0) != 0x30444F4Du) return false;  // "MOD0" in the file's little-endian layout
    uint32_t dyn_off = mod0 + LD32(m->base + mod0 + 4);
    if (!in_module(m, dyn_off, 8)) return false;
    m->dynamic = m->base + dyn_off;
    bool end = false;
    for (uint32_t off = dyn_off; in_module(m, off, 8); off += 8) {
        int32_t tag = (int32_t)LD32(m->base + off);
        uint32_t val = LD32(m->base + off + 4);
        if (tag == DT_NULL) { end = true; break; }
        switch (tag) {  // (addresses: inside the image)
        case DT_SYMTAB: case DT_STRTAB: case DT_INIT: case DT_FINI: case DT_INIT_ARRAY: case DT_FINI_ARRAY:
            if (!in_module(m, val, 4)) return false;
            break;
        case DT_HASH:  // (nbucket, nchain)
            if (!in_module(m, val, 8)) return false;
            break;
        default: break;
        }
        switch (tag) {  // (an address of 0 is no address: DT_INIT 0 is no initializer)
        case DT_SYMTAB: m->symtab = m->base + val; break;
        case DT_STRTAB: m->strtab = m->base + val; break;
        case DT_STRSZ: m->strsz = val; break;
        case DT_HASH: m->nsyms = LD32(m->base + val + 4); break;
        case DT_INIT: if (val) m->init = m->base + val; break;
        case DT_FINI: if (val) m->fini = m->base + val; break;
        case DT_INIT_ARRAY: if (val) m->init_array = m->base + val; break;
        case DT_INIT_ARRAYSZ: m->init_array_sz = val; break;
        case DT_FINI_ARRAY: if (val) m->fini_array = m->base + val; break;
        case DT_FINI_ARRAYSZ: m->fini_array_sz = val; break;
        default: break;
        }
    }
    // (DT_HASH's nchain is the symbol count: the symbol table has to hold that many entries)
    if (!end || (m->nsyms && !in_module(m, m->symtab - m->base, (uint64_t)m->nsyms * 16))) return false;
    // (the string table holds the names: a symbol's name offset is checked against its size when it is read)
    if (m->nsyms && (!m->strtab || !m->strsz || !in_module(m, m->strtab - m->base, m->strsz))) return false;
    if (m->init_array_sz && (!m->init_array || !in_module(m, m->init_array - m->base, m->init_array_sz))) return false;
    if (m->fini_array_sz && (!m->fini_array || !in_module(m, m->fini_array - m->base, m->fini_array_sz))) return false;
    return true;
}

// An LZ4 block -> the bytes it produced, or 0 when it is malformed (the caller compares the count with the
// segment's uncompressed size). Every length is checked as a remaining-byte difference before any pointer is
// formed past either end, so a damaged NSO fails instead of reading/writing outside the buffers; the byte copy
// is kept byte by byte so LZ4's legal overlap (off < ml) still works.
static size_t lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    const uint8_t *s = src, *se = src + srclen;
    uint8_t *d = dst, *de = dst + dstlen;
    while (s < se) {
        uint8_t tok = *s++;
        size_t lit = tok >> 4;
        if (lit == 15) {
            uint8_t b;
            do {
                if (s >= se) return 0;              // the length extension runs past the input
                b = *s++;
                if (lit > SIZE_MAX - b) return 0;   // the accumulated length cannot wrap
                lit += b;
            } while (b == 255);
        }
        if (lit > (size_t)(se - s) || lit > (size_t)(de - d)) return 0;
        if (lit) memcpy(d, s, lit);
        d += lit; s += lit;
        if (s == se) break;  // the last sequence is the literals alone: a complete block
        if ((size_t)(se - s) < 2) return 0;  // no room for the 2-byte offset
        size_t off = (size_t)s[0] | ((size_t)s[1] << 8);
        s += 2;
        size_t ml = tok & 15;
        if (ml == 15) {
            uint8_t b;
            do {
                if (s >= se) return 0;
                b = *s++;
                if (ml > SIZE_MAX - b) return 0;
                ml += b;
            } while (b == 255);
        }
        if (ml > SIZE_MAX - 4) return 0;
        ml += 4;
        size_t produced = (size_t)(d - dst);
        if (off == 0 || off > produced || ml > (size_t)(de - d)) return 0;
        const uint8_t *m = d - off;  // inside [dst, d): a match may overlap the bytes it produces
        while (ml--) *d++ = *m++;
    }
    return (size_t)(d - dst);
}

/* The NSO is read with sceIo into its own USER_RW memory block, NOT with fopen/malloc.
 * Measured on the device: the guest boot died at "FATAL: cannot load ux0:/data/mhxx/data/main"
 * even though the gate's sceIoGetstat had found the file and the original's magic is correct
 * (NSO0, verified in references).  read_file used newlib stdio + malloc, and the newlib heap is
 * deliberately only 16 MiB (_newlib_heap_size_user, so the guest keeps its pools) while main
 * alone is 13.63 MiB -- 85% of that heap before stdio's own buffers and any other allocation.
 * A failed malloc returned NULL, indistinguishable from a bad magic at the call site.  sceIo
 * plus a dedicated block removes both the heap ceiling and the stdio dependency, and matches
 * how the rest of this runtime (fs.c) and the platform log already do file I/O.
 * One block is live at a time: load_nso reads, relocates and releases before the next module. */
static SceUID g_nso_blk = (SceUID)-1;

static uint8_t *read_file(const char *path, size_t *len) {
    SceUID fd;
    SceOff n;
    SceUID blk;
    void *base = NULL;
    SceSSize got;

    fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return NULL;
    n = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (n <= 0) { (void)sceIoClose(fd); return NULL; }
    if (sceIoLseek(fd, 0, SCE_SEEK_SET) < 0) { (void)sceIoClose(fd); return NULL; }
    blk = sceKernelAllocMemBlock("nso_raw", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                                 (SceSize)(((size_t)n + 0xFFFu) & ~(size_t)0xFFFu), NULL);
    if (blk < 0) { (void)sceIoClose(fd); return NULL; }
    if (sceKernelGetMemBlockBase(blk, &base) < 0 || base == NULL) {
        (void)sceKernelFreeMemBlock(blk); (void)sceIoClose(fd); return NULL;
    }
    got = sceIoRead(fd, base, (SceSize)n);
    (void)sceIoClose(fd);
    if (got != (SceSSize)n) { (void)sceKernelFreeMemBlock(blk); return NULL; }
    g_nso_blk = blk;
    *len = (size_t)n;
    return (uint8_t *)base;
}

static void release_file(void) {
    if (g_nso_blk >= 0) {
        (void)sceKernelFreeMemBlock(g_nso_blk);
        g_nso_blk = (SceUID)-1;
    }
}

// The exact 1.4.0 build ids from references/repacks/switch_pack/modules.json (32 bytes each, never
// truncated to the 8-byte prefix runtime/main.c prints).
static const uint8_t MAIN_BUILD_ID[32] = {
    0xfb, 0x08, 0xf1, 0xd2, 0x0f, 0xd1, 0x20, 0x4f, 0xe7, 0x07, 0x06, 0x72, 0x77, 0x7f, 0x86, 0x9b,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
static const uint8_t SDK_BUILD_ID[32] = {
    0xcb, 0x8e, 0x7f, 0x9a, 0x74, 0xa4, 0xa8, 0x54, 0xff, 0x01, 0x34, 0x89, 0xec, 0xc1, 0xe8, 0xb0,
    0xde, 0xf2, 0x3a, 0x75, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
_Static_assert(sizeof MAIN_BUILD_ID == 32, "main build id");
_Static_assert(sizeof SDK_BUILD_ID == 32, "sdk build id");

static void hex_id(const uint8_t id[32], char out[65]) {
    static const char digits[] = "0123456789abcdef";
    for (uint32_t i = 0; i < 32; i++) {
        out[i * 2] = digits[id[i] >> 4];
        out[i * 2 + 1] = digits[id[i] & 15u];
    }
    out[64] = 0;
}

// Three views per module, exactly the kernel_init regions: text up to ro_off, rodata up to data_off,
// data through bss and the trailing page padding.  They are mapped R|W so the compressed segments and
// relocations can be written; final text R|X / rodata R permissions come after relocation.
static void map_or_fatal(const Module *m, uint32_t guest, uint32_t size, uint32_t type) {
    mhgu_aot_result r;
    if (size == 0) return;
    r = mhgu_aot_map(guest, size, type, MHGU_AOT_PERM_R | MHGU_AOT_PERM_W);
    if (r.status != MHGU_AOT_OK)
        FATAL("%s: map %08x+%x failed: status %d platform %d detail %u\n", m->name, guest, size,
              (int)r.status, r.platform_error, r.detail);
}

static void protect_or_fatal(const Module *m, uint32_t guest, uint32_t size, uint32_t perm, const char *what) {
    mhgu_aot_result r;
    if (size == 0) return;
    r = mhgu_aot_protect_view(guest, size, perm);
    if (r.status != MHGU_AOT_OK)
        FATAL("%s: %s %08x+%x -> perm %u failed: status %d platform %d detail %u\n", m->name, what,
              guest, size, perm, (int)r.status, r.platform_error, r.detail);
}

static uint32_t load_nso(Module *m, const char *path, uint32_t base, const uint8_t want_id[32]) {
    size_t len = 0;
    uint8_t *raw = read_file(path, &len);
    /* Three distinct failures, reported separately: the old single message could not tell a
     * failed read/allocation from a short file from a wrong magic, which is exactly the
     * ambiguity that hid this defect. */
    if (!raw)
        FATAL("cannot load %s: read failed (sceIo open/seek/read, or the USER_RW block allocation)\n",
              path);
    if (len < 0x100)
        FATAL("cannot load %s: only %zu bytes, an NSO header needs 0x100\n", path, len);
    if (memcmp(raw, "NSO0", 4) != 0)
        FATAL("cannot load %s: magic %02x %02x %02x %02x is not NSO0\n", path,
              raw[0], raw[1], raw[2], raw[3]);
    uint32_t flags = 0;
    memcpy(&flags, raw + 0xC, 4);
    uint32_t seg[3][3];  // file_off, mem_off, size
    for (int i = 0; i < 3; i++) memcpy(seg[i], raw + 0x10 + i * 0x10, 12);
    uint32_t bss = 0;
    memcpy(&bss, raw + 0x3C, 4);
    uint8_t got_id[32];
    memcpy(got_id, raw + 0x40, 32);
    if (memcmp(got_id, want_id, 32) != 0) {
        char got[65], want[65];
        hex_id(got_id, got);
        hex_id(want_id, want);
        FATAL("%s: build id %s is not the supported 32-byte id %s\n", path, got, want);
    }
    uint64_t image64 = (uint64_t)seg[2][1] + seg[2][2] + bss;
    if (seg[0][1] != 0 || image64 == 0 || image64 > 0x10000000u)
        FATAL("%s: unsupported image layout (text_off %x, image %llx)\n", path, seg[0][1],
              (unsigned long long)image64);
    if ((uint64_t)seg[1][1] < (uint64_t)seg[0][1] + seg[0][2] ||
        (uint64_t)seg[2][1] < (uint64_t)seg[1][1] + seg[1][2])
        FATAL("%s: text/rodata/data segments are not in ascending order\n", path);
    uint32_t size = (uint32_t)((image64 + (MHGU_AOT_PAGE_SIZE - 1u)) &
                               ~(uint64_t)(MHGU_AOT_PAGE_SIZE - 1u));
    for (int i = 0; i < 3; i++) {
        if ((uint64_t)seg[i][1] + seg[i][2] > size)
            FATAL("%s: segment %d is outside the image\n", path, i);
    }
    uint32_t text_view = seg[1][1] - seg[0][1];
    uint32_t ro_view = seg[2][1] - seg[1][1];
    uint32_t data_view = size - seg[2][1];
    map_or_fatal(m, base + seg[0][1], text_view, 3u);
    map_or_fatal(m, base + seg[1][1], ro_view, 3u);
    map_or_fatal(m, base + seg[2][1], data_view, 4u);
    for (int i = 0; i < 3; i++) {
        uint32_t csize = 0;
        memcpy(&csize, raw + 0x60 + i * 4, 4);
        if ((uint64_t)seg[i][0] + csize > len)
            FATAL("%s: segment %d is outside the file\n", path, i);
        if (!(flags & (1u << i))) {
            if (csize < seg[i][2])
                FATAL("%s: segment %d is shorter than its image size\n", path, i);
            if (seg[i][2] != 0) {
                mhgu_aot_result r = mhgu_aot_write(base + seg[i][1], seg[i][2], raw + seg[i][0]);
                if (r.status != MHGU_AOT_OK)
                    FATAL("%s: segment %d write failed: status %d platform %d bytes %u\n", path, i,
                          (int)r.status, r.platform_error, r.bytes_completed);
            }
        } else if (seg[i][2] != 0) {
            mhgu_aot_borrow *borrow = NULL;
            void *dst = NULL;
            mhgu_aot_result r = mhgu_aot_borrow_open(base + seg[i][1], seg[i][2], MHGU_AOT_PERM_W,
                                                     &borrow, &dst);
            if (r.status != MHGU_AOT_OK)
                FATAL("%s: segment %d borrow failed: status %d platform %d\n", path, i,
                      (int)r.status, r.platform_error);
            size_t got = lz4_decompress(raw + seg[i][0], csize, (uint8_t *)dst, seg[i][2]);
            r = mhgu_aot_borrow_close(&borrow);
            if (r.status != MHGU_AOT_OK)
                FATAL("%s: segment %d borrow close failed: status %d platform %d\n", path, i,
                      (int)r.status, r.platform_error);
            if (got != (size_t)seg[i][2])
                FATAL("lz4 %s seg %d: %zu != %u\n", path, i, got, seg[i][2]);
        }
    }
    release_file();
    m->base = base;
    m->size = size;
    m->text_off = seg[0][1]; m->text_size = seg[0][2];
    m->ro_off = seg[1][1];   m->ro_size = seg[1][2];
    m->data_off = seg[2][1]; m->data_size = seg[2][2] + bss;
    m->bss_size = bss;
    if (!parse_dynamic(m, LD32(base + 4))) FATAL("%s: MOD0 or the dynamic section is outside the image\n", path);
    LOG("loaded %-5s at %08x size %08x syms %u (3 views RW)\n", m->name, base, size, m->nsyms);
    // Mods are not part of this slice: no mods_patch_module call is invented.
    return (flags & 1u) ? 0u : seg[0][0];
}

typedef struct {
    const Module *m;
    mhgu_aot_borrow *sym_borrow;
    mhgu_aot_borrow *str_borrow;
    const Elf32Sym *syms;
    const char *strs;
} SymView;

// The symtab/strtab borrows are opened and closed by the calling thread for exactly this lookup; no
// pointer into guest memory outlives the call and no borrow record is stored in Module.
static void sym_view_open(const Module *m, SymView *v) {
    mhgu_aot_result r;
    void *p = NULL;
    memset(v, 0, sizeof *v);
    v->m = m;
    if (m->nsyms == 0) return;
    if (m->strsz == 0) FATAL("%s: symbols without a string table\n", m->name);
    r = mhgu_aot_borrow_open(m->symtab, (uint32_t)((uint64_t)m->nsyms * 16u), MHGU_AOT_PERM_R,
                             &v->sym_borrow, &p);
    if (r.status != MHGU_AOT_OK)
        FATAL("%s: symbol table borrow failed: status %d platform %d\n", m->name, (int)r.status,
              r.platform_error);
    v->syms = (const Elf32Sym *)p;
    r = mhgu_aot_borrow_open(m->strtab, m->strsz, MHGU_AOT_PERM_R, &v->str_borrow, &p);
    if (r.status != MHGU_AOT_OK) {
        mhgu_aot_result c = mhgu_aot_borrow_close(&v->sym_borrow);
        if (c.status != MHGU_AOT_OK)
            FATAL("%s: symbol table borrow close failed: status %d platform %d\n", m->name,
                  (int)c.status, c.platform_error);
        FATAL("%s: string table borrow failed: status %d platform %d\n", m->name, (int)r.status,
              r.platform_error);
    }
    v->strs = (const char *)p;
}

static void sym_view_close(SymView *v) {
    mhgu_aot_result r;
    if (v->str_borrow != NULL) {
        r = mhgu_aot_borrow_close(&v->str_borrow);
        if (r.status != MHGU_AOT_OK)
            FATAL("%s: string table borrow close failed: status %d platform %d\n", v->m->name,
                  (int)r.status, r.platform_error);
    }
    if (v->sym_borrow != NULL) {
        r = mhgu_aot_borrow_close(&v->sym_borrow);
        if (r.status != MHGU_AOT_OK)
            FATAL("%s: symbol table borrow close failed: status %d platform %d\n", v->m->name,
                  (int)r.status, r.platform_error);
    }
}

static const Elf32Sym *sym_in(const SymView *v, uint32_t i) { return &v->syms[i]; }

// a symbol's name, "" when the name is not inside the string table or not terminated there
static const char *symname_in(const SymView *v, const Elf32Sym *s) {
    if (s->name >= v->m->strsz) return "";
    const char *p = v->strs + s->name;
    return memchr(p, 0, v->m->strsz - s->name) ? p : "";
}

static void sym_read(const Module *m, uint32_t i, Elf32Sym *out) {
    mhgu_aot_result r;
    if (i >= m->nsyms) FATAL("%s: symbol %u of %u\n", m->name, i, m->nsyms);
    r = mhgu_aot_read(m->symtab + i * 16u, 16u, out);
    if (r.status != MHGU_AOT_OK)
        FATAL("%s: symbol %u read failed: status %d platform %d\n", m->name, i, (int)r.status,
              r.platform_error);
}

/* Only main imports from an as-yet untouched sdk. Keep indices, never
 * borrowed pointers, and prepend in reverse so duplicate names resolve
 * in exactly the same order as the linear lookup. Boot is single-threaded. */
enum { SDK_BUCKETS = 4096, SDK_LIMIT = 20490 };
static struct {
    uint16_t first[SDK_BUCKETS], next[SDK_LIMIT];
    const Module *owner;
} sdk_index;

static unsigned sdk_bucket(const char *s) {
    uint32_t h = 5381u;
    while (*s) h = h * 33u + (unsigned char)*s++;
    return h & (SDK_BUCKETS - 1u);
}

static void index_sdk(const Module *m) {
    SymView view;
    if (m->nsyms > SDK_LIMIT || m->nsyms < 2u) return;
    memset(sdk_index.first, 0, sizeof sdk_index.first);
    sym_view_open(m, &view);
    for (uint32_t i = m->nsyms; --i != 0u;) {
        const Elf32Sym *s = sym_in(&view, i);
        if (!s->shndx) continue;
        unsigned b = sdk_bucket(symname_in(&view, s));
        sdk_index.next[i] = sdk_index.first[b];
        sdk_index.first[b] = (uint16_t)i;
    }
    sym_view_close(&view);
    sdk_index.owner = m;
}

uint32_t loader_find_symbol(const char *name) {
    for (int mi = 0; mi < g_nmodules; mi++) {
        Module *m = &g_modules[mi];
        SymView view;
        sym_view_open(m, &view);
        bool indexed = m == sdk_index.owner;
        for (uint32_t i = indexed ? sdk_index.first[sdk_bucket(name)] : 1u;
             i && i < m->nsyms; i = indexed ? sdk_index.next[i] : i + 1u) {
            const Elf32Sym *s = sym_in(&view, i);
            if (s->shndx && !strcmp(symname_in(&view, s), name)) {
                uint32_t a = m->base + s->value;
                sym_view_close(&view);
                return a;
            }
        }
        sym_view_close(&view);
    }
    return 0;
}

bool loader_symbol_at(uint32_t addr, uint32_t *offset, char *name, size_t name_size) {
    uint32_t best_addr = 0;
    bool found = false;
    if (name == NULL || name_size == 0) return false;
    name[0] = 0;
    for (int mi = 0; mi < g_nmodules; mi++) {
        Module *m = &g_modules[mi];
        const char *best;
        SymView view;
        if (addr < m->base || addr >= m->base + m->size) continue;
        sym_view_open(m, &view);
        best = NULL;
        for (uint32_t i = 1; i < m->nsyms; i++) {
            const Elf32Sym *s = sym_in(&view, i);
            uint32_t a = m->base + s->value;
            if (s->shndx && (s->info & 0xF) == 2 && a <= addr && (!found || a > best_addr)) {
                best = symname_in(&view, s);
                best_addr = a;
                found = true;
            }
        }
        if (best != NULL) {  // copy before closing the borrow: no guest pointer escapes
            size_t n = strlen(best);
            if (n >= name_size) n = name_size - 1;
            memcpy(name, best, n);
            name[n] = 0;
        }
        sym_view_close(&view);
    }
    if (offset != NULL) *offset = found ? addr - best_addr : 0;
    return found;
}

// plugin: a module loaded at run time (it only tags the log line). An import nothing provides has no address:
// a NULL host function would only fake success (r0 = r1 = 0) at every call, so the load stops instead.
/* A weak undefined import binds to 0 (resolve below).  If the guest later calls that slot, dispatch
 * can only report "no function at 0", which names nothing.  One earlier suspect has been cleared:
 * nnosGetDefaultUserExceptionStackForApplication's only call site (sdk_008.c:16553) sits behind
 * "if (the loaded GOT word == 0) goto L_24a33a8" a few lines above, so a zero binding is skipped and
 * never called.  Record the names as they bind, copying them because the
 * string-table borrow closes when resolve returns, so the boot log states up front which symbols are
 * callable-as-zero.  Recorded per module and logged at the end of that module's relocation. */
#define WEAK_ZERO_REPORT_MAX 24
static uint32_t g_weak_zero_total;
static char g_weak_zero_names[WEAK_ZERO_REPORT_MAX][48];

static uint32_t resolve(Module *m, uint32_t symidx, bool plugin) {
    SymView view;
    const Elf32Sym *s;
    const char *name;
    uint32_t result;

    sym_view_open(m, &view);
    s = sym_in(&view, symidx);
    name = symname_in(&view, s);
    if (s->shndx) {
        result = m->base + s->value;
    } else {
        HostFn impl = hle_lookup_impl(name);
        if (impl != NULL) {
            result = hle_register(name, impl);  // a host implementation wins over the guest SDK's
        } else {
            uint32_t a = loader_find_symbol(name);
            if (a != 0) {
                result = a;
            } else if ((s->info >> 4) == 2) {
                result = 0;  // weak undefined
                if (g_weak_zero_total < WEAK_ZERO_REPORT_MAX && name && name[0])
                    snprintf(g_weak_zero_names[g_weak_zero_total],
                             sizeof g_weak_zero_names[0], "%s", name);
                g_weak_zero_total++;
            } else {
                // The name lives in the string table borrow: log it while both borrows are open, then close
                // them before FATAL (whose message must not touch the closed name) and leave the maps as they
                // are. No hle_register(name, NULL): that fake binding exists only to make calls "succeed".
                LOG("[loader] %s%s: strong import %s has no provider\n", m->name, plugin ? " (plugin)" : "", name);
                sym_view_close(&view);
                FATAL("%s: a strong import has no provider (the log names it); not continuing\n", m->name);
            }
        }
    }
    sym_view_close(&view);
    return result;
}

// false: a plugin this port can't relocate (logged); the game's own modules can't fail (FATAL)
static bool relocate_rows(Module *m, bool plugin, const uint8_t *ro, uint8_t *data) {
    uint32_t rel = 0, relsz = 0, jmprel = 0, pltsz = 0, pltrel = DT_REL;
    g_weak_zero_total = 0;  // the zero-bound list is reported per module
    for (uint32_t off = m->dynamic; ; off += 8) {
        int32_t tag = (int32_t)LD32(off);
        uint32_t val = LD32(off + 4);
        if (tag == DT_NULL) break;
        if (tag == DT_REL) rel = m->base + val;
        if (tag == DT_RELSZ) relsz = val;
        if (tag == DT_JMPREL) jmprel = m->base + val;
        if (tag == DT_PLTRELSZ) pltsz = val;
        if (tag == DT_PLTREL) pltrel = val;
        if (tag == DT_RELA) {
            if (!plugin) FATAL("%s: RELA relocations in an AArch32 module\n", m->name);
            LOG("[loader] %s: RELA relocations in an AArch32 module: not loaded\n", m->name);
            return false;
        }
    }
    if (pltrel != DT_REL) {
        if (!plugin) FATAL("%s: PLT uses RELA\n", m->name);
        LOG("[loader] %s: PLT uses RELA: not loaded\n", m->name);
        return false;
    }
    int unresolved = 0;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t tab = pass ? jmprel : rel, n = (pass ? pltsz : relsz) / 8;
        if (n && !in_module(m, tab - m->base, (uint64_t)n * 8)) {
            if (!plugin) FATAL("%s: relocation table outside the module\n", m->name);
            LOG("[loader] %s: relocation table outside the module: not loaded\n", m->name);
            return false;
        }
        /* The fast path is confined to the two pinned module views. Keep
         * the original checked bridge for split tables and other targets. */
        uint32_t ro_base = m->base + m->ro_off;
        uint32_t ro_bytes = m->data_off - m->ro_off;
        const uint8_t *rows = NULL;
        if (ro && n && tab >= ro_base && (uint64_t)(tab - ro_base) + n * 8ull <= ro_bytes)
            rows = ro + (tab - ro_base);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t off, info;
            if (rows) {
                memcpy(&off, rows + 8u * i, 4);
                memcpy(&info, rows + 8u * i + 4u, 4);
            } else {
                off = LD32(tab + 8 * i);
                info = LD32(tab + 8 * i + 4);
            }
            uint32_t where = m->base + off, type = info & 0xFF, si = info >> 8;
            if (type != R_ARM_NONE && !in_module(m, off, 4)) {
                if (!plugin) FATAL("%s: relocation at %08x outside the module\n", m->name, off);
                LOG("[loader] %s: relocation at %08x is outside the module: not loaded\n", m->name, off);
                return false;
            }
            bool needs_sym = type == R_ARM_ABS32 || type == R_ARM_GLOB_DAT || type == R_ARM_JUMP_SLOT ||
                             (type == R_ARM_TLS_TPOFF32 && si);
            if (needs_sym && si >= m->nsyms) {
                if (!plugin) FATAL("%s: relocation of symbol %u of %u\n", m->name, si, m->nsyms);
                LOG("[loader] %s: relocation of symbol %u, there are %u: not loaded\n", m->name, si, m->nsyms);
                return false;
            }
            if (data && off >= m->data_off && type == R_ARM_RELATIVE) {
                uint8_t *dst = data + (off - m->data_off);
                uint32_t v;
                memcpy(&v, dst, 4);
                v += (m->expected && v > m->size ? m->expected : m->base);
                memcpy(dst, &v, 4);
                continue;
            }
            if (ro && data && off >= m->data_off && needs_sym && type != R_ARM_TLS_TPOFF32 &&
                m->symtab >= ro_base &&
                (uint64_t)(m->symtab - ro_base) + (si + 1ull) * sizeof(Elf32Sym) <= ro_bytes) {
                Elf32Sym sym;
                memcpy(&sym, ro + (m->symtab - ro_base) + si * sizeof sym, sizeof sym);
                if (sym.shndx) {
                    uint8_t *dst = data + (off - m->data_off);
                    uint32_t value = m->base + sym.value;
                    uint32_t addend = 0;
                    if (type == R_ARM_ABS32 && value) memcpy(&addend, dst, 4);
                    if (value >= HLE_BASE && value < HLE_BASE + HLE_SIZE) unresolved++;
                    value += addend;
                    memcpy(dst, &value, 4);
                    continue;
                }
            }
            switch (type) {
            case R_ARM_NONE: break;
            case R_ARM_RELATIVE: {  // (a mod's subsdk elsewhere than expected: an address outside its own image is
                // one of main's, from where the game's layout puts the subsdk: see loader_load)
                uint32_t v = LD32(where);
                ST32(where, v + (m->expected && v > m->size ? m->expected : m->base));
                break;
            }
            case R_ARM_ABS32: {
                uint32_t s = resolve(m, si, plugin);
                ST32(where, s ? s + LD32(where) : 0);
                if (s >= HLE_BASE && s < HLE_BASE + HLE_SIZE) unresolved++;
                break;
            }
            case R_ARM_GLOB_DAT:
            case R_ARM_JUMP_SLOT: {
                uint32_t s = resolve(m, si, plugin);
                ST32(where, s);
                if (s >= HLE_BASE && s < HLE_BASE + HLE_SIZE) unresolved++;
                break;
            }
            case R_ARM_TLS_TPOFF32: {  // initial-exec __thread data: the variable's offset from the thread pointer
                // (the module's block is after the TCB; the variable's offset in it is the symbol's value, or the
                // addend for a local one. A variable of another module is not ours to place.)
                Elf32Sym sym_buf;
                const Elf32Sym *s = NULL;
                if (si) { sym_read(m, si, &sym_buf); s = &sym_buf; }
                if (!plugin || (s && !s->shndx)) {
                    if (!plugin) FATAL("%s: TLS relocation\n", m->name);
                    LOG("[loader] %s: __thread data of another module (offset %08x) is not supported: not loaded\n", m->name, off);
                    return false;
                }
                if (!m->tls_size) {
                    if (tls_next + TLS_MODULE_SIZE > TLS_TOTAL_MAX) {
                        LOG("[loader] %s: no room left for its __thread data: not loaded\n", m->name);
                        return false;
                    }
                    m->tls_off = tls_next, m->tls_size = TLS_MODULE_SIZE;
                    tls_next += TLS_MODULE_SIZE;
                }
                uint32_t v = (s ? s->value : 0) + LD32(where);
                if (v >= m->tls_size) {
                    LOG("[loader] %s: a __thread variable at %x is past the %x bytes kept for them: not loaded\n", m->name, v, m->tls_size);
                    return false;
                }
                ST32(where, m->tls_off + v);
                break;
            }
            default:
                if (!plugin) FATAL("%s: reloc type %u\n", m->name, type);
                LOG("[loader] %s: relocation type %u (offset %08x) is not supported: not loaded\n", m->name, type, off);
                return false;
            }
        }
    }
    LOG("relocated %-5s (%d imports bound to host functions)\n", m->name, unresolved);
    if (g_weak_zero_total != 0) {
        LOG("[loader] %s: %u weak imports bound to 0; a later call to address 0 is one of these\n",
            m->name, g_weak_zero_total);
        for (uint32_t i = 0; i < g_weak_zero_total && i < WEAK_ZERO_REPORT_MAX; i++)
            LOG("[loader] %s: zero-bound[%u] %s\n", m->name, i, g_weak_zero_names[i]);
        if (g_weak_zero_total > WEAK_ZERO_REPORT_MAX)
            LOG("[loader] %s: ... %u more not listed\n", m->name,
                g_weak_zero_total - WEAK_ZERO_REPORT_MAX);
    }
    return true;
}

bool loader_moved(uint32_t addr, uint32_t slack, int32_t *shift) {
    for (int i = 2; i < g_nexefs; i++) {
        const Module *m = &g_modules[i];
        if (m->expected && addr + slack >= m->expected && addr < m->expected + m->size + slack) {
            *shift = (int32_t)(m->base - m->expected);
            return true;
        }
    }
    return false;
}

void loader_load(const char *exefs) {
    char path[1100];
    uint32_t offsets[2];
    static const struct { const char *name; uint32_t base; const uint8_t *id; } mods[] = {
        {"main", MAIN_BASE, MAIN_BUILD_ID},
        {"sdk", SDK_BASE, SDK_BUILD_ID},
    };
    if (exefs == NULL || exefs[0] == 0) FATAL("loader_load: empty exefs directory\n");
    // exefs/subsdk0 is this game's own unmodified Nintendo SDK media library (nnMedia/OMX), and the baseline
    // never maps or runs it: a game's subsdk0 only takes room in the layout (only a mod's subsdk0 is loaded
    // and interpreted).  It is therefore identified by its full 32-byte build id and left to the Vita media
    // HLE; any other subsdk/mod input stays a hard unsupported failure, never a silent skip.  No subsdk is
    // mapped, relocated or executed here.
    static const uint8_t MEDIA_BUILD_ID[32] = {
        0xc2, 0x77, 0x4f, 0xa4, 0xca, 0xce, 0x9e, 0xcc, 0x6a, 0x71, 0x2b, 0xfc, 0x83, 0x92, 0x14, 0xc1,
        0x95, 0x15, 0xf3, 0x6e,  // (the 20-byte id of that exact file, zero-padded to the 32 header bytes)
    };
    _Static_assert(sizeof MEDIA_BUILD_ID == 32, "media build id");
    for (int k = 0; k < 10; k++) {
        uint8_t hdr[0x100];
        size_t got;
        bool read_err;
        int read_errno, close_errno = 0;
        FILE *f;
        snprintf(path, sizeof path, "%s/subsdk%d", exefs, k);
        f = fopen(path, "rb");
        if (f == NULL) {
            // (not there: this game ships no such subsdk.  Any other fopen error is a real I/O failure.)
            if (errno == ENOENT) continue;
            FATAL("%s: fopen failed (errno %d)\n", path, errno);
        }
        got = fread(hdr, 1, sizeof hdr, f);
        read_err = ferror(f) != 0;
        read_errno = read_err ? errno : 0;
        if (fclose(f) != 0) close_errno = errno;  // (always closed before any decision below)
        if (read_err) FATAL("%s: read error on the header (errno %d)\n", path, read_errno);
        if (got != sizeof hdr) FATAL("%s: %zu of %zu header bytes; unsupported\n", path, got, sizeof hdr);
        if (close_errno != 0) FATAL("%s: close failed (errno %d)\n", path, close_errno);
        if (k != 0) FATAL("%s: subsdk%d is a mod input; not supported in this runtime slice\n", path, k);
        if (memcmp(hdr, "NSO0", 4) != 0)
            FATAL("%s: subsdk0 is not an NSO0 module (a mod); not supported in this runtime slice\n", path);
        if (memcmp(hdr + 0x40, MEDIA_BUILD_ID, 32) != 0) {
            char got_id[65], want_id[65];
            hex_id(hdr + 0x40, got_id);
            hex_id(MEDIA_BUILD_ID, want_id);
            FATAL("%s: subsdk0 build id %s is not the original Nintendo media id %s; unsupported\n",
                  path, got_id, want_id);
        }
        LOG("[loader] original Nintendo media subsdk0 identified; not mapped/executed as in baseline; "
            "Vita media HLE still required\n");
    }
    for (unsigned i = 0; i < 2; i++) {
        Module *m = &g_modules[g_nmodules++];
        m->name = mods[i].name;
        snprintf(path, sizeof path, "%s/%s", exefs, m->name);
        offsets[i] = load_nso(m, path, mods[i].base, mods[i].id);
    }
    g_nexefs = g_nmodules;
    if (g_nmodules == 2) index_sdk(&g_modules[1]);
    for (int i = 0; i < g_nmodules; i++) {
        Module *m = &g_modules[i];
        mhgu_aot_borrow *rpin = NULL, *dpin = NULL;
        void *ro = NULL, *data = NULL;
        if (i != 0) sdk_index.owner = NULL;
        if (mhgu_aot_borrow_open(m->base + m->ro_off, m->data_off - m->ro_off,
                                 MHGU_AOT_PERM_R, &rpin, &ro).status != MHGU_AOT_OK)
            ro = NULL;
        if (mhgu_aot_borrow_open(m->base + m->data_off, m->size - m->data_off,
                                 MHGU_AOT_PERM_R | MHGU_AOT_PERM_W, &dpin, &data).status != MHGU_AOT_OK)
            data = NULL;
        bool ok = relocate_rows(m, false, ro, data);
        if (dpin && mhgu_aot_borrow_close(&dpin).status != MHGU_AOT_OK)
            FATAL("%s: data relocation borrow close failed\n", m->name);
        if (rpin && mhgu_aot_borrow_close(&rpin).status != MHGU_AOT_OK)
            FATAL("%s: rodata relocation borrow close failed\n", m->name);
        if (!ok) FATAL("%s: relocation failed\n", m->name);
    }
    for (int i = 0; i < g_nmodules; i++) {
        Module *m = &g_modules[i];
        protect_or_fatal(m, m->base + m->text_off, m->ro_off - m->text_off,
                         MHGU_AOT_PERM_R | MHGU_AOT_PERM_X, "text");
        protect_or_fatal(m, m->base + m->ro_off, m->data_off - m->ro_off, MHGU_AOT_PERM_R, "rodata");
        // Retain direct access to literal data in the offline uncompressed NSO.
        if (offsets[i]) {
            snprintf(path, sizeof path, "%s/%s", exefs, m->name);
            uint32_t saved = mhgu_aot_cache_literals(m->base + m->text_off,
                m->ro_off - m->text_off, path, offsets[i], m->text_size);
            LOG("[loader] %s literal cache saved %u bytes\n", m->name, saved);
        }
        // data stays R|W, exactly the third kernel_init region.
    }
    LOG("[loader] main+sdk mapped, relocated and finalized (text R|X, rodata R, data R|W); "
        "kernel/dispatch/entry and HLE are external\n");
}

uint32_t loader_module_symbol(const Module *m, const char *name) {
    SymView view;
    uint32_t result = 0;
    sym_view_open(m, &view);
    for (uint32_t i = 1; i < m->nsyms; i++) {
        const Elf32Sym *s = sym_in(&view, i);
        if (s->shndx && !strcmp(symname_in(&view, s), name)) {
            result = m->base + s->value;
            break;
        }
    }
    sym_view_close(&view);
    return result;
}

// NRO: a flat image (file offsets are memory offsets) with the segment table at 0x20 and the bss size at 0x38
Module *loader_load_nro(const char *name, const uint8_t *data, size_t len, uint32_t base) {
    // Unsupported in this slice: no NRO image is parsed, no Module is published, nothing is allocated.
    (void)data;
    (void)len;
    (void)base;
    LOG("[loader] %s: NRO/plugin modules are not supported in this runtime slice\n",
        name != NULL ? name : "(null)");
    return NULL;
}
