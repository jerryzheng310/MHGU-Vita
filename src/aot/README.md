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

## FS/ROMFS provider
runtime/fs.c, runtime/romfs.c and include/romfs.h are maintained copies under MIT. The original nn::fs guest
SDK path goes through fsp-srv to a virtual RomFS; no new FS HLE is added. The virtual RomFS keeps the original
hash/header/table/layout and reads original files on demand, without mod overlay/arcmerge/bonus synthesis; it
does not rewrite game functions or act as an interpreter, and disc resources/DLC stay untouched with
references/ read-only. Real VitaSDK sceIo* is used (Pread/Pwrite/SceOff/st_size64, SetSize via ChstatByFd +
SCE_CST_SIZE, Flush via SyncByFd, GetSpace via Devctl("ux0:",0x3001,SceIoDevInfo)); guest
paths/descriptors/arguments are checked, with no G2H/BUFP or unaligned u64 IN/OUT casts, rejecting paths
outside ROOT, "..", ":", backslash, truncation and missing NUL. Read-only cmd 53 is truly read-only;
unknown/unimplemented commands return non-zero. Storage errors and actualNativeError+done are explicit; legal
RomFS holes get zero padding. NativeOwner has 64 fixed slots reserved atomically before open;
close/mutex-destroy failures can leave pending state retried on next activity, callbacks run outside locks,
and parent mount/child refs/activeRoot are freed after destroy. Save journal keeps staging, complete commit
marker and recovery path (recursive directory restore, old marker before new delete, complete data or real
partial on failure, rename guard for pending ancestor paths); code and compile/link review only, so a complete
transactional/atomic save is not claimed. Limits: cmd22 unsupported non-zero; Commit with live temporary IFile
non-zero; journal mount with recursive Delete/Clean non-zero; concurrent same-root journal mount non-zero.
Normal existing-path read/write is implemented. RtFsRoots/rt_fs_set_roots/rt_fs_ready are declared without a
boot caller; ux0:/data/mhxx/{data/romfs,save,sdcard} are an API contract, not a deployed package. SendPid uses
the kernel's existing guest virtual PID 0x81 only with the PID flag; fsp SetCurrentProcess checks the 8-byte
span/trusted PID before Service.state, placeholder 0 is legal and a repeated legal PID is idempotent,
missing/uninitialized is non-zero. The current archive is switch-1.4-v8 (398 objects incl fs/romfs, zero
warnings) and the partial SDK REL is fs-sdk-rel-v1/game-fs-sdk.rel.o; both are relocatable/link checks, not
an executed file operation or a final ELF/VPK. See [implementation_status](../../docs/implementation-status.md)
for bytes/SHA/gid.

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
compiled into the archive and keep the upstream copyright/MIT. The archive also holds the guest libc/abort
HLE (include/hle.h, hle/libc.c, hle/abort.c), the IPC core (`sm:` + `fsp-srv`; include/ipc.h, runtime/ipc.c),
the FS/ROMFS provider (runtime/fs.c, runtime/romfs.c, include/romfs.h) and portable-C DSP/CRC/NEON AES
(runtime/simd_int.c, runtime/neon.c, byte-identical to the reference): these are not a JIT, interpreter or
rewritten game functions. No production boot caller invokes memoryInit/gamelibLoad/loaderLoad/kernelInit/
dispatchInit/fsRoots/nn::init::Start yet, so the guest address space is not populated at startup and the
production entry is still the old decoder. HID/time/AM/audio services, media HLE, GXM/AV, input and real save
end-to-end remain unimplemented; unbound HLE/guest entries fail closed rather than returning 0.
Shared/transfer/physical mappings are not leased to native memory yet, so the related SVCs return non-success
without fake handles. A partial relocatable SDK link (fs-sdk-rel-v1/game-fs-sdk.rel.o) resolves
actual-referenced SceIo, libpthread, libgcc emutls and SceKernel symbols; it is not a final ELF/VPK or an
executed file operation. All Native TUs use the POSIX feature macros, and the strict sources
(memory/loader/gamelib_static/kernel/dispatch/libc/abort/ipc/simd_int/neon/fs/romfs, 12 total) use
-Wall -Wextra -Werror -femulated-tls; GEN_CFLAGS for generated functions add neither POSIX nor bits flags.
There is no dummyMain or interpreter in this archive. CRT/math, optional graphics/game hook configuration
and the final ELF section boundary remain external/separate; the actual partial-link symbol list and current
build results are in [implementation_status](../../docs/implementation-status.md). Device execution, the
remaining services, boot wiring and final link remain separate work.
