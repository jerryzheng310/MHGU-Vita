// Runtime-internal declarations for the Vita AOT slice: the NSO loader and the static game-code
// binding.  Ported from MHGURecomp runtime/rt.h (MIT License, Copyright (c) 2026 Rokk); adapted so a
// guest address is a bridge view, never GUEST_BASE + guest.  platform.h and the desktop-only
// declarations are deliberately not pulled in.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "cpu.h"  // local src/aot/include/cpu.h: LD32/ST32 reach the real aot_memory bridge

// The runtime's own records go through rt_log_emit, which writes to stderr AND to a
// platform-registered sink.  Measured gap this closes: LOG/FATAL used fprintf(stderr) while the
// platform log is a sceIo file, so the guest boot's "init sdk ...", an "unimplemented svc" FATAL
// and rt_fatal_trace's guest sp/lr/pc/register dump never reached ux0:data/mhxx/aot.log -- they
// were only recoverable from a psp2core's TTY note.  With no sink registered the behaviour is
// exactly the old stderr-only one, so no other entry point changes.
#define LOG(...) rt_log_emit(__VA_ARGS__)

#ifdef __cplusplus
extern "C" {
#endif

void rt_log_emit(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void rt_log_set_sink(void (*fn)(const char *line));

// The real fatal reporter is still supplied by the external dispatch/runtime port; not stubbed here.
void rt_fatal_trace(void) __attribute__((noreturn));

#define FATAL(...) (rt_log_emit("FATAL: " __VA_ARGS__), rt_fatal_trace())

// Guest load addresses of the two modules this slice loads.  They are guest virtual addresses, not
// host pointers; each module's text/rodata/data become three bridge views below.
#define MAIN_BASE 0x00200000u
#define SDK_BASE  0x02400000u
// Fake guest addresses of host-implemented functions, used only to recognize an unresolved import in
// the relocation log.  HLE and its guest region remain external; loader.c maps no HLE view.
#define HLE_BASE  0x03000000u
#define HLE_SIZE  0x00100000u
// Guest virtual layout consumed by the Kernel port.  HEAP_MAX (GetInfo id 5) is the guest logical
// heap extent, not a physical capacity: the bridge's real query_budget supplies memory totals/used.
#define TLS_BASE   0x03100000u
#define TLS_SIZE   0x00100000u
#define HEAP_BASE  0x08000000u
#define HEAP_MAX   0xA0000000u   // guest logical heap extent (GetInfo id 5), never a physical claim
#define ALIAS_BASE 0xA8000000u
#define ALIAS_SIZE 0x28000000u
#define STACK_BASE 0xD0000000u
#define STACK_SIZE 0x20000000u
#define GUEST_SPACE 0x100000000ull

// ---- loader.c
typedef struct Module {
    const char *name;
    uint32_t base, size;
    uint32_t text_off, text_size, ro_off, ro_size, data_off, data_size;
    uint32_t dynamic, init, fini, init_array, init_array_sz, fini_array, fini_array_sz;
    uint32_t symtab, strtab, strsz, nsyms;
    uint32_t tls_off, tls_size;  // plugin __thread block (the NRO path is unsupported in this slice)
    uint32_t bss_size;           // (the end of data_size)
    // A mod's subsdk expected by the game's layout; 0: at its own base.  Kept for the relocation
    // algorithm; this slice loads no subsdks.
    uint32_t expected;
    const char *mod;  // native mod name of a subsdk, else NULL (no mods in this slice)
} Module;

#define MAX_MODULES 128  // main + sdk in this slice; the bound stays for the later complete port
extern Module g_modules[MAX_MODULES];
extern int g_nmodules;
extern int g_nexefs;  // 2 after loader_load in this slice (main, sdk)

// Map main and sdk through src/aot/runtime/loader.c, relocate them, then finalize the same three views
// the upstream kernel_init registers (text R|X, rodata R, data R|W).  The caller must have
// mhgu_aot_init()ed the bridge and must run this on the boot thread with no guest thread alive.  An
// exefs/subsdk0..9 input is a hard unsupported failure, never a silent skip.  Kernel, dispatch, entry
// point and HLE stay external; kernel_init must consume these three views, not re-add them.
void loader_load(const char *exefs_dir);
// A mod's subsdk not where the game's layout puts it: the relocation algorithm is retained, but this
// slice has no modules past index 1, so it reports false.
bool loader_moved(uint32_t addr, uint32_t slack, int32_t *shift);
uint32_t loader_find_symbol(const char *name);
// NRO/plugin modules (Forge) are not supported in this slice: logs an explicit diagnostic and returns
// NULL without publishing a Module.  The full NRO port comes with the plugin/interpreter slice.
Module *loader_load_nro(const char *name, const uint8_t *data, size_t len, uint32_t base);
uint32_t loader_module_symbol(const Module *m, const char *name);  // a symbol this module defines, or 0
// Real plugin TLS (-mtp=soft / R_ARM_TLS_TPOFF32) is 0 here because no plugin is loaded; the relocation
// algorithm and its bounds remain in loader.c for the complete port.
uint32_t loader_tls_block_size(void);
// Copy the symbol name at addr into name (NUL-terminated) instead of returning a pointer into guest
// memory after the borrow closes.  false: no symbol; the caller's buffer is then empty.  Internal ABI
// change: a future dispatch/kernel caller passes its own buffer, not the old const char * return.
bool loader_symbol_at(uint32_t addr, uint32_t *offset, char *name, size_t name_size);

typedef void (*HostFn)(Cpu *c);
// Real external HLE dependencies of symbol resolution: not stubs.  hle_register must copy `name`
// (upstream strdups it), because loader.c passes a pointer inside a borrow that closes on return.
uint32_t hle_register(const char *name, HostFn fn);  // returns a fake guest address
HostFn hle_lookup_impl(const char *name);
// The name an HLE slot address was registered under (NULL when outside the registry): diagnostic aid
// for a log that must name an HLE address the game called.
const char *hle_slot_name(uint32_t addr);
void hle_override(uint32_t guest_addr, HostFn fn, const char *name);

// ---- dispatch.c / kernel.c
void dispatch_init(void);
GuestFn dispatch_lookup(uint32_t addr);
uint32_t dispatch_function_at(uint32_t addr, uint32_t *next);
void fnprof_init(void);
// TEMPORARY boot-stall diagnostic (remove once the boot stop point is named): enable the fnprof
// counting mode from the production entry, where no MHGU_FNPROF environment variable is set.
void fnprof_force_counting(void);
bool fnhook_set(uint32_t addr, uint32_t detour);
uint32_t fnhook_get(uint32_t addr);
void fnhook_call_original(Cpu *c, uint32_t addr);
void rt_unwind_point(void);
void guest_call(Cpu *c, uint32_t addr);
uint32_t guest_sym(const char *name);
int ipc_handle_request(Cpu *c, uint32_t handle);
uint32_t ipc_connect_named_port(const char *name);

// ---- fs.c: native roots of the fsp-srv file systems
// The caller supplies real native device paths.  rt_fs_set_roots verifies them (romfs_base is the
// prepared direct-file asset root and must already exist as a directory; save_root/sdcard_root are
// created with a real sceIoMkdir) and publishes that asset root for a read-only HostFs mount.  It never
// scans the tree or builds a RomFS image.  Only a fully successful init publishes ready.  There is
// deliberately no boot caller and no default path here.
typedef struct RtFsRoots {
    const char *romfs_base;   // legacy field: prepared direct-file root; no image/scan, already exists
    const char *save_root;    // e.g. "ux0:/data/mhxx/save"; real mkdir if absent
    const char *sdcard_root;  // e.g. "ux0:/data/mhxx/sdcard"; real mkdir if absent
} RtFsRoots;
// false: non-canonical/missing path, a failed real mkdir, a failed real stat or an asset root that is
// absent/not a directory.  A second call while ready is refused; nothing is republished or rolled back.
bool rt_fs_set_roots(const RtFsRoots *roots);
bool rt_fs_ready(void);
// The canonical prepared asset root, or NULL until ready.  Once published it is process-lifetime and
// immutable (a second set_roots call is refused), so the pointer may be used without holding the lock.
const char *rt_fs_asset_root(void);
// The save directory of the one local user, shared with fsp-srv cmd 51/53 (same root, same identity).
// A real uint32 Result, never a bool: 0 only after the directory really exists and is a directory
// (checked stat, real sceIoMkdir while it is absent).  R_INVALID_ARG: uid is not g_user_id.  R_IO_ERROR:
// no published save root, a failed stat or a failed mkdir.  It mounts nothing, starts no journal, takes no
// mount slot, creates no save file or save-data id and claims no quota; it never deletes, renames or
// rolls back user data.
uint32_t rt_fs_ensure_local_save_data(const uint8_t uid[16]);

// ---- set.c: the current system language (the one provider behind set cmd 0 and am cmd 21)
// Every call performs the real sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG) read and caches
// nothing, so the next call sees a device language change.  The value is mapped to the language name the
// services answer with, through the same mapping am.c used before this provider existed; an unmapped value
// or a failed read answers "en-US", which is the reference default and not a claim that the failure was
// handled.  The return is a static literal, valid for the process lifetime.  It states the adaptation
// layer's system preference only: it does not say that the title carries resource or font data for that
// code, and it says nothing about the Switch console's own settings.
const char *rt_settings_language(void);

// ---- time.c: real RTC/RNG/steady provider (deliberately no boot caller)
// init/ready/shutdown and the network/uuid availability are separate: ready() means the local device
// RTC, the SDK tick resolution, the 1970 epoch tick, the steady clock and the real random uuid were
// initialized; a network failure leaves that base usable but network_ready() false.  network_ready()
// means a real positive network tick sample was initialized; it never claims the network is online.
// A first successful init returns 0 even when the optional network sample failed (a real SDK failure
// stays visible through last_error()); calling init again while ready retries the real network sample
// and returns its raw native error when it still fails.  cmd20 and the network clock retry the sample
// under the time lock instead of encoding a zero or ordinary-RTC network context.  init/shutdown
// return 0 on success, a raw VitaSDK code (<0) from the failing sceRtc*/sceKernelGetRandomNumber call,
// or an mhgu_aot_status (>0) from the time provider or its bridge.  last_error returns only the raw
// SDK code (<0) of the last real sceRtc*/sceKernelGetRandomNumber/sceAppUtilSystemParamGetInt
// failure and is sticky: internal validation/bridge statuses never write it, a later success does
// not clear it, guest input/result errors never write it, and 0 only means no native failure has
// occurred.  It is not a latest-operation status.
int rt_time_init(void);
bool rt_time_ready(void);
bool rt_time_network_ready(void);
int rt_time_last_error(void);
int rt_time_shutdown(void);

// ---- input.c: the real SceCtrl-backed nn::hid provider (deliberately no boot caller)
// rt_input_init() performs the one real sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG) call, which is also
// what the first hid HLE call reaches lazily; that SDK call returns the PREVIOUS mode, so a non-negative
// value is a success (0 included) and only a negative one is a failure.  ready() is that sampling-mode
// latch: it says the provider was really initialized, never that a game called InitializeNpad.  A call
// while ready returns 0.  last_error() returns only the raw VitaSDK code (<0) of the last failed sceCtrl*
// call and is sticky: a later success does not clear it, guest-facing validation and this provider's own
// states never write it, and 0 means no native failure has happened.  shutdown() is terminal: it releases
// the native event producers, never closes a readable handle the Guest SDK owns, and no getter restarts
// the provider afterwards - a later hid call fails closed instead.
int rt_input_init(void);
bool rt_input_ready(void);
int rt_input_last_error(void);
int rt_input_shutdown(void);

#ifdef __cplusplus
}
#endif
