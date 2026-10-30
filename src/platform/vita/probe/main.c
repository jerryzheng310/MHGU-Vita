/* P1C PSV platform probe: memory, timing, ARM/Thumb ABI, float ABI, file I/O,
 * vita2d/GXM init and frame timing. Results go to the screen and to
 * ux0:data/mhgu_probe_report.txt. START exits; the loop also self-terminates.
 *
 * Graph convention (verified by disassembling THIS SDK's libvita2d.a):
 * vita2d_init() has no zero-return path - every return loads r0=1 - so
 * rc != 0 is success and rc == 0 is the failure value. On rc == 0 the probe
 * logs the GXM failure, saves the report and exits non-zero WITHOUT calling
 * any draw/font/fini function on an uninitialized graphics context.
 *
 * Frame timing is CPU wall clock (sceKernelGetProcessTimeWide) spanning
 * vita2d_start_drawing() through vita2d_swap_buffers(), i.e. CPU draw/submit
 * plus present wait. No GPU timestamps are used; the numbers are NOT an
 * isolated GPU-time measurement.
 *
 * Report saving checks fopen/fwrite/fclose real return values and distinguishes
 * short writes from success; a failed save is reported, never silent. Exit codes:
 * 0 = full run and report written, 1 = GXM init failure, 2 = graphics run OK but
 * the report file could not be written (the screen footer flags this so the
 * 24-line on-screen truncation cannot hide it).
 *
 * Build: see Makefile (VitaSDK). This is a probe, not a game build.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <vita2d.h>

#include "probe_abi.h"

#define REPORT_SIZE 16384
#define FILE_SIZE (1u << 20)
#define FILE_CHUNK (64u << 10)
#define FRAME_MEASURE 120

static char g_report[REPORT_SIZE];
static size_t g_len;
/* Set after save_report() fails on the graphics path so the fixed screen
 * footer flags the failure even when the 24-line text window hides the
 * report's own error line. */
static int g_report_fail;

