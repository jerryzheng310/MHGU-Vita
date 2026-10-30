/* Compiled with -marm. Used by the P1C ARM/Thumb interop probe. */
#include "probe_abi.h"

int probe_arm_add(int a, int b) {
    return a + b;
}

int probe_arm_calls_thumb(int a, int b) {
    return probe_thumb_add(a, b);
}

int (*probe_arm_ptr(void))(int, int) {
    return probe_arm_add;
}
