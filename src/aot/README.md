# src/aot -- AOT runtime headers + the Vita guest-memory bridge

## Reference headers (MIT)
include/cpu.h, include/vfp.h, include/neon_rt.h, include/gamelib.h and LICENSE were copied byte-for-byte
out of the read-only references/MHGURecomp/runtime (plus its LICENSE); the upstream MIT licence stays
beside them. Since that copy cpu.h has been adapted (below); the other three headers and LICENSE are
still the upstream bytes.

## CPU memory access (cpu.h -> include/aot_memory.h -> src/platform/vita/aot_memory.c)
There is no GUEST_BASE window any more -- the macro is deleted, not set to 0. LD8/16/32/64, LDF/LDD and
ST8/16/32/64/STF/STD are typed helpers that evaluate address and value once, copy through the region that
owns each guest byte (width-aware across adjacent but physically discontiguous regions, via memcpy, so no
unaligned native access) and abort with the real guest address, width and native code: a failed load is
never a silent 0/NULL. LDREX/STREX/LDREXD/LDA/STL and the SWP exchange keep the original monitor write
order and the original memory orders (acquire load, release store, seq_cst CAS/exchange) on a pinned span
inside one region, width-aligned in both the guest and the native address. The Cpu layout and its offsetof
static_assertions are unchanged. G2H/H2G are raw and legal only inside a span the calling thread opened
with mhgu_aot_borrow_open -- there is no bias to fall back on, so anything else is fatal.

## Backing model
mhgu_aot_map/alias/unmap/query: one real sceKernelAllocMemBlock USER_RW block per mapped region
(page-rounded size, explicit HAS_ALIGNMENT + alignment, zeroed once before publishing); alias views share
one backing under a reference count; mhgu_aot_read/write copy per region fragment and report
bytes_completed; pins (mhgu_aot_borrow_open/close on a real _Thread_local list) keep a native pointer
stable across a call. One real kernel mutex from src/platform/vita/native_mutex.[ch] guards lookups,
copies and table changes; a block whose base the kernel never returned, or whose last free failed, stays
owned until mhgu_aot_shutdown. Guest permissions are source metadata; the real memory is USER_RW.

## Not wired yet
The game and native memory sources build into an ARM archive. The real NSO/MOD0 loader (runtime/loader.c)
and the static game-code binder (runtime/gamelib_static.c) are compiled in: the loader maps main+sdk through
this bridge into the same three native views kernel_init uses (text -> ro_off, ro -> data_off, data ->
imageEnd, gaps/bss/page padding included), fills RW, relocates, closes the borrow pins and protects the exact
views text RX / ro R / data RW. mhgu_aot_protect_view only records guest metadata; it does not turn native
USER_RW into executable protection, and there is no generic SVC sub-range split. gamelib_static validates the
realm tables (non-NULL, ABI 1, six table pointers, compile-time GAMELIB_EXPECTED_ID) without dlopen or a
second dispatch. A known original Nintendo media subsdk0 is recognized by its full 32-byte id and only
logged, never mapped or executed; native media HLE is still required, while unknown ids/subsdk1..9/NRO/plugin
inputs are explicitly rejected and there is no interpreter.
The Loader API is new, and runtime/kernel.c and runtime/dispatch.c now implement the VM query/protect/map
path, heap grow/shrink accounting, TLS, pthread-backed guest threads, static dispatch and Ticks; all are
compiled into the archive and keep the upstream copyright/MIT. Since this batch the archive also holds the
guest libc/abort HLE (include/hle.h, hle/libc.c, hle/abort.c) and the IPC core with only the `sm:` service
registered (include/ipc.h, runtime/ipc.c), plus portable-C DSP/CRC/NEON AES (runtime/simd_int.c,
runtime/neon.c, byte-identical to the reference): these are not a JIT, interpreter or rewritten game
functions. No production boot caller invokes memoryInit/gamelibLoad/loaderLoad/kernelInit/dispatchInit/
nn::init::Start yet, so the guest address space is not populated at startup and the production entry is
still the old decoder. FS/HID/time/AM/audio services, resource/save access, GXM/AV and input remain
unimplemented; unbound HLE/guest entries fail closed rather than returning 0.
Shared/transfer/physical mappings are not leased to native memory yet, so the related SVCs return non-success
without fake handles. A partial relocatable SDK link (hle-ipc-sdk-rel-v1/game-hle-ipc-sdk.rel.o) resolves
actual-referenced libpthread APIs, libgcc emutls and SceKernel symbols; it is not a final ELF/VPK or an
executed allocation. All Native TUs use the POSIX feature macros, and the strict sources
(memory/loader/gamelib_static/kernel/dispatch plus this batch's libc/abort/ipc/simd_int/neon) use
-Wall -Wextra -Werror -femulated-tls; GEN_CFLAGS for generated functions add neither POSIX nor bits flags.
There is no dummyMain or interpreter in this archive. CRT/math, optional graphics/game hook configuration
and the final ELF section boundary remain external/separate; the actual partial-link symbol list and current
build results are in [implementation_status](../../docs/implementation-status.md). Device execution, the
remaining services, boot wiring and final link remain separate work.