static void rprintf(const char *fmt, ...) {
    if (g_len >= REPORT_SIZE - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(g_report + g_len, REPORT_SIZE - g_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        g_len += (size_t)n;
        if (g_len >= REPORT_SIZE) g_len = REPORT_SIZE - 1;
    }
}

static uint64_t now_us(void) {
    return (uint64_t)sceKernelGetProcessTimeWide();
}

static void mem_info(const char *label) {
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    int rc = sceKernelGetFreeMemorySize(&info);
    /* SDK documents no unit for these fields, so they are printed as raw
     * integers exactly as returned - a prior build mislabeled them KB. */
    rprintf("mem %s: user raw=%d cdram raw=%d phycont raw=%d (rc=%d)\n",
            label, info.size_user, info.size_cdram, info.size_phycont, rc);
}

static int mem_test(const char *label, SceKernelMemBlockType type, unsigned size) {
    SceUID uid = sceKernelAllocMemBlock(label, type, size, NULL);
    if (uid < 0) {
        rprintf("mem %s %u KB: alloc failed uid=0x%08x\n", label, size >> 10,
                (unsigned)uid);
        return 0;
    }
    void *base = NULL;
    int rc = sceKernelGetMemBlockBase(uid, &base);
    if (rc < 0 || base == NULL) {
        rprintf("mem %s: base failed rc=0x%08x\n", label, (unsigned)rc);
        sceKernelFreeMemBlock(uid);
        return 0;
    }
    unsigned char *p = (unsigned char *)base;
    for (unsigned i = 0; i < size; i += 4096)
        p[i] = (unsigned char)(i >> 12);
    int ok = 1;
    for (unsigned i = 0; i < size; i += 4096) {
        if (p[i] != (unsigned char)(i >> 12)) {
            ok = 0;
            break;
        }
    }
    rprintf("mem %s %u KB: ok uid=0x%08x align256=%d write_read=%d\n",
            label, size >> 10, (unsigned)uid,
            ((uintptr_t)base % 256) == 0, ok);
    int fr = sceKernelFreeMemBlock(uid);
    if (fr < 0) rprintf("mem %s: free failed rc=0x%08x\n", label, (unsigned)fr);
    return ok;
}

static void timing_tests(void) {
    volatile uint32_t acc = 0;
    uint64_t t0 = now_us();
    for (uint32_t i = 0; i < 1000000u; i++) acc += i * 3u;
    uint64_t t1 = now_us();
    rprintf("time int 1e6: %llu us (acc=%u)\n",
            (unsigned long long)(t1 - t0), (unsigned)acc);

    volatile float f = 1.0f;
    t0 = now_us();
    for (uint32_t i = 0; i < 1000000u; i++) f = f * 1.0000001f + 0.5f;
    t1 = now_us();
    rprintf("time float 1e6: %llu us (f=%d)\n",
            (unsigned long long)(t1 - t0), (int)f);

    unsigned char *a = (unsigned char *)malloc(4u << 20);
    unsigned char *b = (unsigned char *)malloc(4u << 20);
    if (a != NULL && b != NULL) {
        memset(a, 0x5a, 4u << 20);
        t0 = now_us();
        memcpy(b, a, 4u << 20);
        t1 = now_us();
        rprintf("time memcpy 4 MB: %llu us (first=%u last=%u)\n",
                (unsigned long long)(t1 - t0), b[0], b[(4u << 20) - 1]);
    } else {
        rprintf("time memcpy 4 MB: malloc failed\n");
    }
    free(a);
    free(b);
}

static void abi_tests(void) {
    int a = probe_arm_add(2, 3);
    int t = probe_thumb_add(7, 8);
    int via = probe_arm_calls_thumb(10, 20);
    int (*tp)(int, int) = probe_thumb_ptr();
    int (*ap)(int, int) = probe_arm_ptr();
    int tpv = tp != NULL ? tp(4, 5) : -1;
    int apv = ap != NULL ? ap(6, 7) : -1;
    rprintf("abi: arm_add=%d thumb_add=%d arm_calls_thumb=%d\n", a, t, via);
    rprintf("abi: ptr calls arm=%d thumb=%d armptr_lsb=%u thumbptr_lsb=%u\n",
            apv, tpv, (unsigned)((uintptr_t)ap & 1u), (unsigned)((uintptr_t)tp & 1u));
}

static void float_tests(void) {
    volatile float f = 16777216.0f;
    f += 1.0f;
    int float_rounds = (f == 16777216.0f);
    volatile double d = 9007199254740992.0;
    d += 1.0;
    int double_rounds = (d == 9007199254740992.0);
    int trunc = ((int)3.99f == 3);
    struct align_probe {
        char c;
        double d;
    } s;
    int align8 = ((uintptr_t)&s.d % 8u) == 0;
    rprintf("float: 2^24+1 rounds=%d 2^53+1 rounds=%d trunc=%d stack8=%d\n",
            float_rounds, double_rounds, trunc, align8);
}

static void file_tests(void) {
    static unsigned char buf[FILE_CHUNK];
    const char *path = "ux0:data/mhgu_probe.bin";
    if (sceIoMkdir("ux0:data", 0x1FF) < 0) {
        /* already exists is fine */
    }
    uint64_t t0 = now_us();
    unsigned written = 0;
    unsigned read_total = 0;
    int mismatch = 0;
    int wr_ok = 1;
    int rd_open = 1;

    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0x1B6);
    if (fd < 0) {
        rprintf("file: open write failed fd=0x%08x\n", (unsigned)fd);
        wr_ok = 0;
    } else {
        while (written < FILE_SIZE) {
            /* Each chunk is filled with the FILE-WIDE pattern using the global
             * offset; the inner loop carries the in-buffer offset across
             * partial sceIoWrite results, so bytes are never duplicated or
             * skipped. */
            unsigned want = FILE_SIZE - written;
            if (want > FILE_CHUNK) want = FILE_CHUNK;
            for (unsigned i = 0; i < want; i++)
                buf[i] = (unsigned char)((written + (unsigned)i) * 37u + 11u);
            int off = 0;
            while (off < (int)want) {
                int n = sceIoWrite(fd, buf + off, (size_t)(want - off));
                if (n <= 0) {
                    rprintf("file: short write: sceIoWrite rc=%d at offset=%u\n",
                            n, written + (unsigned)off);
                    wr_ok = 0;
                    break;
                }
                off += n;
            }
            written += (unsigned)off;
            if (!wr_ok) break;
        }
        if (sceIoClose(fd) < 0)
            rprintf("file: close after write failed\n");
    }

    SceUID rdfd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (rdfd < 0) {
        rd_open = 0;
        rprintf("file: open read failed fd=0x%08x (written=%u of %u)\n",
                (unsigned)rdfd, written, (unsigned)FILE_SIZE);
    } else {
        for (;;) {
            int n = sceIoRead(rdfd, buf, FILE_CHUNK);
            if (n <= 0) {
                if (n < 0)
                    rprintf("file: read error rc=%d at offset=%u\n", n, read_total);
                break;
            }
            for (int i = 0; i < n; i++) {
                if (buf[i] !=
                    (unsigned char)((read_total + (unsigned)i) * 37u + 11u)) {
                    rprintf("file: content mismatch at offset=%u\n",
                            read_total + (unsigned)i);
                    mismatch = 1;
                    break;
                }
            }
            read_total += (unsigned)n;
        }
        sceIoClose(rdfd);
        if (read_total != FILE_SIZE && !mismatch)
            rprintf("file: short read: got %u of %u bytes\n",
                    read_total, (unsigned)FILE_SIZE);
    }

    uint64_t t1 = now_us();
    /* verify=1 only when the write completed, the read completed and every
     * byte matched; open failures and short transfers keep verify at 0. */
    int verify = wr_ok && rd_open && written == FILE_SIZE &&
                 read_total == FILE_SIZE && !mismatch;
    rprintf("file: write=%u read=%u verify=%d time=%llu us path=%s\n",
            written, read_total, verify, (unsigned long long)(t1 - t0), path);
}

