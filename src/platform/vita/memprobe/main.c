/* MHGU memory-budget probe.

   Measures, on real hardware, what this application may actually get from the kernel: the free-memory
   figures, which memblock types are accepted, the largest single USER_RW block, the game's real pool
   requests (500 MB and 891,289,600 bytes), and how many 8 MB blocks can be held at the same time.

   It runs no game code and touches no game resource.  Every SDK call is recorded by name and return code.

   Three output channels, added one per failed device test: the report file (several candidate paths, each
   attempt recorded), the drawn frame, and - new in v5 - a system notification toast, which needs neither a
   display nor a file system.  The toast carries the numbers themselves, so the answer survives even when
   both other channels are unavailable on the device. */

#include <stdarg.h>
#include <stddef.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/notificationutil.h>
#include <psp2/sysmodule.h>

#include "../res_screen.h"   /* relative so the include resolves with or without -I flags */

#define REPORT_CAP     4096
#define BLOCK_PROBE    (8u * 1024u * 1024u)
#define HOLD_MAX       96u                       /* 96 x 8 MB = 768 MB, above any Vita partition */
#define GAME_POOL_A    (500u * 1024u * 1024u)    /* what the guest asked for on device (v44) */
#define GAME_POOL_B    891289600u                /* the map that failed with NO_MEMORY in v44 */
#define GAME_POOL_C    (64u * 1024u * 1024u)

/* Candidate paths, tried in order; a parent directory is created first where one is needed.
 *
 * ux0:/data/mhxx/ is the directory the port's own trace/runtime logs already write on hardware, so it is
 * the first candidate that has a working precedent; ux0:/data is created before it, exactly as trace.c
 * does.  The ux0: root and ux0:/data/<TITLE_ID>/ are kept because they are what v1-v4 tried (and what the
 * emulator accepted), savedata0: because the system mounts it for a title's own save slot, urfs0: because
 * usbfilefs may be loaded.  Every attempt's return code is recorded. */
#define TARGET_COUNT   5
static const char *const g_target[TARGET_COUNT] = {
    "ux0:/data/mhxx/mhgu_mem_probe.txt",
    "ux0:/mhgu_mem_probe.txt",
    "ux0:/data/MHGU00045/mhgu_mem_probe.txt",
    "savedata0:/mhgu_mem_probe.txt",
    "urfs0:/mhgu_mem_probe.txt",
};
static const char *const g_target_dir[TARGET_COUNT] = {
    "ux0:/data/mhxx",
    0,
    "ux0:/data/MHGU00045",
    0,
    0,
};
static int g_target_writable[TARGET_COUNT];
static int g_target_rc[TARGET_COUNT];

static char g_report[REPORT_CAP];
static int g_len;

/* Headline lines, drawn on screen first so a photograph is enough. */
#define HEAD_COUNT 5
static char g_head[HEAD_COUNT][48];


/* A system notification toast.  It is the only channel that needs neither a display nor a file system, so
 * it is what proves the process reached this line on hardware.  The text is UTF-16; ASCII is widened here
 * one character at a time and a non-ASCII byte is dropped rather than transliterated. */
static int notif(const char *ascii)
{
    SceWChar16 wide[96];
    size_t i = 0;
    int rc;

    while (ascii[i] != '\0' && i < (sizeof(wide) / sizeof(wide[0])) - 1u) {
        wide[i] = (SceWChar16)(unsigned char)ascii[i];
        i++;
    }
    wide[i] = 0;
    rc = sceNotificationUtilSendNotification(wide);
    sceClibPrintf("[probe] notif \"%s\" rc=0x%08X\n", ascii, (unsigned)rc);
    return rc;
}

static void head_set(unsigned int row, const char *fmt, ...)
{
    va_list ap;

    if (row >= HEAD_COUNT) {
        return;
    }
    va_start(ap, fmt);
    (void)sceClibVsnprintf(g_head[row], sizeof(g_head[row]), fmt, ap);
    va_end(ap);
    g_head[row][sizeof(g_head[row]) - 1] = '\0';
}

