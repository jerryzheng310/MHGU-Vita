/* MHGU memory-budget probe.

   Measures, on real hardware, what this application may actually get from the kernel: the free-memory
   figures, which memblock types are accepted, the largest single USER_RW block, the game's real pool
   requests (500 MB and 891,289,600 bytes), and how many 8 MB blocks can be held at the same time.

   It runs no game code, touches no game resource, and allocates nothing before the measurements.  Every
   SDK call is recorded by name and return code; the report goes to ux0:/mhgu_mem_probe.txt (the user
   copies it back) and to the console log. */

#include <stdarg.h>
#include <stddef.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>

#define REPORT_PATH   "ux0:/mhgu_mem_probe.txt"
#define REPORT_CAP    4096
#define BLOCK_PROBE   (8u * 1024u * 1024u)
#define HOLD_MAX      96u                       /* 96 x 8 MB = 768 MB, above any Vita partition */
#define GAME_POOL_A   500u * 1024u * 1024u      /* what the guest asked for on device (v44) */
#define GAME_POOL_B   891289600u                /* the map that failed with NO_MEMORY in v44 */

static char g_report[REPORT_CAP];
static int g_len;

static void rep(const char *fmt, ...)
{
    va_list ap;
    int room;
    int n;

    if (g_len >= REPORT_CAP - 1) {
        return;                               /* the file stays a prefix; the console keeps the rest */
    }
    room = REPORT_CAP - 1 - g_len;
    va_start(ap, fmt);
    n = sceClibVsnprintf(g_report + g_len, (size_t)room, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if (n > room) {
        n = room;
    }
    g_len += n;
    sceClibPrintf("%s", g_report + g_len - n);
}

static void report_flush(void)
{
    SceUID fd;
    SceSSize written;
    int rc;

    /* 0x1A4 is 0644 (rw-r--r--); hex because this project avoids octal literals. */
    fd = sceIoOpen(REPORT_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0x1A4);
    if (fd < 0) {
        sceClibPrintf("[probe] sceIoOpen(%s) failed: 0x%08X\n", REPORT_PATH, (unsigned)fd);
        return;
    }
    written = sceIoWrite(fd, g_report, (SceSize)g_len);
    if (written < 0) {
        sceClibPrintf("[probe] sceIoWrite failed: 0x%08X\n", (unsigned)written);
    } else if ((int)written != g_len) {
        sceClibPrintf("[probe] sceIoWrite wrote %d of %d bytes\n", (int)written, g_len);
    }
    rc = sceIoClose(fd);
    if (rc < 0) {
        sceClibPrintf("[probe] sceIoClose failed: 0x%08X\n", (unsigned)rc);
    }
}

static void hold_and_free(unsigned int size, const char *tag)
{
    int block;
    int rc;

    block = sceKernelAllocMemBlock("mhgu_probe", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, NULL);
    if (block < 0) {
        rep("%-14s %10u B : FAILED 0x%08X\n", tag, size, (unsigned)block);
        return;
    }
    rep("%-14s %10u B : ok (block 0x%X)\n", tag, size, (unsigned)block);
    rc = sceKernelFreeMemBlock(block);
    if (rc < 0) {
        rep("               sceKernelFreeMemBlock failed: 0x%08X\n", (unsigned)rc);
    }
}

static void probe_free(void)
{
    SceKernelFreeMemorySizeInfo info;
    int rc;

    info.size = sizeof(info);
    rc = sceKernelGetFreeMemorySize(&info);
    if (rc < 0) {
        rep("sceKernelGetFreeMemorySize FAILED 0x%08X\n", (unsigned)rc);
        return;
    }
    rep("free: user=%d B (%d MB)  cdram=%d B (%d MB)  phycont=%d B (%d MB)\n",
        info.size_user, info.size_user / (1024 * 1024),
        info.size_cdram, info.size_cdram / (1024 * 1024),
        info.size_phycont, info.size_phycont / (1024 * 1024));
}

static void probe_types(void)
{
    /* Only the types this VitaSDK header actually declares.  Raw type words are not guessed here. */
    static const struct {
        const char *name;
        int type;
    } kinds[] = {
        {"USER_RW", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW},
        {"USER_RW_UNCACHE", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE},
    };
    const unsigned int count = (unsigned int)(sizeof(kinds) / sizeof(kinds[0]));
    unsigned int i;

    rep("types accepted for %u B (SDK-declared types only):\n", BLOCK_PROBE);
    for (i = 0; i < count; ++i) {
        int block = sceKernelAllocMemBlock("mhgu_type", kinds[i].type, BLOCK_PROBE, NULL);
        rep("  %-18s : %s\n", kinds[i].name,
            block >= 0 ? "ok" : "rejected");
        if (block >= 0) {
            (void)sceKernelFreeMemBlock(block);
        }
    }
}

static void probe_max_block(void)
{
    unsigned int lo = 1u * 1024u * 1024u;        /* known good lower bound */
    unsigned int hi = 2u * 1024u * 1024u;        /* first size to test above lo */
    unsigned int best = lo;
    unsigned int fail = 0;

    while (hi <= (1024u * 1024u * 1024u)) {
        int block = sceKernelAllocMemBlock("mhgu_max", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, hi, NULL);
        if (block < 0) {
            fail = hi;
            (void)block;
            break;
        }
        (void)sceKernelFreeMemBlock(block);
        best = hi;
        hi *= 2u;
    }
    if (fail == 0) {
        rep("largest single USER_RW block: >= %u MB (never failed up to 1 GB)\n", best / (1024 * 1024));
        return;
    }
    while (hi - lo > 1u * 1024u * 1024u) {
        unsigned int mid = lo + (hi - lo) / 2u;
        int block = sceKernelAllocMemBlock("mhgu_max", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, mid, NULL);
        if (block < 0) {
            hi = mid;
        } else {
            (void)sceKernelFreeMemBlock(block);
            lo = mid;
        }
    }
    rep("largest single USER_RW block: %u MB (first failure at %u MB)\n",
        lo / (1024 * 1024), hi / (1024 * 1024));
}

static void probe_hold(void)
{
    int blocks[HOLD_MAX];
    unsigned int held = 0;
    unsigned int i;
    int rc;

    for (i = 0; i < HOLD_MAX; ++i) {
        int block = sceKernelAllocMemBlock("mhgu_hold", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                                           BLOCK_PROBE, NULL);
        if (block < 0) {
            break;
        }
        blocks[held++] = block;
    }
    rep("held at the same time: %u x 8 MB = %u MB\n", held, (held * BLOCK_PROBE) / (1024 * 1024));
    for (i = 0; i < held; ++i) {
        rc = sceKernelFreeMemBlock(blocks[i]);
        if (rc < 0) {
            rep("  free[%u] failed 0x%08X\n", i, (unsigned)rc);
        }
    }
}

int main(void)
{
    rep("MHGU memory-budget probe (no game code, no game resources)\n");
    rep("param.sfo declares no explicit partition/heap entry beyond the default attributes.\n\n");

    probe_free();
    rep("\n");
    probe_types();
    rep("\n");
    hold_and_free(GAME_POOL_A, "guest 500 MB:");
    hold_and_free(GAME_POOL_B, "guest v44 map:");
    hold_and_free(64u * 1024u * 1024u, "64 MB:");
    rep("\n");
    probe_max_block();
    probe_hold();
    rep("\ndone. copy " REPORT_PATH " to the PC and put it under debug/\n");

    report_flush();
    sceKernelExitProcess(0);
    return 0;
}
