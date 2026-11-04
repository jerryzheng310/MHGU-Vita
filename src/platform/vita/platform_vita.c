/* Vita platform leaves for the AOT kernel/dispatch slice.
 *
 * These are real VitaSDK/newlib calls, not desktop stand-ins: process time, a bounded sleep, the
 * kernel random source and process exit.  The desktop guest-window/SDL/process helpers of the
 * upstream platform.h are deliberately absent; a guest address is a bridge view, never a host
 * pointer.  No SDL/Vulkan/FFmpeg or other desktop runtime is linked here.
 */
#include <errno.h>
#include <time.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>

#include "platform.h"

uint64_t plat_now_ns(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    }
    /* The SDK process clock is monotonic too; it is only a fallback when newlib's clock fails. */
    return (uint64_t)sceKernelGetProcessTimeWide() * 1000ull;
}

void plat_sleep_until_ns(uint64_t t)
{
    for (;;) {
        uint64_t now = plat_now_ns();
        uint64_t ns;
        struct timespec ts;

        if (now >= t) {
            return;
        }
        ns = t - now;
        ts.tv_sec = (time_t)(ns / 1000000000ull);
        ts.tv_nsec = (long)(ns % 1000000000ull);
        if (nanosleep(&ts, NULL) == 0) {
            return;
        }
        if (errno != EINTR) {
            uint64_t us = ns / 1000ull;

            if (us == 0ull) {
                us = 1ull;
            }
            if (us > 1000000ull) {
                us = 1000000ull;
            }
            (void)sceKernelDelayThread((SceUInt)us);
        }
    }
}

int plat_random(void *out, size_t size)
{
    if (out == NULL || size == 0u) {
        return -1;
    }
    if (sceKernelGetRandomNumber(out, (SceSize)size) < 0) {
        return -1;
    }
    return 0;
}

void plat_exit(int code)
{
    (void)sceKernelExitProcess(code);
    for (;;) {
        (void)sceKernelDelayThread(1000000);
    }
}
