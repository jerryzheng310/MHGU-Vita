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
The game and native memory sources build into an ARM archive. A partial relocatable SDK link also
resolves the real Sysmem imports and libgcc emutls / pthread dependencies; it is not a final ELF/VPK or
an executed allocation. Only the memory backend uses -femulated-tls to match the VitaSDK runtime.
There is no dummyMain or interpreter in this archive. The original Loader/Kernel call sites (module mapping, HLE gstr and bulk callers, the SVC entry)
do not call this API yet, so nothing here claims the guest address space is populated -- each future
caller must pass an explicit size and borrow. rt_*, neon_*, hook symbols and the TLS runtime references
remain external in the archive; the actual partial-link symbol list and current build results are in
[implementation status](../../docs/implementation-status.md). Runtime/HLE/CRT closure and device execution
remain separate work.
