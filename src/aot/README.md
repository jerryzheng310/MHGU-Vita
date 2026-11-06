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
owned until mhgu_aot_shutdown. Guest permissions are source metadata; the real memory is USER_RW. NativeService-created shared objects use a real USER_RW lease: sceKernelAllocMemBlock/GetBase and zeroing must succeed before a token is issued (64 generations x 64 slots, native pins 64 values x 256 slots, UID 0 valid); native creator owner, guest handle, map refs and API/access holds are independent, close order does not free live blocks, and native pointers are stable only inside explicit begin/end pins, not a cross-thread guest borrow. Horizon MapSharedMemory (0x13) takes handle/addr/size/perm and UnmapSharedMemory (0x14) r0 handle, r1 address, r2 size, matching the sdk.nso nn::os wrapper and the actual `_UnmapEjPvj` PLT relocation; the same object handle and exact map record/backing/token/size/perm are checked, guest VA 0 is legal when used, whole-object offset 0, at most four guest maps with different bases, guest perms 1/3 as a subset of the factory GuestMax, and other/partial/duplicate maps are non-zero. Release/close/unmap consume the real inout result once; native pins report BUSY; a failed free keeps the original UID/used/nbyte pending for a later allocation activity, NativeError stays separate from SwitchResult, and committed Map/Unmap record bytes_completed; an unlock error is non-zero fail closed with the actual native error stored and unsafe onmap/destructor skipped, without claiming recovery or cleaned resources.

Time and copy handles: the real Vita time provider is wired (RTC64, steady, random source ID, native NetworkTick) and registers sm:/fsp-srv/time:u/a/s. The input HLE keeps the 30 original nn::hid names and takes real sceCtrl samples (only port 0 / Npad0 FullKey; other styles/ids are 0/noSample; keyboard is noSample; no sensor/actuator handles, so consumers fail closed); the original HID IPC/shared ring is still not registered. Shared cmd20 returns one immutable snapshot only after local/steady/network are all truly initialised and the native pin has been consumed; network-not-ready is explicit non-zero, local/steady stay independent and later network-dependent requests resample, and the clock snapshot does not claim external RTC changes or periodic refresh. Native creator-only owner plus IPC response object hold; a fresh copy guest handle is allocated only after capacity confirmation and its copy descriptor kept; failure reclaims only that batch's fresh copies/holds, never a private template number or delivered copies/maps, and a full table is non-FATAL with partial owners still reachable. MyRule converts from the real RTC, cmd101 needs actual AppUtil DST init, and LocationName/explicit Nintendo opaque rules/admin are unsupported non-zero.

Native event copy handles: the factory can publish an owner-only event with out_readable=NULL (real calloc, no Guest template); only an event with a live Native producer/response hold is retainable, the typed response hold stays separate from shared-memory holds (no KSharedMem cast or numeric template), and the IPC encoder publishes one fresh Guest-readable copy handle after its shape/need check while a full table is non-fatal non-zero. The matching SDK's HipcMessageReader stores copy/move word offsets at reader+0x34/+0x38; the caller reads the copy offset at sp+0x38 from reader base sp+4. This adapter emits the minimal 1 copy/0 move reply; the 4-byte wire handle is separate from the client NativeHandle object (at least 5 bytes); AM is not registered and SDK-init/device acceptance remains absent, with the historical V17 archive and original-instructions SDK REL linked from [implementation_status](../../docs/implementation-status.md).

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
Normal existing-path read/write is implemented. RtFsRoots is a configuration struct: rt_boot_start passes it to
rt_fs_set_roots and does not call rt_fs_ready; the AOT production entry src/platform/vita/aot_main.c calls rt_boot_start once, so these
ux0:/data/mhxx/{data/romfs,save,sdcard} roots remain an API contract, not a deployed package. SendPid uses
the kernel's existing guest virtual PID 0x81 only with the PID flag; fsp SetCurrentProcess checks the 8-byte
span/trusted PID before Service.state, placeholder 0 is legal and a repeated legal PID is idempotent,
missing/uninitialized is non-zero. The current archive is switch-1.4-v20 (402 objects, 16 strict, zero warnings) under the unified -fshort-enums ABI, built
from the fresh switch-1.4-v10 generation under the explicit original-instructions policy
(identity in the linked implementation status); the historical V17 partial real-SDK REL is
original-instructions-sdk-rel-v1/game-original-instructions-sdk.rel.o; there rt_boot_start/rt_boot_query/rt_boot_release,
kernel_main_owner_finished/kernel_main_owner_release, the NPDM sceIoOpen/sceIoRead/sceIoClose, the four real
affinity/CPU APIs sceKernelGetThreadId/sceKernelGetThreadCpuAffinityMask/sceKernelChangeThreadCpuAffinityMask/sceKernelGetCpuId,
sceAppUtilInit and the four native-event-copy APIs kernel_retain_response_event/kernel_allocate_guest_handle_from_held_event/kernel_release_response_event/ipc_return_native_event
resolve to real strong definitions. The earlier V16 archive (switch-1.4-v8 generation), boot-apputil-sdk-rel-v1 REL, V15 archive, native-event-copy-sdk-rel-v1 REL, V14 archive and jobs4-sdk-rel-v1 REL remain historical. The archive stage also takes `--jobs 1..4` (default 1) for ARM C compile workers only; `generate` has no
such option, each TU keeps its own stdout/stderr logs, and archive.log plus the ar members stay in source
order. Both are relocatable/link checks, not an executed file operation or a final ELF/VPK. See [implementation_status](../../docs/implementation-status.md)
for bytes/SHA/gid.

