# code-boot: host Unicorn boot trace of the original `.code`

`tools/mhxx/code_boot.py` loads the original MHXX (3DS) `.code` image with its
exheader layout (cross-validated against the module's `static.crs` CRO0 table),
maps the guest segments into a host Unicorn ARM VM, and executes from the real
entry point until the first unimplemented platform boundary. It is a **boot
trace, not an emulator**: reaching the first platform dependency is the finite
completion; it never claims `game_booted` / `menu_running`.

## 0. 本页在 PSV 移植中的位置

**定位**：`tools/mhxx/code_boot.py` 的**宿主 Unicorn 启动追踪**说明与边界清单。
它是**对照证据**，不是 PSV 运行时，也不是"emulator 已就位"。

**PSV 接入任务（V1）**：这里记录的每一条"原程序真实现象"（映射布局、SVC 站点、原生 hook、
停止原因）都是设备端后端必须复现的**行为规格**；设备实现要么在相同输入下产生相同状态，
要么给出更明确的失败原因。宿主 trace 的观察计数含 HLE，**不能**当作设备上要执行的指令数。

**验收产物**：设备端对同一原函数／同一 SVC 的差分记录（寄存器、写集、停止原因）与本文对应段落
的逐项对照表。**不要**把本文的 `exit 0` 读成任何形式的通过。

## What it maps

| region | perms | source |
|--------|-------|--------|
| text   | RX    | exheader text (page-granular) |
| rodata | R     | exheader rodata |
| data   | RW    | exheader data (incl. the BSS tail of the last data page) |
| BSS    | RW    | loader-zeroed (kernel-equivalent); the write hook reports what the *guest* actually stored |
| stack  | RW    | host-synthesized, placed directly above the last mapped segment |

The stack placement and the initial registers are **host-synthesized, not a
real-hardware capture**; the report records the values the engine actually
holds after setup and at the first executed instruction.

## Initial launch state (host-synthesized)

The engine is started in **ARM USER mode**, chosen explicitly:

- `CPSR_USER_ARM = 0x000000D0`
  - mode `[4:0] = 0x10` (USER), `T(bit5) = 0` (ARM), `E(bit9) = 0` (LE)
  - `I(bit7)/F(bit6) = 1` (interrupts masked — a selected entry convention)
  - `N/Z/C/V/Q = 0`
- **CPSR is written before SP** so that, on a banking engine, the SP write
  lands in the USER bank the entry code actually uses.

These are selected values, not a capture. The report (`initial_state`) records
two read-back snapshots: `configured_after_setup` (right after `reg_write`) and
`first_instruction_observed` (read from the VM at the first executed
instruction). The two must agree; a mismatch would indicate the mode switch
dropped the banked SP. The stop-state CPSR is also read back, so the report
shows the mode the code actually ran in (USER, `0x…d0`), never a stale
constant.

## Fail-closed boundaries (each stops the run and records the scene)

1. **Unknown SVC** — no services are implemented; the first one stops the run.
   A conditional SVC under a false condition does *not* stop (it never
   executed). The report may annotate the SVC with its independently verified
   3DS service name (e.g. `0x21 = CreateAddressArbiter`) as a *dependency
   label only* — the service was not executed.
2. **CP15 / coprocessor access** — `mcr`/`mrc`/`mcrr`/`mrrc` (note: `mcrr`,
   not the misspelling `mcrm`). `mrs`/`msr` are special-register moves and are
   not coprocessor transfers, so they do not stop.
3. **Real memory fault** — reported by the engine's own `UC_HOOK_MEM_INVALID`
   hook with the exact access code (unmapped vs permission, read/write/fetch).
   There is **no hand-rolled address estimator**: the engine decides what is a
   fault. The invalid hook returns False and does **not** auto-map the address.
4. **Invalid / undecodable instruction.**
5. **Instruction budget** exhausted.

ARM/Thumb is selected each instruction from the **actual CPSR T bit** read from
the VM (a Thumb-32 pair is never decoded as an ARM condition word). Branch
targets that read a register go through an explicit capstone→Unicorn register
table (the two enums are not interchangeable, e.g. CPSR is 3 vs 0x41).

## Control-flow tracing (bounded, not a precise backtrace)

`bl`/`blx` are recorded as **call candidates**. A later branch is labeled
`return_inferred` when its target equals the LR the engine actually holds. The
event list and the instruction ring are bounded; a long self-loop evicts early
entries (intended). `pop {pc}` / `ldm …{pc}` returns are not individually
resolved, and the remaining unbalanced call candidates are reported as such.
This is deliberately *not* claimed as a precise symbol stack.

## Exit codes

| code | meaning |
|------|---------|
| 0 | expected platform stop (a fail-closed boundary was reached and recorded) |
| 3 | `stopped_budget` (instruction budget exhausted before any platform stop) |
| 2 | tool/loader error (bad inputs, layout mismatch, unicorn error) |

**Exit 0 does not mean the game passed any check** — it means the trace
reached and recorded its first platform boundary.

## Limits / what this is not

- The kernel/thread modes are opt-in and off by default: the default CLI
  (`--kernel none --thread-context none`) implements no services and no TLS,
  and stops at the first SVC. `--kernel minimal-arbiter` adds only SVC `0x21`;
  `--kernel minimal-memory-query` inherits it and adds only SVC `0x02` (see
  the memory-query section below); `--thread-context kernel-tls` adds only the
  main thread's TLS block. Anything else still fails closed.
- The initial state is host-synthesized (documented per-register); it is not a
  real-hardware capture.
- A stop at an *earlier* point after any fix is a valid result; the harness is
  not loosened to force a particular PC.
- Reaching `svc #0x21` (CreateAddressArbiter) is a dependency boundary, not
  evidence that the game entered the menu or rendered anything.
- `game_booted` / `menu_running` / `original_resource_read` / `module_linked`
  / `drawing` are all asserted `false`.

## Optional in-scope kernel adaptation (`--kernel minimal-arbiter`)

The CLI accepts `--kernel {none,minimal-arbiter}` (default `none`, which keeps
the first-SVC-stop baseline exactly). `minimal-arbiter` adds a host-simulated
kernel object layer (`tools/mhxx/kernel_3ds.py`) that dispatches **only**
SVC `0x21` CreateAddressArbiter; every other SVC number (including the
`0x22` address-arbitration wait) is still a fail-closed stop — there is no
default success for any other service.

This is a **bounded adaptation of the original host code**, not a Vita game
port and not a claim of a real 3DS/Vita kernel:

- The HLE service allocates a real `AddressArbiter` object with a unique
  process-local handle and real creation-point/lifecycle state, and sets
  `R0=Result` / `R1=Handle` in the register file. The handle is an identifier
  of this simulated process, never a real kernel handle, and never a fixed
  constant returned without an object.
- The output-pointer address comes only from the runtime `R0` read at the
  svc (the original wrapper's own pushed pointer) — it is never guessed from
  SP. The HLE writes **no** guest memory: the **original** wrapper
  (`str r1,[r2]`) performs the store through that pointer, and the **original**
  caller stores the handle into the static global `0xd41058` (the address the
  caller loads from its literal pool). The mem hook observes and records these
  two real guest stores; if either is not reached it is reported as not
  observed, never faked with a host write.
- The service's real contract is libctru `svc.s:235-241` (no kernel input,
  returns `R0=Result`, `R1=Handle`); the original wrapper bytes at `0x12b110`
  are executed verbatim and never modified.
- Handle-table capacity exhaustion fails closed as `kernel_limit` (the real 3DS
  Result encoding is not verified, so it is not guessed). Unknown/expired
  handles return no object.
- After the in-scope SVC the run continues to the **next real unimplemented
  dependency** (CP15/TLS, another SVC, unmapped/permission, or the budget) and
  stops there, preserving the scene/bytes/CPSR/registers and a bounded prior
  PC chain. It does not expand a second service to get the title closer.

The report gains a `kernel` section (mode, `object_table` of allocated objects,
per-service `handled_svcs` events with before/after registers, the observed
guest stores, and the original static global's initial/final value). The
original resource/menu/module claims remain `false` unless the guest genuinely
reaches them. The baseline run is reported under `docs/evidence/runtime/
code-boot/`; the `minimal-arbiter` run is reported separately under
`docs/evidence/runtime/code-boot-arbiter/`.

## Opt-in guest thread context (`--thread-context kernel-tls`)

Explicit opt-in, requires `--kernel minimal-arbiter` (the CLI rejects
`kernel-tls` with `--kernel none`). Default stays `none`, so both recorded
baselines above are unchanged.

**Per-thread TLS object.** `kernel_3ds.ThreadState` is a real object: identity
(`thread_id`, `slot_index`), the slot VA range, and a 0x200-byte `initialized`
mask. Per 3dbrew Thread_Local_Storage the kernel hands each thread a 0x200-byte
block out of a 0x1000 KThreadLocalPage (8 slots). The main thread owns slot 0;
the other 7 slots of the page are **mapped with the page but never allocated**.
The page VA is chosen by *this simulated guest kernel* (`0x1ff82000` unless it
overlaps a mapped image range, in which case it steps down by whole pages); the
report records the chosen value and states that it is **not** a real-3DS fixed
TLS address.

**The MRC is executed by the CPU, not faked.** Setup programs CP15
`c13,c0,3` (TPIDRURO) through Unicorn 2.1.4's own `UcAArch32.cpr_write`, reads
it back with `cpr_read` and refuses to run if the backend did not retain the
value. The original `mrc p15,#0,r0,c13,c0,#3` at `0x12ab7c` then executes
natively; the destination register is read back from the engine register file
at the following instruction (recorded as `mrc_native_execution`, never written
by the host, never skipped). A mismatch against the programmed base stops as
`cp15_native_mismatch`.

**Opcode recognition (bit-exact, ARM word only).** The whitelist is decoded
from the 32-bit fields — `cond[31:28]`, fixed `bits[27:24]=0b1110`,
`opc1[23:21]`, `L[20]=1` (MRC read), `CRn[19:16]`, `Rd[15:12]`, `cop[11:8]`,
`opc2[7:5]`, fixed `bit4=1`, `CRm[3:0]` — and requires
`(cop,opc1,CRn,CRm,opc2) = (15,0,13,0,3)` with `Rd != pc`.
`mrc p15,#0,r0,c13,c0,#3` is `0xEE1D0F70`. The same bytes are independently
decoded through Capstone's rendered operands
(`p15, #0, r0, c13, c0, #3`); both decoders must agree or the access stops as
`cp15_coproc_access`. Thumb/Thumb-32 is never treated as an ARM condition word,
so a Thumb halfword is never mis-matched; a false-condition ARM coprocessor
instruction does not stop because it never executed. Every other CP15/MCR/MRRC
still stops.

**Fail-closed TLS bytes.** An engine-zeroed byte is not initialized content: a
CPU read of any byte the guest never stored stops as `tls_uninitialized_read`.
An access that crosses out of the main thread's 0x200-byte slot into another
slot of the page stops as `tls_unallocated_slot_read` / `_write` (the mapped
page does not license unallocated slots). An access that begins below the
mapped page is a real `unmapped_access` from the engine's fault hook — the host
does not reclassify it. Bytes are marked initialized only where the engine's
own write hook saw the guest store them, so `initialized_bytes` is a genuine
guest-written mask (`0` in the recorded run: no TLS field was written yet).

**Recorded result** (`docs/evidence/runtime/code-boot-tls/`): input
`sha256=961dd77c…e30018` unchanged, **351369** instructions (baseline arbiter:
351312), the original MRC at `0x12ab7c` produced `R0=0x1ff82000`, the original
`str r0,[r1,#4]` at `0x12ab84` stored that value into the real global
`0xd3f578` (captured: size 4, `pc=0x12ab84`, final value `0x1ff82000`), and the
run continued to the **next unimplemented boundary**: `svc #2` at `0x12b12c`
(bytes `020000ef`, `lr=0x12ab20`, `sp=0xde7fbc`) — a service this round does not
implement and whose 3DS name is not independently verified in this repository,
so no name is claimed. `game_booted` / `menu_running` / `original_resource_read`
/ `module_linked` / `drawing` all remain `false`.

## Opt-in memory-query kernel (`--kernel minimal-memory-query`)

Explicit opt-in; the CLI accepts `--kernel {none,minimal-arbiter,minimal-memory-query}`
(default `none`) and `minimal-memory-query` **inherits** `minimal-arbiter`
(SVC `0x21` still works). It adds exactly one service — SVC `0x02` QueryMemory —
and nothing else: SVC `0x22`, every memory-management service (`ControlMemory`
etc.), every other SVC, every CP15/VFP access and every real memory fault still
stop the run. The default and `minimal-arbiter` runs are unchanged (same
instruction counts and stops as the recorded baselines).

### QueryMemory contract (independently verified)

- `0x02` is QueryMemory (`azahar src/core/hle/kernel/svc.cpp` dispatch table;
  libctru `svc.s:25-38` `svcQueryMemory`).
- **The kernel input address is guest `R2`** — not the caller's `R0`/`R1`, which
  are its MemInfo/PageInfo output pointers. Outputs: `R0=Result`, `R1=base`,
  `R2=size`, `R3=permission`, `R4=state`, `R5=PageInfo.flags` (azahar
  `QueryProcessMemory:1500-1533`; `page_info->flags = 0` at `:1531`).
- MemInfo is 4×u32 `(base, size, permission, state)`; PageInfo is 1×u32.
- Permission bits Read=1, Write=2, Execute=4. MemoryState values 0–11
  (`Free 0 … Code 4, Private 5, Locked 11`); there is **no** stack/RO/data/TLS
  state value.
- The reply is the **merged contiguous VMA** with identical permission+state,
  not one page (`svc.cpp:1517-1528`). A free gap is itself a VMA (permission 0,
  state Free).
- The original wrapper at `0x12b128` (`push {r0,r1,r4,r5,r6}` / `svc #2` /
  five `str` to the two out pointers / `pop {r4,r5,r6}` / `bx lr`) is executed
  **verbatim**: the HLE writes only `R0-R5`, the guest performs the five stores.

### The VMA model is this host kernel's, not a capture

`kernel_3ds.GuestMemoryMap` is built from the regions the runner **actually
mapped in Unicorn**, and the registered set is cross-checked against the
engine's own `Uc.mem_regions()` list (a mismatch is a loader error, so the model
cannot claim a mapping the engine does not have). Registered regions:

| region | perm | state | state source (emulator authority) |
|--------|------|-------|-----------------------------------|
| text | RX (5) | Code (4) | `process.cpp` MapSegment(CodeSegment, ReadExecute, Code) |
| rodata | R (1) | Code (4) | `process.cpp` MapSegment(RODataSegment, Read, Code) |
| data | RW (3) | Private (5) | `process.cpp` MapSegment(DataSegment, ReadWrite, Private) |
| BSS | RW (3) | Private (5) | same segment/VMA; contiguous with data, so merged |
| host stack | RW (3) | Locked (11) | `process.cpp` stack HeapAllocate(ReadWrite, Locked) |
| TLS page | RW (3) | Locked (11) | `process.cpp` AllocateThreadLocalStorage MapBackingMemory(…, Locked) |

Adjacent regions merge only when permission **and** state are identical and the
state is proven (so text/rodata stay separate although both are Code, while
data+BSS become one VMA). The model then tiles the remaining window with free
gaps and asserts the tiling covers the window exactly.

The **window** is `VMManager::MAX_ADDRESS = 0x40000000` (`vm_manager.h:102`;
the header notes this is the New 3DS limit, Old 3DS used `0x20000000`). It is
**not** `0x10000000`: the TLS page at `0x1ff82000` lies above that. Sources are
recorded in the report; this is a documented choice under emulator authority,
not a hardware capture.

**Fail-closed refusals** (`stop_category = memory_query_failclosed`, with the
reason recorded and no guessed Result/state):

- address outside `[0, 0x40000000)` → `out_of_window`;
- containing region whose MemoryState is not proven → `unknown_state` (the
  region can still be registered with `state=None`; equality of unknown states
  never merges);
- an extent whose end would not fit the u32 `size` field / the window →
  `size_overflow`;
- missing `R2` input or no attached model → `missing_input` / `no_memory_map`.

The model is **not** a real 3DS address space: the real 3DS also maps linear
heap / shared page / VRAM, which this host does not create, and the stack and
TLS page placements are host choices. A query is answered only for the regions
this host kernel really mapped.

### Recorded result (`docs/evidence/runtime/code-boot-query-memory/`)

Run: `--kernel minimal-memory-query --thread-context kernel-tls`, input
`sha256=961dd77c…e30018` unchanged. **351479** instructions (TLS baseline:
351369). The original caller at `0x12ab00` executed its real downward search:
`r2=0x0FFFF000`, MemInfo out `0xde7fd0`, PageInfo out `0xde7fe0`. The query was
answered from the real VMA model: `base=0xDE8000 size=0x1F19A000 perm=0
state=0 (Free)` — the free gap between the host stack end and the TLS page —
with `PageInfo.flags=0`. All **five** wrapper stores were observed by the engine
at `0x12b134/0x12b138/0x12b13c/0x12b140/0x12b148` (values
`0xDE8000, 0x1F19A000, 0, 0, 0`), and the buffers read back immediately after
the fifth store match. The guest then took its own `state==0` bail path, clamped
`r4` to the `[0x0E000000, 0x0FFFF000)` window and tail-branched to `0x12ba7c`
(observed event); the run continued through a second native TPIDRURO MRC at
`0x12c6ec` (97 guest-written TLS bytes, all reads guest-written; with several
TPIDRURO reads in a longer run `thread_context.mrc_native_execution` records the
most recent one, while the first read is still evidenced by the captured guest
store at `pc=0x12ab84` into `0xd3f578`) and stopped at
the **next real blocker**: `vmsr fpscr, r0` at `0x12D664` (bytes `100ae1ee`,
`r0=0x03000000`, `lr=0x12aaf4`), which the engine refuses
(`UC_ERR_INSN_INVALID`). No FPSCR/VFP behaviour is emulated.
`game_booted` / `menu_running` / `original_resource_read` / `module_linked` /
`drawing` all remain `false`.

### Executor fixes made in the same round

- **SVC immediate**: decoded from Capstone's `CS_OP_IMM` operand, with a
  decimal-or-hex text fallback. The real `svc #2` renders as `#2`, which the old
  `#0x`-only parser dropped to `None`; the stopped scene now always carries the
  number (`stop_detail.svc_immediate`), and `0x02` is annotated as QueryMemory.
- **Thumb fetch**: the code hook reads exactly the instruction size the engine
  reports (2 or 4) and requires the decode to agree; a Thumb-32 is never guessed
  from the first halfword, and a Thumb-16 at the last two bytes of a page still
  executes. A disagreement stops as `invalid_instruction`.
- **Engine-refused instructions**: if the engine raises `UC_ERR_INSN_INVALID`
  for bytes that decode to a real instruction (here `vmsr`), the stop is
  classified `unsupported_platform_instruction` and the scene records PC,
  file offset, mode, CPSR, bytes, mnemonic and the engine error — instead of an
  empty `invalid_instruction` detail.

## Explicit CPU model (`--cpu`)

The model is fixed when the engine instance is constructed; Unicorn forbids
replacing it after initialization, so the CLI choice is applied at `Uc(...)`
and the report records the **actual** `ctl_get_cpu_model()` readback
(`cpu_model.actual_model_id` / `actual_model_name`), never the requested name.

- `unicorn-default` (default, legacy baseline): no model id is passed, exactly
  as in all earlier evidence. The report records the engine default actually
  seen (Cortex-A15 = id 17 on Unicorn 2.1.4).
- `arm11mpcore`: `Uc(UC_ARCH_ARM, UC_MODE_ARM, cpu=6)`, the ARMv6K/VFPv2-class
  model matching the original 3DS ARM11. A mismatch between the requested id
  and the readback is a loader error (no silent model swap).

The old path is unchanged by construction: with the default CPU and no FP
policy, the original `vmsr fpscr,r0` still stops the run exactly as before.

## Explicit FP launch context (`--fp-context`)

Explicit opt-in; `kernel-enabled-vfp` requires `--thread-context kernel-tls`
(the policy is recorded on the guest main thread). Default `none` writes no FP
register, so an original VFP access is still a fail-closed stop.

`kernel-enabled-vfp` is a **host guest-kernel launch policy, NOT a captured
real-3DS state**. The real 3DS entry CPACR/FPEXC/FPSCR values were never
captured. The host read-modify-writes only:

- CPACR `p15,0,c1,c0,2`: CP10 bits [21:20] and CP11 bits [23:22] = `0b11`
  (full access), every other CPACR bit preserved.
- FPEXC: `EN` (bit 30) = 1, every other FPEXC bit preserved.

FPSCR is deliberately not written: it stays at the backend reset value, and the
original guest `mov r0,#0x03000000; vmsr fpscr,r0` at `0x12D660`/`0x12D664` is
the only writer. `report.json.fp_context` records before/after readbacks for
CPACR/FPEXC/FPSCR/FPSID and the checks (`cpacr_other_bits_preserved`,
`cpacr_cp10_cp11_full_access`, `fpexc_en_set`, `fpexc_other_bits_preserved`,
`fpscr_unchanged_by_setup`, ...). A backend that refuses to retain `FPEXC.EN`
makes setup fail closed; a CPACR field it refuses to retain is recorded honestly
(`cpacr_write_retained_in_full=false`), never synthesized.

The runner observes the original VMSR through CPU readbacks: FPSCR immediately
before the VMSR and again at the next code hook, plus the guest R0 from the
preceding `mov`. `vmsr_native_execution.produced_by_original_guest_vmsr` is
true only when the post value differs from the pre value, equals that guest R0,
and R0 is preserved. The host does not write FPSCR, modify R0/PC, patch guest
bytes, or emulate the VMSR. If the instruction still faults after the policy is
applied, the run keeps the complete CPU/CPACR/FPEXC/readback scene and returns
the fail-closed stop (no relaxation).

## Instruction-count semantics

`execution.instruction_count` is the number of code-hook observations: the
instructions the engine was about to execute. It includes the final instruction
that blocked or was not completed and every SVC instruction the HLE answered.
It is **not** a count of fully native guest instructions. The numeric field is
kept unchanged for baseline comparability; the meaning is stated in
`execution.instruction_count_semantics`.

## Recorded ARM11/VFP result (`docs/evidence/runtime/code-boot-vfp/`)

Run: `--kernel minimal-memory-query --thread-context kernel-tls
--cpu arm11mpcore --fp-context kernel-enabled-vfp`, input
`sha256=961dd77c…e30018` unchanged. Actual model readback: id **6**
ARM11MPCore, FPSID `0x410120B4`. CPACR `0xC0000000 → 0xC0F00000` (cp10/cp11 full
access, other bits preserved), FPEXC `0x00000000 → 0x40000000` (EN), FPSCR left
at `0x00000000`. The original VMSR at `0x12D664` then executed on the CPU:
FPSCR read `0x00000000` before and **`0x03000000`** after, equal to the guest R0
loaded by the guest's own `mov`; R0 preserved, guest bytes unchanged. The guest
continued (via its real `bx lr`) to the next unknown boundary, `svc #0x2b` at
`0x12C258` (file off `180824`, bytes `2b0000ef`, two register outputs, SVC name
unverified and not asserted). 351492 code-hook observations, exit 0. The old
default path remains at 351479 and still stops at the VMSR. No later service
was implemented, no VPK was produced, and no menu/Vita-engine state is claimed.

## Opt-in process context (`--process-context ctr-exheader`)

`--kernel minimal-process-info --process-context ctr-exheader` builds a
`kernel_3ds.ProcessState` from the title's REAL exheader and uses it for two
things: the guest main-thread stack placement and SVC `0x2B` GetProcessInfo.
Both flags are required together; either alone is a tool error.

Parsing (fail-closed, no guessed kernel version):

- the ARM11 kernel-capability block is the 28 `u32` words at exheader offset
  `0x370` (`ExHeader_ARM11_KernelCaps`, ncch_container.h:200-204);
- the kernel-release descriptor is the unique word with
  `(word >> 20) & 0xFE0 == 0xFC0`, and `kernel_version = word & 0xFFFF`
  (`Process::ParseKernelCaps`, process.cpp:138-199). **No** descriptor, or more
  than one, aborts the run before execution (no default version, no firmware
  mapping);
- `linear_base = kernel_version < 0x22C ? 0x14000000 : 0x30000000`
  (`GetLinearHeapAreaAddress`, process.cpp:291-294);
- the type-20 answer is `(FCRAM_PADDR(0x20000000) - linear_base)` evaluated in
  **u32** and then zero-extended into the `s64` output (svc.cpp:1975-1977), so
  `0x14000000 → low 0x0C000000 / high 0`, `0x30000000 → low 0xF0000000 /
  high 0`. The high word is emulator-authority only (3dbrew documents the low
  u32); it is never claimed as a hardware capture;
- the stack is `[HEAP_VADDR_END(0x10000000) - stack_size, 0x10000000)`
  (`HeapAllocate(..., ReadWrite, Locked)`, process.cpp:247-248). This is an
  **emulated profile** from the exheader, not a captured real-3DS SP. In this
  mode the canonical stack is the ONLY stack mapped: the baseline
  host-synthesized stack above the last segment is not created, overlap with
  the image page regions and ARM32 overflow are rejected at load time, and the
  VMA model is rebuilt from the new `Uc.mem_regions()` so QueryMemory answers
  reflect the real mappings (they are never reused from an earlier run).

SVC `0x2B` GetProcessInfo (libctru svc.s:311-318 / svc.h:715, azahar
svc.cpp:207/1975-1977, 3dbrew "GetProcessInfo"):

- handled for exactly one request: `R1 == 0xFFFF8001` (libctru
  `CUR_PROCESS_HANDLE`; an AddressArbiter handle is **not** a process) and
  `R2 == 20` (`LINEAR_BASE_ADDR_OFFSET`). Anything else stops the run with
  `process_info_failclosed` and the request recorded; no Result code is
  invented for it, and no other type/handle is answered;
- the HLE writes only `R0=Result(0)`, `R1=low`, `R2=high`. It writes **no**
  guest memory. The original wrapper at `0x12C254` stores the two words
  through the runtime out pointer (`str r1,[r3]` at `0x12C260`,
  `str r2,[r3,#4]` at `0x12C264`) and the original caller stores the low word
  into the original global `0x00D612DC` (`str r0,[r1,#4]` at `0x12BAAC`); those
  guest stores are captured by the engine's write hook and the final global is
  read back from the VM. The host never writes that global;
- the global is `0x00D612D8 + 4`, its low word is what the caller consumes and
  its high word is discarded by the original code;
- type 20 is a process address-policy value (linear-heap VA→PA base offset).
  Answering it does **not** map a linear heap, and this host still maps no
  linear-memory/IO pages.

Recorded run: `docs/evidence/runtime/code-boot-process-info/` — kernel version
`0x22E` from descriptor `0xFC00022E` @ `0x39C`, linear base `0x30000000`,
offset `0xF0000000:0x00000000`, canonical stack `[0x0FFF0000,0x10000000)`,
SVC `0x2B` handled at `0x12C258` (file off `180824`, bytes `2b0000ef`), the
three guest stores confirmed at `0x12C260`/`0x12C264`/`0x12BAAC`, global
`0x00D612DC` `0x0 → 0xF0000000`, 351613 observations, exit 0 at the next
boundary `svc #0x2D` @ `0x12DEFC` (file off `188156`, bytes `2d0000ef`).

## Opt-in srv: named port + `ConnectToPort` (`--kernel minimal-srv-connect`)

`--kernel minimal-srv-connect` inherits every earlier opt-in mode
(`minimal-arbiter` → `minimal-memory-query` → `minimal-process-info`) and adds
exactly one named port and one service. It requires
`--process-context ctr-exheader` (the session owner record is the real-exheader
`ProcessState`); without it the mode is a tool error.

### What is registered (and what is not)

- Exactly ONE named port, `srv:`, is registered by the **host guest kernel at
  setup** -- not by a guest SVC, because the firmware-side registration of a
  real console was never captured. Registration binds a real server-side object
  (`SrvServerService`), which this round carries **connection state only**:
  connected client session ids, handed server session ids, request/reply
  counters and `commands_implemented = []`.
- No other name exists in this kernel. In particular `srv:pm` (the neighbouring
  string in the original rodata) is **not** registered and is refused as an
  unknown port; names are never auto-registered, and no name is ever aliased to
  `srv:`.
- Capacity `max_sessions = 64` for `srv:`, from the reference emulator:
  `src/core/hle/service/sm/srv.cpp:293 SRV::SRV(...) :
  ServiceFramework("srv:", 64)` → `service.cpp:141-145
  ServiceFrameworkBase::InstallAsNamedPort` → `KernelSystem::CreatePortPair(64,
  "srv:")`, with the check `client_port.cpp:28 R_UNLESS(active_sessions <
  max_sessions, ResultMaxConnectionsReached)`. This is **emulator-derived**, not
  a retail-verified constant, and is recorded with that provenance.

### SVC 0x2D ConnectToPort

Contract (libctru `svc.s:329-335` / `svc.h:755`, azahar `svc.cpp:639-659`, and
the ORIGINAL wrapper bytes at `0x12DEF8`):
guest `R0` = out-handle pointer, guest `R1` = VAddr of the NUL-terminated port
name; the kernel returns `R0=Result`, `R1=session handle`. The original wrapper
(`str r0,[sp,#-4]!` / `svc #0x2d` / `ldr r2,[sp]` / `str r1,[r2]` / `add sp,#4`
/ `bx lr`) performs the handle store itself, so the HLE sets **registers only**
and never writes guest memory.

Name reading is done by the runner from the guest's `R1`, never from a host
constant. `uc.mem_read` does not fire the engine's guest hooks, so the read is
guarded explicitly, **one byte at a time**:

- azahar rule: at most 11 characters plus the NUL; the 12th byte is examined
  only to detect an over-long name (`svc.cpp:644` `PortNameMaxLength = 11`,
  `ReadCString(name, 11+1)`);
- each byte must lie in a mapped, READABLE, non-free-gap VMA of the model built
  from this run's real Unicorn mappings (`GuestMemoryMap.resolve`);
- a byte inside the TLS page must belong to the main thread's allocated slot
  **and** be guest-initialized (the TLS initialized mask), so a kernel read
  cannot launder uninitialized TLS bytes into a validated name;
- the byte-wise loop means a legal NUL in the last byte of a mapped page is
  accepted instead of being refused by a 12-byte read that would cross into an
  unmapped page.

`Kernel3DS.dispatch` stays pure: the runner passes `port_name` plus the
`name_validation` record, and dispatch never touches the VM.

Outcomes (all fail-closed; **no Result code is ever invented** -- the reference
`ResultNotFound 0xD88007FA` is emulator-derived and is not encoded):

| case | behaviour |
|---|---|
| missing/invalid/over-long/unmapped/uninitialized name | stop `srv_connect_failclosed` with `name_validation.reason` |
| name not registered | stop `srv_connect_failclosed`, reason `unknown_named_port`, `registered_ports` listed |
| port at capacity | stop `srv_connect_failclosed`, reason `max_connections_reached`, no session created |
| handle table full | stop `kernel_limit`; the session pair, its handoff record and the port's capacity slot are **rolled back** (`rollbacks` counter), so no open orphan remains |
| success | real `ClientSession`/`ServerSession` pair, guest handle bound to the **ClientSession object** (`handle_table.allocate('ClientSession', …, session=…)`), `R0=0`, `R1=handle` |

Both session ends carry their ids, the port name (`srv:` / `srv:_Client` /
`srv:_Server`), the `owner_process` record (pseudo-current handle `0xFFFF8001`,
`kernel_version`, `linear_base` from the real exheader) and a lifecycle flag.

Session delivery follows the reference branch exactly
(`client_port.cpp:35-39`): *if* the server port has a handler it calls
`hle_handler->ClientConnected(server)`, **else** it queues the session in
`pending_sessions` for a later `AcceptSession`. This port always has a bound
service object (the handler analog) -- a port with no backend is refused with
`no_server_backend` and never creates a session -- so a successful connect
HANDS THE SESSION OFF: the server end records `handed_to_backend=true`,
`accepted=false`, `pending_for_accept=false`, and the port's
`pending_sessions` / `pending_session_ids` stay **empty**. "No command is
implemented yet" is a property of the service, not an accept-pending session;
there is no fake accept path and no `ServerPort` service. Closing the handle
closes **both** ends, drops the live handoff record (backend
`handed_server_session_ids` / `connected_client_session_ids`) and releases the
port's capacity slot (`ConnectionClosed`), so a later connect succeeds with a
new handle. The handle table is a narrow extension of the existing one: the
`AddressArbiter` path is untouched, and unknown/closed handles still resolve to
`None`.

### SVC 0x32 SendSyncRequest: captured, never answered

The service object implements no command, so SVC `0x32` remains **unhandled**
in every mode. In `minimal-srv-connect` the runner additionally records the
request before stopping (category `srv_ipc_unimplemented`), because it is the
next real boundary:

- `R0` must resolve to an open `ClientSession` object of this process; anything
  else stops with `srv_ipc_failclosed` / `unknown_session_handle` before any
  buffer is read;
- the command buffer is the caller thread's `TLS + 0x80`, span limit `0x100`
  (3dbrew Thread_Local_Storage; azahar `ipc.h:15`
  `COMMAND_BUFFER_LENGTH = 0x100/sizeof(u32)`);
- the 4-byte header must be **fully guest-initialized**, otherwise the run stops
  with `uninitialized_command_header` and the mask -- the engine's zero bytes are
  never decoded as a header;
- the header is decoded with the reference bitfields (`ipc.h:42-47`):
  bits 0-5 translate words, bits 6-11 normal words, bits 16-31 command id;
- the declared span `4 + 4*normal + 4*translate` must fit the `0x100`-byte
  buffer, and the declared normal/translate words are captured **word by word
  only as far as the guest initialized them**. The first word with an
  uninitialized byte stops the capture; the remaining declared words are
  recorded as unknown and are NOT read and NOT treated as zero. Nothing outside
  the declared span is read, and reading never marks a TLS byte initialized;
- no reply is written, no implicit success is produced, and no service command
  is claimed. The record explicitly separates
  `port_endpoint_registered` / `connected_session` (true) from
  `ipc_implemented` (false) and `ipc_reply_sent` (false).

Recorded run: `docs/evidence/runtime/code-boot-srv-connect/` -- `srv:`
registered (capacity 64, emulator-derived), SVC `0x2D` handled at `0x12DEFC`
(name read from `0x00C911A0` = `srv:\0`), handle **2** bound to ClientSession
id 1 paired with ServerSession id 1 (handed to the bound service object:
`active=1`, `pending=[]`, `handed=[1]`), original store `0x12DF04` →
`0x00D41084 = 2` and the global read back as `2`, then SVC `0x32` at
`0x12ACBC` with `R0=2`, header `0x00010002` (command 1, translate 2), translate
word 0 = `0x20` and word 1 uninitialized (unknown; the reference kernel fills
that word with the calling process id: `hle_ipc.cpp:203-205` `case
IPC::DescriptorType::CallingPid: cmd_buf[i++] = src_process.process_id`), reply
not sent, 351634 observations, exit 0.

The recorded srv-connect run above is the **protocol-off** boundary: it stays
valid exactly as described. Answering that request is a separate, explicit
opt-in (`--srv-protocol register-client`), documented next.

## Opt-in srv: IPC command 1 `RegisterClient` (`--srv-protocol register-client`)

`--srv-protocol register-client` (default `none`) makes the host guest kernel
answer **exactly one** IPC command on a real connected `srv:` session: command
1, `RegisterClient`. It requires `--kernel minimal-srv-connect`,
`--process-context ctr-exheader` **and** `--thread-context kernel-tls`; without
any of them the CLI is a tool error, and `Kernel3DS` raises if the combination
is built programmatically. Every earlier behaviour is unchanged when the flag
is absent (the 150 pre-existing tests still pass unchanged and every earlier
evidence run stands: the protocol-off profile reproduces its accepted stop).

### Compatibility source (NOT Nintendo's kernel, NOT a console capture)

The semantics implemented are those of the **Luma3DS `sysmodules/sm`**
(TuxSH's open-source `3ds_sm` replacement, MIT)
`sysmodules/sm/source/srv.c:20-31`
(sha256 `e6737358b405cc86da91a9071bd009b30f2dda5e86e9cd833cde450c70ffdd4e`,
Luma3DS `master` = `cef6015b5d7005e51675855ff8b451299dcf5706`):

```c
        case 1: // RegisterClient
        {
            if(cmdbuf[0] == IPC_MakeHeader(1, 0, 2) && cmdbuf[1] == IPC_Desc_CurProcessId())
            {
                sessionData->pid = cmdbuf[2];
                cmdbuf[0] = IPC_MakeHeader(1, 1, 0);
                cmdbuf[1] = 0;
            }
            else
                goto invalid_command;
            break;
        }
```

(quoted verbatim, lines 20-31; the local copy of `srv.c` re-hashes to
`e6737358b405cc86da91a9071bd009b30f2dda5e86e9cd833cde450c70ffdd4e`).

This project implements only that branch, and only its *accepting* side:

1. the header is compared as a **whole word** against `IPC_MakeHeader(1,0,2)` =
   `0x00010002`. Bits 12-15 (unused) must be zero and the parameter counts must
   be exactly 0 normal / 2 translate; command id `1` alone is **not** enough.
   (The reference emulator's stub only compares the command id, and its
   unimplemented-command path fabricates a `ResultSuccess` reply --
   `service.cpp:155-186` `// TODO(bunnei): Hack - ignore error`. Neither is
   followed here.)
2. the descriptor is compared as a whole word against
   `IPC_Desc_CurProcessId()` = `0x20` (exactly one CallingPid word).
3. the only state change is binding the session to the caller PID
   (`sessionData->pid`, `ServerSession.bound_pid`). No `ProcessData`, no PM
   registration, no service-ACL table, no privilege: Luma's own ACL check is
   compiled out (`services.c:39-46 checkServiceAccess` returns true), so no ACL
   strength can be copied from it, and binding is not a grant.
4. the reply is `IPC_MakeHeader(1,1,0)` / `0` = `0x00010040` / `0` -- one
   normal (untranslated) word, which is what a client can read back from
   `cmdbuf[1]`.

Anything else (another command id, a different header word, another descriptor,
an over-declared span, an uninitialized header/descriptor) is **refused with no
reply at all**. Luma's `0x00000040 / 0xD9001830` invalid-command reply is
deliberately not encoded: a reply is only ever produced for the one verified
command, so an unimplemented request can never be mistaken for a working
service.

### CallingPid translation and the synthetic process PID

`cmdbuf[2]` is **not client data**: libctru never writes it (`source/srv.c:82-92`)
and documents it as "a placeholder that will be replaced by the current process
ID by the kernel" (`include/3ds/ipc.h:63-67`); the reference kernel writes its
own `src_process.process_id` into the *server* copy (`hle_ipc.cpp:203-205`). So:

- the host **never reads** the guest placeholder word (a hostile `0xDEADBEEF`
  there is irrelevant and is recorded as ignored), and never writes it back;
- the server-side translated request is `[0x00010002, 0x20, <host PID>]`,
  assembled from the two **verified** guest words plus the session owner's
  identity. It exists only in the report/decision record --
  `written_to_client_memory = false`;
- the PID itself is allocated by THIS host guest kernel at process creation
  (`ProcessIdentity` + `SyntheticPidAllocator`): monotonic inside one kernel
  lifetime, never reused, first value `0x10` (an explicit host policy choice),
  independent per `Kernel3DS` instance, and **not** derived from the exheader
  and **not** a retail-console PID. `svcGetProcessId` /
  `svcGetProcessIdOfThread` are NOT implemented; the identity exists so that the
  session binding and the IPC translation use one stable value;
- `ServerSession.bound_pid` starts at `0xFFFFFFFF` (Luma `main.c:168
  sessionData->pid = (u32)-1`) and is bound on success. A repeated legal command
  overwrites the same value (`pid_bindings` counts it), exactly like Luma's
  unconditional branch.

### The reply is real guest memory; the client reads it itself

The kernel writes **only the 8 reply bytes** (`0x00010040`, `0`) into the client
command buffer at `TLS+0x80` via `uc.mem_write` and marks exactly those bytes in
a **separate `kernel_written` mask**. `ThreadState` therefore keeps two
disjoint provenances:

| mask | meaning |
|---|---|
| `initialized` (unchanged name/counter) | bytes the ORIGINAL guest stored |
| `kernel_written` (new) | bytes a host kernel reply actually wrote |
| union (`known`, used by the guest-read check) | either of the above |

`uc.mem_write` does not fire the engine's write hook, so the mask is marked
explicitly; no other TLS byte is touched and the whole TLS slot is never
pre-initialized. `SVC 0x32`'s return value `R0 = 0` is the kernel **transport**
Result (the real kernel returns it there) and is independent of the service
Result word in the buffer. Execution then **continues** past the svc: the reply
is not consumed by the host. The runner watches the reply bytes and records the
ORIGINAL guest load that consumes the service Result -- PC, address, value, the
decoded destination register and that register's value at the next instruction
(recorded run: `ldrge r0, [r4, #4]` at `0x12ACC8` reading `0x1FF82084` = `0`).

### Boundaries kept

- Refused with **no reply** (stop `srv_ipc_failclosed`, original scene
  preserved, `reply_sent=false`): an unknown/closed handle, a non-session
  kernel object (`wrong_handle_kind`), a session on another port
  (`not_the_srv_port`), an uninitialized header or descriptor, an over-declared
  span, any other command id, and any header other than `0x00010002`.
- `implemented_commands = [1]` is reported instead of "srv implemented"; the
  service object's `commands_implemented` is the same list.
- The port/session lifecycle, capacity, rollback and `pending_sessions`
  semantics of the previous round are untouched (`active=1`, `pending=[]`,
  `handed=[1]` remain the expected values).
- `srv:pm`, PM registration, `GetServiceHandle`, notifications and every other
  service remain unimplemented; the run stops at the next SVC or IPC boundary.
- There is exactly one command entry point (`srv_ipc.evaluate_register_client`);
  no generic IPC interpreter is built, and the old capture path and the new
  answering path share the same snapshot reader.

### Recorded run: `docs/evidence/runtime/code-boot-srv-register/`

Same input (`sha256 961dd77c…e30018`), same kernel/CPU/FP/TLS profile plus
`--srv-protocol register-client`: **352166** code-hook observations (the
protocol-off run recorded 351634), exit 0, BSS unchanged
(`[0xD64BE0, 0xDD7144)`, 468324/468324 bytes, `matches_range=True`).

- `srv:` connect as before (`0x12DEFC`, handle 2 → ClientSession 1 /
  ServerSession 1).
- `SVC 0x32` at `0x12ACBC` with `R0=2`, header `0x00010002`, descriptor `0x20`:
  **answered**. Reply `0x00010040 / 0`, 8 bytes at `0x1FF82080`,
  transport `R0=0`, translated request `[0x00010002, 0x20, 0x10]`,
  `ServerSession.bound_pid 0xFFFFFFFF → 0x10`, `pid_bindings=1`.
- The original caller consumed the result at `0x12ACC8`.
- TLS provenance: 105 guest-written bytes (unchanged), **8** kernel-reply bytes
  `[0x80,0x88)`, known = 105 (the reply overwrote the guest's own two request
  words, so the union did not grow), client placeholder `0x1FF82088` still
  **unknown** and never written by the host; the command-buffer read at run end
  captures exactly the 8 reply bytes and stops at offset 8.
- Next boundary: `svc #0x37` (GetThreadId, libctru `svc.s:373-380`) at
  `0x12D6B8`, file offset `186040`, bytes `370000ef`, category
  `svc_unhandled` -- nothing past it executed. `game_booted`, `menu_running`,
  `original_resource_read`, `module_linked`, `drawing` all remain false.

## Opt-in thread query: `SVC 0x37 GetThreadId` (`--thread-queries current-id`)

`--thread-queries current-id` (default `none`) makes the host guest kernel
answer **exactly one** thread service: `SVC_GET_THREAD_ID` (`0x37`) for the
libctru **pseudo-current-thread** handle `CUR_THREAD_HANDLE` (`0xFFFF8000`).
It requires `--thread-context kernel-tls` (there must be a real `ThreadState`);
`Kernel3DS` raises and the CLI is a tool error otherwise. Without the flag,
`0x37` stays an unhandled fail-closed boundary, so every earlier profile keeps
its accepted stop (the 180 pre-existing tests still pass unchanged).

This adds **no** thread handle, `CreateThread`, scheduler, wait/sleep, thread
lifecycle or any other thread service; the kernel still carries exactly one
thread, the guest main thread it already had.

### Kernel ABI (independently verified)

| item | value |
|---|---|
| SVC | `0x37` `GetThreadId` (`libctru svc.s:373-380`, `svc.h:913`; 3dbrew SVC table row `0x37`; azahar `svc_wrapper.h:131-143`) |
| kernel input | **R1** = thread handle (nothing else) |
| kernel output | **R0** = Result, **R1** = `u32` thread id |
| guest R0 | the caller's C out-pointer -- a residue the kernel **does not read**; the HLE overwrites it with the Result |
| pseudo-handle resolution | `0xFFFF8000` names the **current thread object** (azahar `handle_table.cpp:81-85`), i.e. this kernel's one `ThreadState`; it is not a `HandleTable` entry and must not be confused with `CUR_PROCESS_HANDLE` (`0xFFFF8001`) |

The ORIGINAL instructions do the guest-memory work: the wrapper
`0x12D6B4 str r0,[sp,#-4]!` / `svc #0x37` / `ldr r2,[sp]` / `str r1,[r2]` /
`add sp,#4` / `bx lr` stores the id through the runtime out-pointer, and the L2
caller `0x12B1A4 str r0,[r4,#0x38]` stores it into the caller's own field
(recorded run: `r4=0xD859FC` → `0xD85A34`). The HLE writes **R0/R1 only**; a
host write of the out-pointer or of the caller field is never performed.

### Thread identity: allocated once, from this kernel

`ThreadState.thread_id` is a **host allocation**, allocated once when the
ThreadState is created (`Kernel3DS.allocate_main_thread`), from a small
monotonic per-kernel counter (`ThreadIdAllocator`, `THREAD_ID_START = 1`, never
reused, `allocs_per_query = 0`). Its record is stored on the ThreadState
(`thread_id_provenance`) and reported under `kernel.thread_id.*`. It is
**not** a constant written into the answer, **not** incremented per query,
**not** derived from the TLS slot address, **not** the synthetic process PID
(`0x10`) and **not** a PSV host thread id. The `1` start keeps every
already-accepted value unchanged (the value now has a provenance record instead
of a bare literal); the shape is azahar's (`kernel.cpp:46`, `:175`,
`thread.cpp:419`) and is labelled an **emulated** convention, not a capture.

### Boundaries kept

Stop `thread_id_failclosed` (original scene preserved, **no Result invented**,
no store, `query_count = 0`) for: missing R1 (`missing_input`), no ThreadState
(`no_thread_context`), the pseudo-**process** handle (`process_pseudo_handle`),
a real handle of another kind (`wrong_handle_kind`: AddressArbiter /
ClientSession -- this kernel has no `Thread` kind), and an unknown or closed
handle (`unknown_thread_handle`). A repeated query returns the same id.

### Recorded run: `docs/evidence/runtime/code-boot-thread-id/`

Same input (`sha256 961dd77c…e30018`), same profile as `code-boot-srv-register`
plus `--thread-queries current-id`: **352 678** code-hook observations (the
previous run recorded 352 166; the extra 512 are the instructions after the
answered svc), exit 0, BSS `[0xD64BE0, 0xDD7144)` 468 324/468 324
(`matches_range=True`), TLS/CPU/FP unchanged.

- `SVC 0x37` at `0x12D6B8` (file off `186040`, bytes `370000ef`), `R1=0xFFFF8000`,
  `R0=0xFFFFFC8` (unread out-pointer), `R4=0xD859FC`, `SP=0xFFFFFC4`,
  `LR=0x12DD44`, `CPSR=0xD0`: **answered** `R0=0` / `R1=1` from
  `ThreadState.thread_id` (`issued=['0x1']`).
- Two native guest stores observed: `0x12D6C0` → `0x0FFFFFC8 = 1` and
  `0x12B1A4` → `0xD85A34 = 1`; readbacks `[1]`/`[1]`,
  `caller_field_holds_thread_id=true` (field was `0` before the call).
- Next boundary: `unmapped_access` reading `0x1FF80040` with the original
  `ldr r0,[r0,#0x40]` at `0x127D04` (file off `163076`, bytes `400090e5`);
  this host maps no page at `0x1FF80000` and interprets nothing there.
- `game_booted`, `menu_running`, `original_resource_read`, `module_linked`,
  `drawing` all remain false.

A runner detail was added in the same round: the engine memory-fault stop
detail now also carries the faulting instruction (`pc`, `file_off`,
`mode_at_fault`, `bytes`, `mnemonic`, `op_str`) from the ring entry recorded for
that PC, so the scene is in `report.json` and not only in `trace.json`.

## Opt-in system profile: read-only CONFIG_MEMORY (`--system-profile old3ds-exheader`)

`--system-profile old3ds-exheader` (default `none`) maps the 3DS kernel's
**CONFIG_MEMORY** page — exactly one read-only `0x1000` page at
`0x1FF80000` — and initializes only the four region fields whose values the
host can prove, so the original getter at `0x127D04`
(`ldr r0,[r0,#0x40]` on the `0x1FF80000` literal) reads its field natively
and the run continues to the next real boundary. Default `none` is unchanged:
the accepted `0x1FF80040` unmapped-read stop is preserved (a verification run
without the flag reproduced the accepted thread-id boundary exactly — same
352 678 observations, same stop, same registers).

The profile requires a memory-query kernel mode (`minimal-memory-query`,
`minimal-process-info` or `minimal-srv-connect`) because the page is
registered in the guest VMA model that only those modes build from the run's
real engine mappings (setup cross-checks the registered set against
`Uc.mem_regions()`).

### Parsing (fail-closed, no guessed firmware)

- The ARM11 system-local-caps block is exheader file offset `0x200`
  (`ExHeader_ARM11_SystemLocalCaps`, azahar `ncch_container.h:169-199`);
  `system_mode` is `flags0` at `0x20E`, bits [4:7] (this title: `0x34` → 3).
- The mode must be a row of the **Old 3DS** `memory_region_sizes` table
  (memory.cpp:30-41): rows 0, 2, 3, 4, 5. The unused row 1, the New 3DS rows
  6/7 and any undefined value refuse the profile — no default 3, no random
  firmware. A sum check re-verifies the row covers the whole 128 MiB Old FCRAM.
- The n3ds caps fields (`n3ds_cpu_flags`/`n3ds_mode`) are reported from the
  real bytes but play **no** role in the Old/New choice: that is the explicit
  host profile, never inferred from the title (nor from its lowest kernel
  version). Nothing here is a real-hardware capture.

### The 16 known bytes and the 4 080 unknown ones

Only `APPMEMTYPE` (+0x30 = the mode value), `APPMEMALLOC` (+0x40),
`SYSMEMALLOC` (+0x44) and `BASEMEMALLOC` (+0x48) are written by the host
kernel at setup (source: memory.cpp:62-65 `MemoryInit` from the selected
table row; offsets: config_mem.h:35-39). Every other byte stays **unknown**:
the engine's zero fill is not a legal kernel value and the reference
emulator's whole-page memset is deliberately not followed. The runner's read
guard checks the known-byte mask before any load takes effect: a read of an
unknown byte, or of an extent that leaves the page, stops the run as
`config_memory_unknown_read` (PC/address/size and the offending offsets
recorded). A guest **write** can never reach the write hook — the page is
mapped read-only, the engine's own permission hook is the protection fault,
and the store is never book-kept as a guest write. A read watch (same narrow
mechanism as the srv reply-read capture) records the original load: value
read back from guest memory, destination register decoded from the load
instruction, register file read at the next instruction; the host never writes
the register or skips the PC.

### Mapping and QueryMemory

The page is registered in the VMA model with the reference kernel's own
values — `MemoryState::Shared` (= 6, `vm_manager.h:39-52`) and
`VMAPermission::Read` (`memory.cpp:168-172` `MapSharedPages`) — so a later
QueryMemory of the page answers Shared/Read from the same model rebuilt from
this run's real mappings. The neighbouring `0x1FF81000` shared-time page, the
linear heap and the rest of FCRAM are not mapped.

### Recorded run (`docs/evidence/runtime/code-boot-config-memory/`)

Same input (`sha256 961dd77c…e30018`), the accepted thread-id profile plus
`--system-profile old3ds-exheader`: **352 693** observations (15 more than the
thread-id run), exit 0. `flags0=0x34` → `system_mode=3` (Dev2): APPMEMTYPE
`0x00000003`, APPMEMALLOC `0x05000000`, SYSMEMALLOC `0x01C00000`,
BASEMEMALLOC `0x01400000` (16 known / 4 080 unknown bytes). The original LDR
at `0x127D04` read `0x1FF80040` on the CPU: `r0` held `0x1FF80000` at the read
hook and `0x05000000` at the next instruction (`destination_holds_the_read_value`
true) — one read observation, all reads of known fields only. The guest wrote
no page byte (`config_memory` segment writes: 0). Next boundary:
`svc #0x38` (GetResourceLimit, libctru `svc.s:384`/`svc.h:920` — labelled only,
not implemented) at `0x127F70` (file off `163696`, bytes `380000ef`),
`r0=0xFFFFFE8` (stack out-pointer), `r1=0xFFFF8001`, `r4=0x5000000`,
`sp=0xFFFFFDC`, `lr=0x127D38`, `cpsr=0x800000D0`. BSS unchanged
(117 232 writes, 468 324/468 324, `matches_range=True`); only the stack segment
grew (612 → 628 bytes). `game_booted` / `menu_running` /
`original_resource_read` / `module_linked` / `drawing` remain false.

### Application ResourceLimit (Commit) — SVC 0x38 → 0x3A → 0x23

`--resource-limits application-commit` (default `none`; the config-memory run
above still stops at the unhandled `0x38`) answers the **Application** category
query the original guest already issues at boot, backed by the one per-category
`ResourceLimit` object and an **App Commit ledger seeded from this run's
actually-mapped page ranges**. The guest executed all three services in order —
`0x38` (`r1=0xFFFF8001`, result 0, new query handle 3, the original wrapper
`str r1,[r2]` storing it at `0x127F78`), `0x3A` (count 1, name `Commit`, the
8-byte s64 `00 80 ce 00 00 00 00 00` = LE `0x00CE8000` written into the values
array as the round's one licensed guest-memory write, then the original getter
`ldr r0,[sp]` reading the Commit low word back into `r0`), and `0x23` (result
0, the query reference dropped while the backing and its charges survive) — and
then continued to the next real platform boundary, `svc #1` (ControlMemory) at
`0x127F54` (bytes `010000ef`), where it stopped (352 737 observations, exit 0).

The current Commit `0x00CE8000` (13 533 184 B) is the sum of the ranges the run
actually mapped — text `0xAE6000`, rodata `0x13E000`, data `0x41000`, bss
`0x73000`, stack `0x10000` — **not** the capacity and not a hardware capture.
The capacity `0x05000000` is the `APPMEMALLOC` field of the `old3ds-exheader`
profile. The config page and the TLS page are **not** charged: the config page
is a read-only Shared page mapped by `MapSharedPages` (no `Reserve(Commit)`), and
the TLS page comes from `AllocateThreadLocalStorage` → `LinearAllocate` (no
`Reserve(Commit)`). The category is the exheader byte at offset `0x36F` (`raw`
`0` = Application); only the single name id `1` (Commit) with `count 1` is
answered — unknown ids, wrong counts, missing/wrong-kind/closed/pseudo handles
and an unseeded or over-capacity ledger all fail closed. `game_booted` /
`menu_running` / `original_resource_read` / `module_linked` / `drawing` remain
false. Recorded run:
`docs/evidence/runtime/code-boot-resource-commit/`.

### First ordinary Application heap COMMIT — SVC 0x01

`--memory-control application-commit` (default `none`) adds exactly the plain
COMMIT shape the original CPU reached: R0=operation **3**, R1=addr0,
R2=addr1=0, R3=nonzero 4 KiB-aligned size, R4=RW **3**. R0 at the SVC is
**not** the caller's C outptr. The whole aligned range must fit
`[0x08000000,0x10000000)` without ARM32 overflow and lie within a single
free VMA extent, with enough current Application Commit headroom. Unknown
bits, explicit region bits, LINEAR, FREE and other operations fail closed.
The opt-in requires the accepted resource-commit profile and the unique
exheader MISC descriptor naming APPLICATION: raw `0xFF000101` at `0x394`,
`type=word>>20`, `(type&0xFF8)==0xFF0`, `flags=word&0xFFFF`,
`region=(flags>>8)&0xF=1`. This is a different enum/source from category byte
`0x36F` (Application **0**), not an assumed region or running firmware.

The small `memory_3ds.py` helper owns the pure checks/descriptor parse and
VMA rebuild. `memory_boot.py` executes the verified transaction: actual
Unicorn RW map, kernel allocation-time zero fill and full readback, rebuilt
Private5 VMA cross-checked against `Uc.mem_regions()`, then a runtime ledger
charge (never reseeding). Only success returns R0=0/R1=allocated address and
resumes the original wrapper. Failures roll back only the new owned mapping
and restore the previous model; failed backend rollback is a terminal explicit
engine mismatch, never a successful allocation. No unmapped fault is serviced
by auto-mapping. Query/close ledger snapshots remain frozen after new charges.

Recorded run `docs/evidence/runtime/code-boot-heap-commit/`: **352,778**
observations, exit 0. The original request at `0x127F54` allocated exactly
`[0x08000000,0x08818000)` (size `0x818000`), RW3/Private5, engine-match true.
Commit rose from the actual mapped image/BSS/stack total `0xCE8000` to
`0x1500000`; capacity remained `0x5000000`. TLS and Config Shared are still
excluded. Zero provenance is the allocation-time snapshot, **not** a claim
about guest-written run-end heap contents.

The ORIGINAL `str r1,[r2]` at `0x127F5C` (`001082e5`) stored `0x08000000`
through saved `[SP]` outptr `0xFFFFFE8`; the ORIGINAL `str r4,[r5,#8]` at
`0x127CB8` (`084085e5`) stored `0x818000` into cache `0xD3F570`. Neither
output was host-filled. The guest then reached a **second** SVC1 at the same
`0x127F54`, bytes `010000ef`, now R0=`0x10003` (LINEAR), R1=R2=0,
R3=`0x3B00000`, R4=3, SP=`0xFFFFFD8`, LR=`0x127E1C`,
CPSR=`0x600000D0`: `memory_control_failclosed` / `linear_operation`, no
second map or charge. Full registers and trace are preserved in the report.

332 focused tests (269 prior + 63 memory), ruff and CLI pyright passed;
initial takeover failures and final validation logs are preserved alongside
the report. This is the first **host Unicorn guest heap**, not PSV execution
or game/menu/resource boot; all five existing success claims remain false.

### Automatic LINEAR Application COMMIT — shared guest-physical ownership

`--memory-control application-linear` is a separate opt-in. It retains plain
op3 and adds only exact `op=0x10003, addr0=addr1=0, RW3`, nonzero page size.
`none` still stops at the first SVC1; `application-commit` still refuses LINEAR.
Specified-target LINEAR, other flags/operations, FREE/MAP/PROTECT and GPU
remain unsupported. No fault-triggered auto-mapping is added.

`physical_3ds.py` seeds an Application-only guest-physical interval pool at
setup from the actual successful UC mappings, not from a later Commit total.
Azahar `process.cpp:224-248` loader order is text, rodata, **one Data+BSS
allocation**, then stack. `memory.cpp:193-219` ordinary HeapAllocate consumes
high intervals; `:235-250` automatic LinearAllocate chooses the lowest single
sufficient continuous interval. Ordinary runtime allocations consume the
same pool. Unknown mapping/ledger history is refused; fragmented ordinary
backing is explicitly unsupported rather than falsely reported contiguous.
A quota remainder or VA gap is never accepted as physical-continuity proof.

Application is memory-region enum1, at FCRAM offset0 (`memory.cpp:44-54`),
not resource category0. Its capacity comes from the explicit Old3DS profile
and real exheader row. Config Shared does not reserve App; TLS comes from
BASE. System/Base pools are not simulated. Each physical owner/sub-range
binds directly to the actual UC VA storage; Data/BSS retain increasing
physical sub-bindings. An optional physical read view translates into those
same bytes, not an independently mutable shadow copy. Binding ranges and
permissions are checked against `Uc.mem_regions()`. Contiguity means only
**guest-physical reference-policy contiguity**, not host/PSV physical/DMA or a
Nintendo capture; physical alias/GPU access is unsupported.

Physical candidates are immutable copy-plans. Budget, continuity, resolved VA
free extent, actual map, allocation-time zero verification, VMA/engine
cross-check and ledger charge precede physical publication and R0/R1 success.
Failure restores prior ownership/model/ledger and unmaps only this transaction's
fresh pages; backend rollback failure is terminal and explicitly mismatched.
Historical resource/ordinary/pool snapshots remain frozen.

Recorded run `docs/evidence/runtime/code-boot-linear-commit/`: **1,908,544**
observations within unchanged 2,000,000 budget, exit0 at the next real SVC.
The actual high-end replay derives offsets text `[451A000,5000000)`, rodata
`[43DC000,451A000)`, Data+BSS `[4328000,43DC000)` (one B4000 allocation),
stack `[4318000,4328000)`, ordinary heap `[3B00000,4318000)`. The remaining
physical free interval `[0,3B00000)` covers the second request. Low-first-fit
returns **offset0**, a valid success. The exheader minimum kernel22E selects
linear area30000000; `process.cpp:382-421` resolves `area+offset` to
VA `[30000000,33B00000)`, model PA `[20000000,23B00000)`, size3B00000
(59 MiB), RW3/Continuous7. Whole-range zero verification is at allocation
before guest resume, not a run-end-zero claim. Commit/physical used rise
`CE8000 → 1500000 → 5000000` (capacity5000000); the physical free list is empty.

At SVC1 `127F54/010000ef`, R0=10003,R1=R2=0,R3=3B00000,R4=3,
SP=FFFFFD8,LR=127E1C,CPSR=600000D0. The ORIGINAL wrapper `127F5C/001082e5`
stored30000000 at reused scratchFFFFFE8; the ORIGINAL conditional latch
`127E34/00108505` stored30000000 at D3F568 and `127E38/044085e5`
stored3B00000 at D3F56C after the wrapper restored caller R4. The live old
fields were `[0,0,818000]`, not assumed image zeros; final fields are
`[30000000,3B00000,818000]`, preserving ordinary cacheD3F570. Invocation-scoped
store observations distinguish ordinary scratch8000000 from later30000000;
the much later run-end scratch0 is not allocation proof.

The next unimplemented dependency is **GetSystemTick**, source label only
(Azahar `svc.cpp:2281,1660-1663`), SVC28 at `9D884C`, bytes280000ef.
Stop regs: R0=R1=R2=0,R3=C84E6C,R4=0,R5=DAE180,R6..R12=0,
SP=FFFFFC0,LR=2E6040,CPSR=600000D0. No tick return or clock policy was supplied.
346 focused tests (accepted332 +14), ruff and CLI pyright passed; full logs,
manual validation script, ownership/binding snapshots and original-store
raw bytes are in the new evidence directory. No game/menu/resource/module/
drawing success, PSV DMA, FPS or real-hardware claim is made.

### SVC28 GetSystemTick — explicit host-monotonic clock and scoped watches

`--system-clock host-monotonic` adds only SVC28; default `none` retains the
accepted stop. ABI: **no inputs, Result or outptr**, raw u64 low R0/high R1,
all other registers/CPSR preserved, resume the next original instruction.
No guest-memory write, handle or AppCommit change. The fixed268111856Hz rate
is libctru `os.h` SYSCLOCK_SOC(16756991)*2*4*2, documented for CTR/SVC ticks,
not the rejected268123480 candidate or New3DS804MHz. ABI is libctru
`svc.s:288-291` / `svc.h:1149`; source-file SHA256s are recorded in the new
clock report. Azahar virtual-cycle timing is not transplanted.

`clock_3ds.py` samples real `time.monotonic_ns()`. Guest epoch zero is the host
sample at kernel-clock construction, **not** captured3DS power-on time.
`ticks=(sample_ns-epoch_ns)*268111856//1000000000` uses integer arithmetic.
Equal times may produce equal ticks; source regression/invalid samples/
provider failure/u64 overflow fail closed, without clamping or fabricated +1.
Samples and native call records are bounded to first16 plus last clock sample,
with separate total counts. This host policy is not cycle-accurate; hardware
sleep/suspend/per-core behaviour and absolute3DS uptime remain unknown.

`watch_boot.py` fixes the former unbounded/false-positive observation path:
exact actual UC address/PC/size/value and verified instruction bytes are
required to confirm a wrapper/caller. Known suffixes give relative PCs;
caller witnesses use executed call events and matching instruction bytes,
not stale LR or invented unwinding. Watches retire on completion, leaving the
verified window, superseding call, 512-instruction lifetime, skipped operation
or run end. Unknown callers remain bounded generic observations, never
confirmed merely by a later same-value stack store. Per-watch sample cap4,
with counters and closed reasons; new same-scratch calls preserve independent
old evidence. Commit/IPC reads are scoped as well as stores. Config watches
wait for their first generic known-field native read and retire after it;
the known/unknown mask continues guarding every access. Guest behaviour,
permissions, physical ownership and earlier HLE services remain unchanged.

Recorded `docs/evidence/runtime/code-boot-system-tick/`: initial2M execution
answered the tick and constructor but exhausted budget in native traversal.
The R0=R2 “self-link” suspicion was **withdrawn**: the prior MOVNE can produce
that equality, and D6B164's last write was D6B17C, not itself. The first narrow
diagnostic was inconclusive and is preserved as superseded. A supervisor-
approved read-only episode probe, resetting seen on each FDA0..FDAC exit or
next=0 and capped4096 nodes/first-last8 samples, observed **2287 terminating
episodes**, maximum286 loads, no cycle/capacity hit or load/memory mismatch.
A finite3M budget naturally reached the next service at **2097864** observations,
exit0. No node, clock, instruction, initialization sequence or timing progress
was patched. This is not evidence of a guest-program bug.

Actual first clock sample: epoch_ns253359849219518,
sample_ns253426154527252, elapsed_ns66305307734, ticks17777239119,
R0=`239B244F`, R1=4. Inline constructor9D8814 contains SVC28@9D884C;
LR2E6040 is stale and not its caller. The CPU executed unchanged magic
arithmetic and stored `DAE19C=0` at `9D890C/1c0085e5`, then
`DAE198=66305` at `9D8914/181085e5`. Units are **unknown**, not called
milliseconds/seconds; the host did not compute or write these fields.

Both prior heaps, cache/pool fields, current AppCommit/physical used5000000,
engine matches and frozen CE8000 resource snapshots remain intact. All37
watches retired (0active), max1 sample each under cap4; the final report is
**355288B**, down from prior26047188B without dropping the true first accesses.
362 focused tests (accepted346 +16), ruff and CLI pyright passed; complete
logs, source/sample/split records, native stores and reproducible diagnostic/
validation scripts are in the new directory. Earlier13 evidence dirs unchanged.

Next actual boundary: **SVC27/DuplicateHandle** (Azahar svc.cpp:2280 label
only, unimplemented) at `13157C`, file_off202108, bytes270000ef, ARM.
R0=FFFFFE0,R1=FFFF8000,R2=100000,R3=D298C0,R4=D3F57C,R5..R12=0,
SP=FFFFFDC,LR=B137E8,CPSR=200000D0. No additional SVC/sleep/wait/GPU/UI or
shared-time bytes were implemented; all game/menu/resource/module/drawing
claims remain false.

### SVC27 DuplicateHandle — typed references to the existing current thread

`--handle-ops current-thread-duplicate` (default `none`) adds only this
current-thread subset. It requires an active HandleTable and kernel-TLS
context; no lazy ThreadState/TID/TLS creation. Kernel input is **R1 source
only**; R0 at the trap is the C ABI outptr residue, observed but not validated
as a kernel pointer. Return R0=Result0/R1=new opaque u32 handle, resume the
original wrapper. No HLE guest-memory write: Azahar's C++ out_handle is
host-local before marshalling, not another write through the guest pointer.
Sources: libctru svc.s:280-286/svc.h svcDuplicateHandle; Azahar
handle_table.cpp:58-86 Duplicate=GetGeneric+Create.

A new typed ThreadRef entry holds the **same current ThreadState instance**.
Both FFFF8000 and a known open same-backing ThreadRef alias are valid sources;
missing/unknown/closed/wrong-kind/process-pseudo/foreign-state sources fail
closed without guessed Results or handle creation. Capacity failure leaves
the namespace/reference graph unchanged. This host's monotonic opaque u32
namespace is retained, not Citra generation bits. GetThreadId can resolve such
aliases only within existing current-id/new handle-policy gates. CloseHandle
under the new policy drops only an owned ThreadRef entry's strong reference;
the kernel owner and other aliases survive, and the pseudo thread remains
queryable after the last guest alias closes. Existing ResourceLimitQuery close
behaviour is retained; Process/Arbiter/Session duplication/close is not
implemented. Counts are host guest-handle references, not retail refcounts.

Recorded `docs/evidence/runtime/code-boot-duplicate-thread/`: SVC27@13157C,
bytes270000ef, R1=FFFF8000 resolved to existing ThreadState id1/TLS1FF82000;
new typed handle **4** after h1 Arbiter/h2 Session/h3 closed ResourceQuery.
The existing kernel owner remains strong; guest ThreadRefs go0→1, next handle5.
No TID/TLS/scheduler or AppCommit allocation occurred.

The ORIGINAL `131584/001082e5` STR wrote4 at FFFFFE0; the ORIGINAL caller
`B137FC/000084e5` STR wrote4 at D3F57C after consuming its own stack output.
Both actual UC PC/rawbytes/value events and following-instruction readbacks
are frozen, using bounded per-call verified watches, not stale-LR unwinding
or a whole-program uniqueness claim. D3F57C remains4 at end; the later reused
scratch FFFFFE0 holds D23F1C and is not mistaken for original output evidence.

Shared before/after snapshots match: same id1/one allocator issue, TLS bytes
and known masks, FP state, VMA digest, AppCommit/physical used5000000, and
clock call count1. The original CPU later calls the already-supported clock
twice more (final3), not as a duplication side effect. Both heaps, physical
bindings, pool/cache fields and frozen CE8000 Resource snapshots remain valid.
All39 watches retired, cap4/max1 sample. Actual close/alias lifecycle is unit-
tested; original run leaves handle4 open and does not claim a native close.

**373 tests** (accepted362 +11), ruff and CLI pyright passed. Actual original
execution naturally stopped at **2449194/3000000 observations, exit0**:
SVC13@13154C, file_off202060, bytes130000ef, ARM. Local Azahar svc.cpp:2260
identifies CreateMutex as a dependency label only; no mutex API was added.
Regs: R0=FFFFFD8,R1=0,R2=100000,R3=A0D0920,R4=DD6EA0,R5=D23F1C,
R6..R11=0,R12=6C078965,SP=FFFFFD4,LR=82FFD4,CPSR=600000D0.
New report382077B/trace73889B, complete validation/logs and reproduction are
in the new evidence directory; old14 directories/input/global configuration
unchanged. This is only a host original boot prefix: all five game/menu/
resource/module/drawing claims remain false, not PSV or retail execution.

## SVC13 CreateMutex — explicit unlocked-only typed objects

`--sync-objects mutex-create-unlocked` (default `none`) advances the original
prefix through **CreateMutex(initial_locked=0)**, requiring the existing handle
table, current kernel-TLS ThreadState, exheader process and explicit Application
ResourceLimit backing (real category byte36F=0). SVC input is **R1 only**; R0
at the trap is C outptr residue. HLE returns R0=Result0/R1=actual opaque u32
handle and advances PC; it never writes the guest outptr/parent field. Locked1,
noncanonical/missing R1 refuse without coercion, guessed Result or allocation.
Old profiles without the new flag still stop at13.

Sources re-fetched individually because inherited /tmp source trees were gone:
`/tmp/mutex-sources/{svc.cpp:1378-1392,mutex.cpp:33-50,57-69,91-99,
resource_limit.cpp:54-76,174-187,resource_limit.h:24-29,svc.s:142-148,svc.h:988}`.
Exact URLs/hashes are in the new evidence `source-provenance.json`. Application
Mutex enum4/max0x20 is a separate live-object count, not Commit bytes. The
reference Reserve-overflow-always-true bug is not copied. Initial true creates
an owner-held strong mutex reference in thread.held_mutexes; last guest close
therefore cannot generally destroy a locked mutex. This stage explicitly
supports only unlocked objects, never silently false for true.

`tools/mhxx/mutex_3ds.py` provides typed MutexBacking/MutexRef and an independent
Application registry. Backing identity is distinct from handle/TID, creator1,
ownerNone, recursion0, waiters[] (waiting unsupported), priority unknown.
Counts track backing objects, not handle slots. Capacity/full-handle/u32
namespace failures publish no object and leak no count/handle number.
CloseHandle23 drops only an owned unlocked MutexRef; last reference removes
that backing/count without touching ThreadState/TLS/aliases or AppCommit.
ThreadRef and ResourceLimitQuery closes retain their earlier semantics, and
Mutex close logging does not assume resource-ledger fields. Mutex duplication,
Wait/Release/recursive lock/priority inheritance/scheduling and any other new
SVC/IPC remain unsupported; SVC3A is still Commit-only.

Actual new evidence `docs/evidence/runtime/code-boot-create-mutex/`:
SVC13@13154C/raw130000ef at observation2449194, R0=FFFFFD8,R1=0,
R2=100000,R3=A0D0920,R4=DD6EA0,R5=D23F1C,R6..11=0,R12=6C078965,
SP=FFFFFD4,LR=82FFD4,CPSR=600000D0. Only R0=0/R1=observed handle5/PC131550
changed by HLE. Independent enum4/max32 count0→1. h1Arbiter/h2srv remain open,
h3ResourceQuery remains closed, h4 references the same current ThreadState,
h5 is the new unlocked Mutex. Handle5 is an observation, not an API constant.

Original **131554/001082e5 STR** wrote5 through saved outptr FFFFFD8;
original caller **82FFE4/002084e5 STR** wrote5 to DD6EA0 (=parentDD6E90+10).
The caller consumed its own stack output at82FFDC. Both actual UC PC/bytes/
address/size/value witnesses and next-instruction readbacks131558/82FFE8
match the returned handle. Executed82FFD0 BL131548 is in trace events; not
stale-LR inference or unrelated stack reuse. Both watches retired after one
verified sample, no HLE guest write. Final observation policy41 created/
41 retired/0 active, cap4/max1 sample; no generic evidence promoted to native.

Before/after shared snapshots match: existing TID1/one allocator issue,
TLS1FF82000 and bytes/known masks/FP setup record, VMA digest, AppCommit and
physical used5000000, clock call count3. Both real heaps remain ordinary
08000000+818000 and LINEAR30000000+3B00000; engine/physical/VMA bindings match,
historical CE8000 resource snapshots stay frozen. Original prefix did not
close the mutex; native close/seeded Commit preservation is fixture-tested.

**382 tests (accepted373+9)**, ruff and CLI pyright passed, all exit0. Final
original run **2449466/3000000 code-hook observations, exit0**, naturally stops
at **SVC32@12BD1C/file_off179484/raw320000ef**, ARM,
`srv_ipc_failclosed/unsupported_command`. Existing srv session handle2 receives
original initialized TLS1FF82080 header00020000: command2, normal0/translate0.
No reply/Result is invented; only the previously supported RegisterClient1
remains answered. Full next-stop registers:
R0=2,R1=1272F7,R2=100000,R3=0,R4=1FF82080,R5=FFFFFB0,R6..11=0,
R12=D85A00,SP=FFFFFA0,LR=12ABF8,PC=12BD1C,CPSR=600000D0.
No budget increase, next dependency implementation or cycle/loop guess.

New report416954B SHA256
`fe58f7370b3a482692e9e01f4397c9848a2ea3dda3d60964eb936d52ad98db4a`,
trace81848B SHA256
`31e43d3daf0e7335b329077cfa8e76a9478b8ce230f7a72006ef20657175d55c`.
New README has full flags, source rationale, hashes and residual limits;
`validate.py`/`validation.txt` prove stores/count/shared state/next IPC/false
claims. First CLI printer failure (new observer metadata key missing, exit1)
is preserved separately; corrected without guest writes, regression-tested
and only this new prefix rerun to exit0. Old15 evidence and inputs/global
config unchanged. Host compatibility, not retail kernel capture or PSV engine:
all five game/menu/resource/module/drawing claims remain false.

## srv command2 EnableNotification — explicit PM-launch-sm34 compatibility

`--srv-protocol app-notifications` explicitly selects `host-launch-sm34`,
retains exact RegisterClient1 and adds only exact command2 request20000
(normal0/translate0/span4). `none`/`register-client` retain their earlier stops;
cmd1 is session PID binding, **not** PM process registration. Runtime firmware
is unknown: minimum process kernel version22E is not a firmware detector.

Before guest thread allocation/CPU entry, this host kernel registers its
existing synthetic process PID16 with the REAL exheader ACL and creates one
ProcessData with a strongly service-owned semaphore. This is PM-launch
compatibility metadata, not executed PM/SM CPU or srv:pm IPC. ACL range250..360
contains32 standard+2 extended eight-byte slots,272Bmax; PM's zero-u64 sentinel
rule yields this package's **33 nonempty slots,264B**, slot33empty. Raw slots,
registered prefix and names are retained (first `$hioFIO/$hostio0/$hostio1`,
`cfg:u` at268). Full8B names need no NUL; no ASCII scanning or grant-all.

Sources/hashes: new `source-provenance.json`, with `/tmp/srv2/PM_launch.c:73-81`
registration before svcRun273/487; `L_srv_pm.c:48-52` size stripped by0x3C0F
mask and actualdesc>>14, so264 valid,0x110 is maxbytes NOT offset/exactsize;
`L_processes.c:25-46`, `L_processes.h:14-32`, `L_list.c:89-101` prove zeroed
ProcessData and semaphore0/max16. allocateNode(false) chooses insertion position,
not a zeroing flag. Pre9.3SM32 vs modernSM34 requires explicit host policy,
never a guessed runtime firmware. Luma ACL removal and PM FSREG grant-all patch
are deliberately excluded. No ACL-listed service is thereby implemented.

`L_notifications.c:50-66` finds ProcessData by bound PID, enables and returns
its EXISTING semaphore. Ordinary unregistered process/unbound or wrong PID/
foreign-wrong-kind-closed handle/nonexact header/unknown header refuse with
no reply/null-handle success; unknown section0 count gives no special fallback.
`L_srv.c:33-40`, `lct_srv.c:95-106`, `lct_ipc.h:43-59` establish reply words
**[20042,Result0,SharedHandleDesc0,new guestRef]**,16B; copy, not Move10.

Typed implementation: `tools/mhxx/notification_3ds.py`, `notification_boot.py`,
plus narrow kernel/Runner wiring. NotificationSemaphore backing remains
**count0/max16 unsignalled**, empty queue/indexes0/subscribed0, ownerrole SM
host backend/unknown numericPID. Token maximum16 is NOT App object quota8.
Kernel copy translation creates an opaque typed SemaphoreRef to that identical
launch-owned backing, not another object/App byte charge. Repeat enable creates
fresh guestrefs to same backing; CloseHandle23 drops only guestref while service
owner/count/other refs survive. Thread/mutex/resource close semantics unchanged.
No public semaphore SVC/dup/Wait/Release/Sleep/delivery/Subscribe/scheduler.

Preflight proves full16B within allocated TLS slot and real writable engine
mapping and handle capacity before commit. Allocation/write failures roll back
refs/handles/bytes/enabled state without deleting launch-owned ProcessData.
Only80..90 are kernel-known; no whole-TLS initialization. Request parser reads
only4B header, never stale CallingPid placeholder as input. Opaque undo bytes
are rollback storage only. SVC32 changes only R0=transport0/PC; serviceResult
and guest handle are read from TLS+4/+C by ORIGINAL CPU, not returned in R1.

Actual `docs/evidence/runtime/code-boot-srv-notification/`: command2 SVC32@
12BD1C/raw320000ef, sessionh2/boundPID16.16B reply at1FF82080 is
`42000200000000000000000006000000` (observed opaque guesthandle6, not constant).
Original **12BD28/0c0094e5 LDR** reads handle6 from1FF8208C; original
**12BD30/040094e5 LDR** consumes serviceResult0 from1FF82084, both confirmed
by next-instruction destination registers. Original **12BD2C/000085e5 STR**
writes6 toFFFFFB0; original caller **12AC04/001085a5 STRGE** writes6 toDBB00C,
with frozen readbacks at12BD30/12AC08. Executed12ABF4 BL12BD00 is in trace.
DBB00C came from the verified actual CPU store, not guessed ARM EA/LR unwind.
Host never writes caller output/global. Bounded policy45created/45retired/
0active, cap4/max1sample per watch.

Cmd1 historical first_completed_request at12ACBC remains8Breply/unknown+8
placeholder after THAT reply. Cmd2 scratch+8 is now known shared descriptor0,
NOT a PID write; union-known final scratch captures16/16. Guest-written105B
unchanged, kernel-known8→16B, union-known105→113B; no bytes after90 initialized.
Conserved-state checks all true: TID1/TLS1FF82000/one allocator issue/FP setup,
guest masks, ThreadRef graph, mutex/resource/physical-pool hashes, VMA/real
engine bindings, clockcalls3, AppCommit/physicalused5000000. Both ordinary
08000000+818000 and LINEAR30000000+3B00000 heaps remain. Historical CE8000
resource snapshots untouched; h1Arbiter/h2srv/h4ThreadRef/h5Mutex remainopen,
h3ResourceQuery closed; only newh6SemaphoreRef references service backing.

**390 tests (accepted382+8)**, ruff and CLI pyright all exit0. Final original
run **2449552/3000000 code-hook observations, exit0**, naturally stops at
**SVC08@12C23C/file_off180796/raw080000ef**, ARM, svc_unhandled. Pinned local
libctru `/tmp/mutex-sources/svc.s:68-77`, `svc.h:838` identifies CreateThread
as next dependency ONLY; runtime annotation remains unverified/blank. Fullregs:
R0=18,R1=12DF10,R2=DBB208,R3=DBB208,R4=FFFFFFFE,R5=5109D500,R6=0,
R7=DBB220,R8=FFFFFD0,R9=12BAC0,R10=FFFFFFFE,R11=0,R12=FFFFFB8,
SP=FFFFF78,LR=12C808,PC=12C23C,CPSR=800000D0. No newthread/TID/TLS,
GetServiceHandle, scheduling or next API is added; no budget/time advance.

Final report584119B SHA256
`29d985a22c69a430f668f37cae67cbd34fbe475dbb7ec72f1896bc84c900b52f`,
trace73166B SHA256
`d5edceaa9e5abf20c9fde61b93d6217ccdd88df75a701e5393edb17b852f5cee`.
README has full flags/source rationale/hashes/unknowns; validate.py passed.
First exit0 observation's report-only stale[1] command list and guest-only
run-end mask were corrected and regression-tested; only new prefix rerun,
firststdout retained. Prior16 evidence/input/global/other docs unchanged.
Counts include HLE/final blocked instruction, not fully native instructions;
all five game/menu/resource/module/drawing claims remain false, Host
compatibility prefix not PSV engine or retail PM/SM capture.

## SVC08 CreateThread — actual second context/TLS and strict core0 preemption

`--threading create-preempt-core0` is explicit/defaultoff. Requires real
exheader thread metadata, handles, kernel-TLS/VFP and Application backing.
Singlecore0, one secondary only, priority strictly higher than main; no
Wait/Signal/Exit9/Sleep/time slice/multicore/other new SVC. Same Unicorn,
no concurrent pthread emulation. Old full profile still stops on SVC08.

ABI: original12C230..250/libctru svc.s68..77 kernel inputs **R0priority,
R1entry,R2arg,R3stacktop,R4processor**, R5ignored. R0 is not C outptr.
Source `/tmp/mutex-sources/svc.cpp:1273-1331`, `/tmp/AZ_thread.cpp:377-442`,
`/tmp/AZ_kernel.h:220-235` proves Ready/defaultmake_ready, newFPSCR03C00000
and PrepareReschedule; SwitchContext loads full context plus TPIDRURO
(thread.cpp166-194). Priority24min/Threadmax32 are independently proven by
resource_limit.cpp174-186, not guessed from Commit-only query support.
Source paths/content SHA256 in new `source-provenance.json`.

Exheader20F=30hex → mainprio48;20E=34 bits0..1 ideal0/bits2..3 affinity1,
NOT byte204. Main CPSR800000D0 modebits10=USER, not SVC. Newprio18hex=24
strictly preempts main48. Thread resource enum2/currentmain1→2/max32 is separate
from implementation cap2, handles, App bytes, Mutex count and sem token count.
Child stacktopDBB208 equals opaque arg pointer; SVC carries **no stack size**,
so none is invented. Entry12DF10 RX/ARM; aligned stack pointer lies in already
counted RW BSS. No new heap/VMA/App charge even with App capacity alreadyfull.

`threading_3ds.py` ThreadManager strongly owns primaryThreadState1 and new2,
CPU contexts and per-slot masks. Typed h7ThreadRef points to the new instance,
not a cloned TID/mainref; actualopaqueh7 is not hardcoded. Dynamic currentpseudo
resolves2; ownedmainh4 resolves1. All owned aliases use actual identity; foreign
same-number states refuse. Close only drops guestref, not owner/context/TLS or
Thread count. Old ThreadRef/Mutex/Semaphore/resource close policies retained.
No SVC3A Thread query/default-zero resource array is fabricated.

`thread_boot.py` uses **deferred** transition: SVC hook only reads inputs,
validates and emu_stop(nonterminal). Outside active hook, actual context_save/
restore prepare parent stagedR0=0/R1handle/PCsvc+4 and independent child. Full
GPR/CPSR, ARM11 VFPv2 D0..15/FPSCR/FPEXC/FPSID, CPACR/TPIDRURO/TPIDRURW are
saved/reported; no unsupportedD31 write. Child reference resetarg/SP/PC/USERARM,
FPSCR03C00000; unspecified GPR/LR/Dregs zero, RW0/FPEXC.EN are explicit host
policy, not Nintendo capture or inherited main garbage. Backend prepare/save/
restore failure drops ref and leaves no TID/TLS/count leak; restoration is
verified or terminal context_rollback_failed/mismatch, never false rollback.

Same mappedTLS page: main slot0=1FF82000, child slot1=1FF82200. Process.cpp511-514
has rawZeroBlock, not proof of legal SDK defaults; child masksguest/kernel/known
all0 initially. Every allocated slot uses its own owner's mask in guest hooks
and host API reads; unallocated/unknown still failclosed. No page added/charged.

Actual **2449614/3000000 code-hook observations, exit0**, new evidence
`docs/evidence/runtime/code-boot-create-thread/`: SVC08@12C23C/raw080000ef at
2449552 creates thread2 and commits strictpreemption: mainReady/childRunning.
Child originalentry **12DF10/raw10402de9** observed2449553; nextPC12DF14 at
2449554 proves firstpushcompleted. Native MRC12C69C/12C6EC produce1FF82200;
nativeTLS STR samples16/owner include12C6A4/001080e5→1FF82200,value0. Finalchild
97 guest-known bytes, kernel0; primary105 guest/113known retained. Original
childVMSR12D664 changesFPSCR03C00000→03000000; taggedtid2, primary historytid1
kept separately. All trace/events carrytid; watchowner prevents cross-context
same-PC/value confusion, mainactivewatches close owner_descheduled honestly.
Budget remainder is shared across emu_start restarts, never reset to3M.

Main original wrapperSTR12C244 remains **NativeOutStorePending**; savedreturn
R0=0/R1actualh7/PC12C240, **ParentReturnStaged**, no gueststore performed.
Actual saved C-outptr **FFFFF88**, not earlypredictedFFFFF80:12C800 addsp8,
thenwrapperpush8 → svcSPFFFFF78+16. Observer reads actualsavedstackword,
never kernelR0 as pointer. Output remains00000000 before/end, watchowner1,
0captures/owner_descheduled; subsequent12C818 recordwrite also pending.
Parentcontextarchitecture SHA256477b53c3d065739c9e4a32ed46794c74b39abdcf86739e922fbfed975a6482d5,
actualUnicornctx SHA256c0dcb5e3585fc95203caa22df0d175b64fff5fb3827b8eef46ab83acb72f68a4
remain savedintact. Child finalctx is actually saved too, not an emptyRunning.

AppCommit/physicalused05000000/80MiB, ordinary08000000+818000 andLINEAR
30000000+3B00000, resource/physicalpool/VMA/mutexhashes andclockcalls3 conserved
byHLE; primaryTLSsha beforeaftercreation andatstop ec244548a03daf06d02b1df4b78537741c59343852264b33782ecefdfede2cd9.
Child native shared BSS/stack/TLS writes are legitimateeffects, not newcharge.
Historical CE8000resource snapshots retained; serviceowned semaphoreh6count0/
max16 unsignalled and Mutexh5unlocked remain; h1/h2/h4 live,h3queryclosed.
Setupconfigwatchesbindowner1 beforeguest entry, preservingold APPMEMALLOCread.
Final46watchescreated/retired,0active,cap4/max1capture; no genericoldproofpromoted.

Next true unknown: **child SVC24 WaitSynchronization@12BC1C/file_off179228,
raw240000ef**, ARM USER,svc_unhandled. R0h6 semaphorecount0, timeoutR2:R3 allFs;
no Wait/block/wake/result is invented. Fullregs R0=6,R1=DBB220,R2=FFFFFFFF,
R3=FFFFFFFF,R4=DBB208,R5=DBB000,R6..12=0,SP=DBB1F8,LR=12DF30,PC=12BC1C,
CPSR=60000010. Main remainsReady withsavedreturn; childRunning atrefusedtrap.
Wait24/25 source libctru svc.s262..277, not decimal18/19. No nextAPI added.

**497 tests(existing490+7)**, scopedruff and CLIpyright all exit0, oldnegatives
retained; CPU poison/restore, aliases/closealive, masks/unknownread, prio/core/
entry/SP/capacity rejection, backendfail/rollbackfail, budget andowner watches
covered. Fullunit includes existingleaf tests; no SDK/VPK/device run or old17
phaseevidence rerun. Newreport627565B SHA256
`878159ff83b7935b435059084497273849a9c504ca23fe08181d5a8205b87090`,
trace66829B SHA256`0f4555fea969f7ec891f29f7397079c180c52aba7b22ce19bf2aa407a19c7962`.
README has commands/source/rationale/unknowns; validate.py passed. Initial new
observation exposed onlysetupownerNone reportingloss; firststdoutretained,
fixedandreran newprefix only. Countsincludefinalblocked/HLE, notfullynative.
Allfivegame/menu/resource/module/drawing false; hostbootprefix not PSVengine.
Independentrecomp leaf remainsVita3KReportValidated/PhysicalDevicePending,
notphysicalPSV evidence; noPoC/probe/gamebytes/oldaccepted evidence modified.

## SVC24 notification-infinite — true child block and native primary return

`--thread-waits notification-infinite` is explicit/defaultnone, requires
app-notifications + create-preempt-core0. Only typed own-process SM notification
semaphorecount0/max16, currentRunning secondary and s64timeout-1 are supported,
with exactly one knownReady primary/real savedctx. Other kinds/foreign/closed/
signalled backing, timeout0/timed, noReady/missingctx, duplicate and other waits
failclosed without Result or queue/context publication. DefaultoldCreateThread
profile still stopsSvc24/childRunning. No WaitN25/Signal/Acquire/Exit9/Sleep/
notification/timer/multicore/timeslice/FS/GPU or nextservice is added.

Sources/hashes in new `code-boot-notification-wait/source-provenance.json`:
`svc.s262-277`, `svc.cpp802-831` inputsR0handle/R2:R3timeout, R1paddingignored,
resultR0only/nooutptr. Wait0 wouldTimeout; -1 Thread.cpp310-313 schedules no
timer. Wait path holds strongobjects/threadwaiter, setsWaitSynchAny, then
PrepareReschedule; waiting thread is not requeuedReady (thread.cpp168-171,
Readychoice201-230). Singlefile `/tmp/AZ_semaphore.cpp:42-50`, URL
https://cdn.jsdelivr.net/gh/azahar-emu/azahar@master/src/core/hle/kernel/semaphore.cpp
proves ShouldWait<=0, Acquire decrements only>0. No class inference fromMutex.
Blocked referenceResultTimeout is only internalplaceholder; wake setsctx.R0
(thread.cpp535-537). This host does not return it or Success to blockedchild.

`thread_wait_3ds.py` WaitState holds actual ThreadState2/backing strongrefs,
originalhandle6/timeout-1/trap/deferredreturn. Manager's actualbacking→waiter2
relation is identitychecked, no extra guesthandle/Appref/object/count. Closing
guestref cannot destroy service/wait-owned backing. Sem remains0, noAcquire,
notificationqueue empty, no clockprovider sample/timejump, Thread2/max32/implcap2.

Explicit hostcompatibility PC policy (not Nintendo capture): childctx retains
trapPC12BC1C/originalR0input6/allregs; separate deferredresumePC12BC20 and
result_not_ready. Futurewake alone could setResult/PC; no wakepath here.
SVC hook stops emu nonterminal; outsidehook `thread_wait_boot.py` saves real
fullchildcontext, verifiesactualprimary restore GP/CPSR/D0..15/FPSCR/FPEXC/
CP15 inclTPIDRURO1FF82000, then atomically publishes childWaitSynchAny and
mainRunning/current1. Backend failure restoreschildwithoutpublishing wait;
failed/unconfirmed recovery explicitly context_rollback_failed/mismatch,
not a fake rollback. Same synchronousUnicorn, global3M budget across restarts.

Actual SVC24 atobs2449614/raw240000ef blockschild2 withR0=6,R1=DBB220,
R2=R3=FFFFFFFF,R4=DBB208,R5=DBB000,R6..12=0,SP=DBB1F8,LR=12DF30,
PC=12BC1C,CPSR=60000010. FPSCR03000000/FPEXC40000000/TPIDRURO1FF82200,
D0..15all0 preserved. Full4340B blockedctx SHA256
`460e1ece2b8c45e806e5f1cdabb4049089ad332689394bc43f9807a44df78efc`
remainsunchanged. ChildTLS97guest/0kernel masks remain, opaque512B TLS hash
block/end both`c592df81096f9f3212fdd361f066c0f5c3cf9d0ff654da3eee9dea3298190e32`;
hash is diagnostic only, never licenses unknown bytes. Nochild12BC20/28 execution.

Main restores actualCreateThread return R0=0/R1actualh7/PC12C240, SPFFFFF78,
CPSR800000D0, oldfullVFP includingnonzeroD4..D7/FPSCR23000010 andTPS1FF82000.
This is not WaitSuccess/wakingchild. ORIGINAL **12C244/001082e5** writes7
at**FFFFF88**, frozenreadback7 at12C248; ORIGINAL **12C818/000084e5** writes7
at**DBB010**, frozenreadback7 at12C81C. Nativecaller loadedwrapperoutputfirst.
Actualhandle7notfixedconstant, callerEA observedCPUOnly, not savedkernelR4=-2
orrawLRguess. Savedexecuted12C804 BL12C230 witness andboundedparent callcache
verifycallerbytes. Newindependentowner1 resume watchesconfirm actualCPU writes,
HLEwrites=false; historicalcreation owner_descheduled/pending/captures[] stay
frozen. Transitionevent explicitly executingtid2/currentafter1, notwrongoldpcowner.
Final48watchescreated/retired,0active,cap4/max1sample. No unlimitedcapture.

Creationreturnctx remains an immutablearchive withstagedarchSHA
477b53c3d065739c9e4a32ed46794c74b39abdcf86739e922fbfed975a6482d5;
manager.contexts1 is legitimately updated afterrealmainexecution, not falsely
required to equal oldreturnhash forever. LiveprimaryTLS117/117 afternewguest
request differs fromhistorical105/113; sharedTLS/stack/BSS changes are normal
nativeeffects. App/physical05000000/80MiB, heaps08000000+818000 and30000000+
3B00000, VMA/resource/physicalpool/Mutex hashes conserved bywaitHLE; clockcalls3,
historicalCE8000resource snapshots stayfrozen. Semcount0/max16/guestrefs1 and
Threadcount2 unchanged, no waitallocationcharge or fake notification.

Exclusive boundary: AZ_thread.cpp158 ClearExclusiveState cannot be assumed
for savedUcCtx. No provenbackendclearAPI used, no guestpatch/injectedCLREX or
privatectxbit editing. Eachload/recovery marksmonitorunknown. Onlyunconditional
ARMwordLDREX + actualUCread + nextinstructioncompletion, or completedCLREX,
permitsnativeSTREX; STREX consumes permission. Conditionalexclusive, even EQfalse
LDREX, Thumb/unsupportedwidth andbareSTREX failclosed; fault never grantspermission.
Actualmainpath has4 completed unconditionalLDREXread witnesses in generation2,
then nativeSTREX; backend_monitor_clear_verified remainsfalse. This is a narrow
transitionguard, not fullatomics/HLEcomputedstatus. Tests coverfalsecondition,
fault/unknown andnativeLDREX/CLREX cases; no fakeARM arithmetic/EA calculation.

Next genuineunknown: **srv cmd5 GetServiceHandle**, SVC32@12E54C/file_off189772,
raw320000ef, main1, srv_ipc_failclosed/unsupported_command, no reply. Header50100
normal4/translate0; words[3A545041,66630041,5,0], length5 selectsAPT:A. Unused
bytes afterlength are preservedraw, not scanned into a guessedname. Source
L_srv.c63-74 is dependencylabelonly, no service lookup/ACLgrant/newhandle.
Fullstopregs R0=2,R1=D141B5,R2=3A545041,R3=66630041,R4=1FF82080,R5=D403A4,
R6=5,R7..11=0,R12=1,SP=FFFFF98,LR=12E540,PC=12E54C,CPSR=800000D0.

Newevidence `docs/evidence/runtime/code-boot-notification-wait/`: **2449867/
3000000 code-hook observations, exit0**, not fullynativecompletedcounts.
**504 tests(old497+7)**, scopedruntime/newruff andCLIpyright exit0; sourceproof,
commands/logs/validator/fullctx/store/ledger evidence inREADME. Report659826B
SHA256`342badfd24b5eadb46eb8d4a3584d3b122e242ee0cb3ac1ba7e379382f41f914`,
trace90131B SHA256`75f876728462d283ce7981c83b58eaffcf9b535ba24438050cf7ab8d32045d04`.
Onlynewprefix rerun afterobserver-onlychildTLS hash addition; firststdoutkept.
No old18phase/acceptedPoCevidence change, no SDK/VPK/device run; all5game/menu/
resource/module/drawing false. Leaf remainsVita3KReportValidated/
PhysicalDevicePending (userVita3K3.74, notphysicalPSV). SourcePCtiming/monitor
API/generalwake/clockcycleaccuracy remainunknown. Stop here, no nextAPI.

## Opt-in SM GetServiceHandle(APT:A) / MOVE-only service acquisition

`--service-handles apt-a` requires app-notifications and reuses its existing
ordinary-PID16 ProcessData/exheader ACL/semaphore. Default `none` retains the
old cmd5 stop. Only exact50100/four known normal words/no translations, valid
1..8 name bytes and flags0 are accepted. ACL match uses first-n bytes plus
**storedName[n]==0** (unless n8), not request[n] termination or raw8 memcmp.
Actual raw8 `4150543a41006366`, n5 selects APT:A; trailing bytes' origin unknown.
Real slot9@298 authorizes APT:A. No section0 privilege shortcut or grant-all.

An explicit startup SM registry (not public ConnectToPort names) owns only
APT:A, cap2. The shared namespace allocates an actual ClientSession with linked
ServerSession, strongly owned/handoff-once by the backend, pending[]. Typed
OutgoingMove consumes the sender reference once; no SM numeric PID/handle alias.
Reply `[50042,0,10,newHandle]` is exactly16B MOVE, distinct from shared desc0.
Only current-owned RW16 TLS is written; readback/verified opaque rollback,
namespace/peer/capacity cleanup precede publication. Restore uncertainty is
terminal `service_reply_rollback_failed`. Close23 releases this app client and
peer/capacity, preserving registration. No general duplication/replay support.

New evidence `docs/runtime/code-boot-apt-service/`: **2449928/3000000** observations,
exit0; **510 tests**, scoped ruff and CLI pyright0, validator0. Original 12E558 LDR
obtains observed h8; **12E55C STR writes8 to D403A4**, 12E560 readback; 12E564 POP
returns to original Thumb2E49D4. Frozen reply is distinct from reused final TLS.
Real next boundary is **APT:A cmd1 GetLockHandle at SVC32 PC2E3F38**, header10040,
normal[0], no reply. Route is actual peer/backend identity, APT commands empty,
not srv RegisterClient. Child2 wait/context/TLS97, sem0/max16, clock3, Thread2,
Mutex1 and AppCommit/physical80MiB unchanged. No APT lock/init/notify/other service
or SVC implementation. All game/menu/resource/module/drawing claims remain false;
Host Unicorn only, independent leaf PhysicalDevicePending. Stop here.

## Opt-in APT GetLockHandle attr0 / startup service mutex / COPY24B

`--apt-lock get-lock-attr0` requires service-handles apt-a; default none retains
old APT1 noReply. Only header10040/normal1 attr0/trans0, current-owned real APT
peer/process/TLS accepted; unbound srv-PID FFFFFFFF on APT is legal. Backend
startup before guest creates one service-owned unlocked `APT_U:Lock`, independent
of App MutexRegistry/count32 and App bytes. Service strong source is retained;
new typed ServiceMutexRef aliases COPY the same backing, not MOVE. Closing alias
(last guest0) or APT session does not destroy this backend member. No Acquire.

Exact24B frozen reply `[100C2,0,0,0,0(COPY),newHandle]`, normal3/translate2. Attr0
echo and state0 are explicit reference compatibility; state0 is not captured
Nintendo power state or a fake initialized Applet table. Dedicated opaque24 undo,
all24 readback/verified restore, atomic alias/refcount cleanup on copy failure;
unconfirmed recovery terminal reply_rollback_failed. Only successful24B are
kernel-known; old PID8/shared16/MOVE16 histories retain their roles. R0 transport0
is distinct from TLS serviceResult; no caller outptr is written by HLE.

New canonical evidence `docs/evidence/runtime/code-boot-apt-lock/`: **2450038/3M**,
exit0; **518 tests**, scoped ruff/CLI pyright0, validator0. Executed call100492
witness, verified mixed ARM/Thumb path, owner1 bounded single-capture four reads
(including Thumb helper2E3F44) and three original STRs: 1004A0→FFFFFD8=0,
1004A6→FFFFFD4=0,1004AE→FFFFFD0=observedh9; next-instruction readbacks all match.
Native CloseHandle23@2E3D98 then closes APTh8/peer, active1→0; registration/service
lock/ref9 stay live. Next real unsupported **WaitSynchronization1 SVC24@2E4C78**,
raw240000ef/fileoff1985656, R0=h9/R2:R3=-1. Existing notification-only guard stops
without owner/result/waiter/timer mutation. No MutexWait/Acquire/Release or other
APT commands implemented. Child2ctx/TLS97/sem0, clock3, AppMutex1/Thread2 and
AppCommit/physical80MiB unchanged. First reporting-error observation preserved;
accepted docs/runtime/code-boot-apt-service/ history stays unmoved/read-only.
All game/menu/resource/module/drawing false; physical-device leaf remains pending.

## First service-mutex Acquire (not general MutexWait)

`--mutex-waits apt-unlocked` requires existing APT lock/service plus real
ThreadManager; none preserves old SVC24 stop. Handle R0 is resolved to the exact
current-process ServiceMutexRef/backing; only ownerNone/recursion0/empty held-set,
owned Running primary/nativeARM4/timeoutR2:R3=-1 and known no-other-Ready schedule
are accepted. R1 is padding. Notification sem6 blocking path is unchanged.

First Acquire establishes actual strong backing.holding_owner=ThreadState1 and
thread.held_mutexes contains that same backing, recursion1 and priority from
current48. UpdatePriority min(nominal48,held48)=48; PrepareReschedule requested,
child2 WaitSynchAny not Ready -> retain main1, no context switch. Serialization
uses cycle-safe owner/object keys; no fake numeric owner, guestref or App charge.
Close held guest alias drops ref only (lastguest0 does not unlock/destroy);
Release/Exit strong-cycle removal not implemented.

Return transaction prevalidates/prepares graph, stages R0=0/PCsvc+4 and reads back
all explicit GP/CPSR/VFP/CP15 before publishing ownership. Failure restores only
R0/PC and verifies full architecture, never arbitrary active-hook context_restore;
unconfirmed recovery terminal mutex_return_rollback_failed/backend_mismatch.
No new handle, TLS/buffer write/mark, wait/queue/timer/wake or monitor/context load.

New evidence `docs/evidence/runtime/code-boot-apt-mutex-acquire/`: **2450218/3M**,
one new original run/exit0, **526 tests**, scoped ruff/CLI pyright/validator0.
Executed Thumb call100DD6/e3f150ef -> ARM BX2E4C7C/1eff2fe1 -> Thumb POP100DDA/10bd
-> caller100C86 preservesR0=0; bounded owner1 samples, not rawLR inference.
Already-supported SM naturally reopens APTh10; next unknown **SVC32@2E3F38,
APT:A cmd2/header20080/normal[300,0]/noReply**; no Init/Release added.
GetLock/COPY frozen ownerNone history stays distinct from live owner1/recursion1.
Child full4340B context is stable within this Acquire (hash98360c...), explicit
architecture equals prior acceptedrun5a1f..., TLS c592.../97B stable. Prior opaque
hash460e... differs before Acquire; private-byte cause unknown, not patched or
claimed cross-run identical. AppMutex1/Thread2/80MiB/clock3 and existing waits
conserved; exclusive generation2→2/no reset. All game/menu/resources/module/drawing
false; independent PhysicalDevicePending unchanged. Stop at cmd2.