static void rep(const char *fmt, ...)
{
    va_list ap;
    int room;
    int n;

    if (g_len >= REPORT_CAP - 1) {
        return;                       /* the file stays a prefix; the console keeps the rest */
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

/* One open/write/close cycle.  Returns the number of bytes written, or the first negative SDK code. */
static int write_path(const char *path, const char *data, int len)
{
    SceUID fd;
    SceSSize written;
    int rc;

    fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0x1A4 /* 0644 */);
    if (fd < 0) {
        return (int)fd;
    }
    written = sceIoWrite(fd, data, (SceSize)len);
    if (written < 0) {
        rc = (int)written;
        (void)sceIoClose(fd);
        return rc;
    }
    /* A negative close does not undo a successful write: the payload reached the file, so the target is
       writable.  v2 treated the close code as writability and switched the report channel off under
       Vita3K, which is why the file there held only the 1-byte marker. */
    rc = sceIoClose(fd);
    if (rc < 0) {
        rep("  (sceIoClose %s rc=0x%08X, after %d bytes written)\n", path, (unsigned)rc, (int)written);
    }
    return (int)written;
}

/* Writes the report as it stands to every candidate path - no separate marker pass, so a path is only
 * ever judged by the real payload.  The byte count is captured before the loop because every attempt is
 * itself recorded in the report. */
static void targets_write(const char *pass)
{
    int len = g_len;
    int i;

    for (i = 0; i < TARGET_COUNT; i++) {
        int rc;

        if (g_target_dir[i] != 0) {
            (void)sceIoMkdir(g_target_dir[i], 0x1FF /* 0777 */);
        }
        rc = write_path(g_target[i], g_report, len);
        g_target_rc[i] = rc;
        g_target_writable[i] = (rc == len) ? 1 : 0;
        if (g_target_writable[i]) {
            rep("write %s %-38s : ok, %d bytes\n", pass, g_target[i], rc);
        } else {
            rep("write %s %-38s : rejected (rc=0x%08X of %d bytes)\n", pass, g_target[i],
                (unsigned)rc, len);
        }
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
        head_set(1, "GETFREE FAILED %08X", (unsigned)rc);
        return;
    }
    rep("free: user=%d B (%d MB)  cdram=%d B (%d MB)  phycont=%d B (%d MB)\n",
        info.size_user, info.size_user / (1024 * 1024),
        info.size_cdram, info.size_cdram / (1024 * 1024),
        info.size_phycont, info.size_phycont / (1024 * 1024));
    head_set(1, "FREE USER=%dMB CDRAM=%dMB PHY=%dMB",
             info.size_user / (1024 * 1024), info.size_cdram / (1024 * 1024),
             info.size_phycont / (1024 * 1024));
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
    for (i = 0u; i < count; ++i) {
        int block = sceKernelAllocMemBlock("mhgu_type", kinds[i].type, BLOCK_PROBE, NULL);
        rep("  %-18s : %s\n", kinds[i].name, block >= 0 ? "ok" : "rejected");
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
            break;
        }
        (void)sceKernelFreeMemBlock(block);
        best = hi;
        hi *= 2u;
    }
    if (fail == 0u) {
        rep("largest single USER_RW block: >= %u MB (never failed up to 1 GB)\n",
            best / (1024 * 1024));
        head_set(2, "MAX BLOCK >= %dMB (no fail <=1GB)", best / (1024 * 1024));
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
    head_set(2, "MAX BLOCK %dMB (FAIL AT %dMB)", lo / (1024 * 1024), hi / (1024 * 1024));
}

static void probe_hold(void)
{
    int blocks[HOLD_MAX];
    unsigned int held = 0u;
    unsigned int i;
    int rc;

    for (i = 0u; i < HOLD_MAX; ++i) {
        int block = sceKernelAllocMemBlock("mhgu_hold", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                                           BLOCK_PROBE, NULL);
        if (block < 0) {
            break;
        }
        blocks[held++] = block;
    }
    rep("held at the same time: %u x 8 MB = %u MB\n", held, (held * BLOCK_PROBE) / (1024 * 1024));
    head_set(3, "HELD %dMB (%d X 8MB)", (held * BLOCK_PROBE) / (1024 * 1024), (int)held);
    for (i = 0u; i < held; ++i) {
        rc = sceKernelFreeMemBlock(blocks[i]);
        if (rc < 0) {
            rep("  free[%u] failed 0x%08X\n", i, (unsigned)rc);
        }
    }
}

/* Splits the report in place into display lines and shows the headline block first. */
static void show_screen(void)
{
    const char *lines[RES_SCREEN_MAX_LINES];
    int n = 0;
    int i;
    ResScreenStatus st;

    for (i = 0; i < HEAD_COUNT && n < RES_SCREEN_MAX_LINES; i++) {
        if (g_head[i][0] != '\0') {
            lines[n++] = g_head[i];
        }
    }
    lines[n++] = "--- report ---";
    {
        char *p = g_report;
        while (*p != '\0' && n < RES_SCREEN_MAX_LINES) {
            char *nl;
            lines[n++] = p;
            for (nl = p; *nl != '\0' && *nl != '\n'; nl++) {
            }
            if (*nl == '\0') {
                break;
            }
            *nl = '\0';
            p = nl + 1;
        }
    }
    st = res_screen_show_lines(lines, n);
    sceClibPrintf("[probe] res_screen_show_lines -> %d\n", (int)st);
}

int main(void)
{
    char toast[96];
    SceKernelFreeMemorySizeInfo mem;
    int rc;

    /* Toast first: if the process is alive at all, the user sees a notification even when the frame stays
       black and no file can be written.  Module load is attempted and its code recorded, not assumed. */
    rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NOTIFICATION_UTIL);
    sceClibPrintf("[probe] load NOTIFICATION_UTIL rc=0x%08X\n", (unsigned)rc);
    (void)notif("MHGU probe alive");
    (void)sceKernelDelayThread(600000u);

    head_set(0, "MHGU MEM PROBE");
    rep("MHGU memory-budget probe v5 (no game code, no game resources)\n");
    rep("param.sfo declares no explicit partition/heap entry beyond the default attributes.\n\n");

    probe_free();
    if (sceKernelGetFreeMemorySize(&mem) == 0) {
        (void)sceClibSnprintf(toast, sizeof(toast), "FREE user %dMB cdram %dMB",
                              mem.size_user / (1024 * 1024), mem.size_cdram / (1024 * 1024));
        (void)notif(toast);
        (void)sceKernelDelayThread(600000u);
    }
    rep("\n");
    probe_types();
    rep("\n");
    hold_and_free(GAME_POOL_A, "guest 500 MB:");
    hold_and_free(GAME_POOL_B, "guest v44 map:");
    hold_and_free(GAME_POOL_C, "64 MB:");
    rep("\n");
    probe_max_block();
    (void)notif(g_head[2][0] != '\0' ? g_head[2] : "max block: see report");
    (void)sceKernelDelayThread(600000u);
    probe_hold();
    (void)notif(g_head[3][0] != '\0' ? g_head[3] : "held: see report");
    (void)sceKernelDelayThread(600000u);

    rep("\nfile targets:\n");
    targets_write("pass1");
    head_set(4, "FILE RC D=%X UX=%X S=%X", (unsigned)g_target_rc[0], (unsigned)g_target_rc[1],
             (unsigned)g_target_rc[2]);
    rep("\ndone.\n");
    targets_write("pass2");                 /* the final bytes include the target results themselves */
    (void)sceClibSnprintf(toast, sizeof(toast), "file rc %X %X",
                          (unsigned)g_target_rc[0], (unsigned)g_target_rc[1]);
    (void)notif(toast);

    show_screen();
    sceKernelExitProcess(0);
    return 0;
}