static uint64_t draw_frame(vita2d_pgf *font, int frame) {
    uint64_t t0 = now_us();
    vita2d_start_drawing();
    vita2d_clear_screen();
    vita2d_draw_rectangle(20, 20, 920, 4, RGBA8(80, 200, 255, 255));
    for (int i = 0; i < 6; i++) {
        int w = 80 + (frame * (i + 1) * 7) % 300;
        vita2d_draw_rectangle(20 + i * 150, 500, w > 140 ? 140 : w, 24,
                              RGBA8(40 + i * 30, 120, 220 - i * 20, 255));
    }
    if (font != NULL) {
        int y = 36;
        int line = 0;
        size_t start = 0;
        while (start < g_len && line < 24 && y < 500) {
            size_t end = start;
            while (end < g_len && g_report[end] != '\n') end++;
            char text[160];
            size_t n = end - start;
            if (n >= sizeof(text)) n = sizeof(text) - 1;
            memcpy(text, g_report + start, n);
            text[n] = 0;
            vita2d_pgf_draw_text(font, 24, y, RGBA8(235, 238, 245, 255), 0.8f, text);
            start = end < g_len ? end + 1 : end;
            y += 18;
            line++;
        }
        vita2d_pgf_draw_textf(font, 24, 520, RGBA8(255, 220, 120, 255), 0.8f,
                              g_report_fail
                                  ? "frame %d  START exits  REPORT WRITE FAILED"
                                  : "frame %d  START exits", frame);
    }
    vita2d_end_drawing();
    vita2d_swap_buffers();
    return now_us() - t0;
}

/* Save the in-memory report to disk. Returns 1 only when every byte was
 * written and the stream closed cleanly; failures are logged explicitly so a
 * short write is never reported as a saved report. */