## Native GXM context resources (not a renderer)
../platform/vita/native_gxm.[ch] owns real SDK initialization, five private kernel blocks,
three GPU maps plus a fragment USSE map/offset, and the native context lifecycle. The Native
caller must provide a real display callback and explicit size/type/alignment/attribute policy;
no empty callback or guessed window is supplied. UID 0 and offset 0 use independent flags.
Unknown Create/Destroy outcomes keep the private pointer and ring roots; an uncertain Map
requires a real Unmap 0 before that block is freed. Busy queries expose only busy_op with an
invalid snapshot. Global initialization and callback dependencies have process lifetime;
release does not Terminate or claim full shutdown. No context pointer is exported and no GPU
work is submitted; future borrow/submit needs pin/in-flight/wait first. This strict Native TU
and its actual SDK imports linked into the ELF, but the original NVN consumer is not wired,
and no VI/AM service, presentation path, renderer or shader was added. Nothing ran on-device.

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
path, heap grow/shrink accounting, TLS, pthread-backed guest threads, static dispatch, Ticks and the
NativeService shared lease with SVC 0x13/0x14; all are
compiled into the archive and keep the upstream copyright/MIT. The archive also holds the guest libc/abort
HLE (include/hle.h, hle/libc.c, hle/abort.c), the input HLE (hle/input.c; 30 original nn::hid names,
real sceCtrl sampling), the IPC core (`sm:` + `fsp-srv`; include/ipc.h, runtime/ipc.c),
the FS/ROMFS provider (runtime/fs.c, runtime/romfs.c, include/romfs.h) and portable-C DSP/CRC/NEON AES
(runtime/simd_int.c, runtime/neon.c, byte-identical to the reference): these are not a JIT, interpreter or
rewritten game functions. runtime/boot.c now calls the real sceAppUtilInit first (the two SDK OUT param structs live in privateBootState, are memset to zero and never get an invented bufSize/appVersion/attr; only an actual rc 0 marks this attempt succeeded, every other signed raw rc is preserved in the boot failure result with no unsigned cast, rollback or retry) and then wires memoryInit/gamelibLoad/loaderLoad/kernelInit/dispatchInit/the real fsRoots, the Native time
and input init, the real NPDM read and the original nn::init::Start plus its two rtld callbacks (DT_INIT first, else
init_array) inside this library, and it is compiled into the archive; the AOT production entry src/platform/vita/aot_main.c calls rt_boot_start once and gen_game.py link built a statically verified ELF (never executed), while the historical root Makefile vita-runtime target remains unchanged.
This ELF has not been executed; guest startup and SDK initialization remain device-unverified. The three appended RtBootInfo fields report attempted/succeeded/raw rc for this library call only, not exclusive OS-wide AppUtil state or readiness. Start success still means the original Native thread is launched (not merely Init success and not AM/focus/UI/SDK NN init); release is limited to the boot-owned main hold and pending NPDM fd, never calls sceAppUtilShutdown and does not clear the process-lifetime AppUtil success state/params, so callers must not Shutdown/reinit concurrently while a guest uses it. The boot start is
one-shot (the first real resource startup attempt, not restartable once it failed), while release consumes each owned
hold once: a BUSY result keeps the owner and a retained NPDM descriptor can be closed by a later release call. Release
is still not a memory, FS, module, TLS, stack or provider shutdown and does not claim that every Native thread's
resources are freed. The input HLE is only partial (port 0 / Npad0 FullKey; other controllers and sensors are not faked); the
original HID IPC/shared ring, AM/audio services, media HLE, complete NVN/GXM rendering and AV, and real save
end-to-end remain unimplemented; unbound HLE/guest entries fail closed rather than returning 0.
NativeService-created shared objects now have the real lease and SVC 0x13/0x14 (see Backing model);
GuestCreateSharedMemory/TransferMemory/physical mappings still return non-success without fake handles.
The real time provider is wired (RTC64/steady/random source ID/native NetworkTick; time:u/a/s); the input HLE keeps the 30 original names and samples real sceCtrl (port 0 / Npad0 FullKey only), while the original HID IPC/shared ring is still not registered and its control ring is not filled. The production entry now calls this boot library once and the link produced a statically verified ELF; next is filling the genuinely missing services by actual SDK init (AM/appletOE) plus Native GXM and audio/video/media/sync; no dummyMain, empty-success stub, fake HID ring, fake TLS/exidx or fabricated KEEP symbols. Thread affinity is a real-SDK subset: a thread sets and reads back its own affinity through the Native UID taken by sceKernelGetThreadId (bool valid, UID 0 valid, no pthread_t cast), success is recorded only when sceKernelChangeThreadCpuAffinityMask actually returns 0, a negative Get code keeps the last known mask, and a legal-but-unrepresentable Native default 0 leaves the applied state unknown and reports non-zero instead of claiming an SDK error or faking USER_ALL. Only guest ideal 0-2 (r1) whose r2:r3 64-bit mask is exactly that singleton maps to SDK user bits 16-18; the 4th/system core, high half, multi-core, negative special core, mask 0, pre-start or finished threads and a not-ready UID return non-zero, with no clamping and no deferred apply. The current CPU comes only from the real, strongly linked sceKernelGetCpuId: the local header provides a prototype without a documented return domain, so treating 0-2 as the guest numbering is an adapter policy that is not device-verified. This subset is not full Horizon core-policy support and not a device acceptance of the threading layer. The generated main/sdk now use the explicit original-instructions policy: the lifter still decodes the original word and validates the expected word/kind/cond at the 44 known sites, while only the PATCHES replacement is conditional and no 14 upstream extension hooks are injected (Unsupported still becomes rt_udf, and the invalid register-pair guard stays); --hle still covers only the sdk module and the 14 helper names are absent from the archive and REL symbols. The historical V17 partial relocatable SDK link (original-instructions-sdk-rel-v1/game-original-instructions-sdk.rel.o) resolves
actual-referenced SceIo, SceCtrl, SceRtc, SceAppUtil, libpthread, libgcc emutls and SceKernel symbols, plus the boot
and main-owner exports above; the two rtld callbacks are registered dynamically and add no static HLE name. It is not
a final ELF/VPK or an executed file operation. All Native TUs use the POSIX feature macros, and the strict sources
(memory/native_gxm/loader/gamelib_static/kernel/dispatch/libc/abort/ipc/simd_int/neon/time/fs/romfs/input/boot, 16 total) use
-Wall -Wextra -Werror -femulated-tls; GEN_CFLAGS for generated functions add neither POSIX nor bits flags.
SM GetServiceHandle returns the local SM service-not-registered result 0x1015 for a missing service,
not Kernel R_NOT_FOUND (0xF201). The original VI SDK accepts only that masked error for its conditional
fallback; other IPC branches and the Kernel result remain unchanged. No VI/AM service was added,
and no runtime VI initialization was tested. There is no dummyMain or interpreter in this archive. The production ELF resolves its strong CRT/math dependencies through the real SDK and has actual
registry/unwind boundaries. Historical partial-link symbols and current ELF metadata are in [implementation_status](../../docs/implementation-status.md). Compile/link commands and ELF static checks have run; the ELF and its guest startup have not been executed.
On-device input acceptance remains unverified (no SELF/VPK, no deploy/device run); CG/menu/save/create/village are 0/5 device-accepted and there
is no runnable GameVPK.
