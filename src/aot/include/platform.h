// Vita platform leaves for the AOT kernel/dispatch slice.
// Ported from MHGURecomp runtime/platform.h (MIT License, Copyright (c) 2026 Rokk): the desktop
// guest-window, SDL, process and symbol declarations are deliberately not carried; a guest address
// is a bridge view, and only these real Vita leaves are implemented.
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

uint64_t plat_now_ns(void);
void plat_sleep_until_ns(uint64_t t);
int plat_random(void *out, size_t size);
void plat_exit(int code) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