static int save_report(void) {
    const char *path = "ux0:data/mhgu_probe_report.txt";
    FILE *rp = fopen(path, "w");
    if (rp == NULL) {
        rprintf("report: fopen %s FAILED - report NOT written (screen text only)\n",
                path);
        return 0;
    }
    size_t n = fwrite(g_report, 1, g_len, rp);
    if (n != g_len) {
        rprintf("report: fwrite short write %u of %u bytes - report INCOMPLETE\n",
                (unsigned)n, (unsigned)g_len);
        fclose(rp);
        return 0;
    }
    if (fflush(rp) != 0) {
        rprintf("report: fflush failed - report INCOMPLETE\n");
        fclose(rp);
        return 0;
    }
    if (fclose(rp) != 0) {
        rprintf("report: fclose failed - report may be INCOMPLETE\n");
        return 0;
    }
    rprintf("report: %s (%u bytes) written OK\n", path, (unsigned)g_len);
    return 1;
}

int main(void) {
    rprintf("MHGU PSV platform probe (P1C) - 2026-10-27 build\n");
    rprintf("note: built and linked, NOT device-verified in this workspace\n");
    rprintf("note: all values are on-target measured at run time; no pass/fail is pre-filled\n");
    rprintf("note: mem_* raw fields have no unit documented in the SDK; printed raw, not KB\n");
    mem_info("pre-alloc baseline (before any probe allocation)");

    mem_test("user_rw", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 8u << 20);
    mem_info("after 8MB user alloc+free (post-free snapshot)");
    mem_test("cdram_rw", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 4u << 20);
    mem_info("after 4MB cdram alloc+free (post-free snapshot)");
    mem_test("phycont_rw", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, 4u << 20);
    mem_info("after 4MB phycont alloc+free (post-free snapshot)");

    timing_tests();
    abi_tests();
    float_tests();
    file_tests();

    uint64_t g0 = now_us();
    int vinit = vita2d_init();
    uint64_t g1 = now_us();
    rprintf("gxm: vita2d_init rc=%d time=%llu us (SDK disassembly: rc!=0=success, no zero-return path; rc==0=failure)\n",
            vinit, (unsigned long long)(g1 - g0));

    if (vinit == 0) {
        /* GXM failed: no draw, no font load, no fini on an uninitialized
         * graphics context. Preserve what we have and exit non-zero. */
        rprintf("gxm: GXM init FAILED (rc=0) - aborting before any draw/font/fini call\n");
        save_report();
        sceKernelExitProcess(1);
        return 1;
    }

    mem_info("post vita2d_init (before any further allocation)");
    vita2d_pgf *font = vita2d_load_default_pgf();
    rprintf("gxm: default_pgf=%s\n", font != NULL ? "ok" : "null");
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);

    uint64_t total = 0;
    uint64_t worst = 0;
    for (int i = 0; i < FRAME_MEASURE; i++) {
        uint64_t dt = draw_frame(font, i);
        total += dt;
        if (dt > worst) worst = dt;
    }
    rprintf("gxm: frames=%d avg=%llu us max=%llu us (CPU draw/submit + present wait; no GPU timestamps; not an isolated GPU time)\n",
            FRAME_MEASURE, (unsigned long long)(total / FRAME_MEASURE),
            (unsigned long long)worst);
    int report_ok = save_report();
    g_report_fail = !report_ok;

    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    for (int frame = 0; frame < 600; frame++) {
        draw_frame(font, frame);
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & SCE_CTRL_START) break;
    }
    vita2d_wait_rendering_done();
    if (font != NULL) vita2d_free_pgf(font);
    vita2d_fini();
    /* Report I/O failure on an otherwise good graphics run exits 2 (distinct
     * from the GXM-init exit code 1). */
    int exit_code = report_ok ? 0 : 2;
    sceKernelExitProcess(exit_code);
    return exit_code;
}
