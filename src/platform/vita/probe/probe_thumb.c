/* Compiled with -mthumb. The function pointer must have bit 0 set on ARM EABI. */
#include "probe_abi.h"

int probe_thumb_add(int a, int b) {
    volatile int r = a + b;
    return r;
}

int (*probe_thumb_ptr(void))(int, int) {
    return probe_thumb_add;
}
