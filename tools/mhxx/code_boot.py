"""Host Unicorn boot trace of the original MHXX (3DS) `.code` image.

Loads the real decrypted `.code` with its exheader layout (cross-validated
against the module's static.crs CRO0 table), maps guest segments page-granular
(text RX, rodata R, data RW, BSS RW, host-provided stack RW) into a Unicorn
ARM VM, and executes from the real entry point.

Fail-closed boundaries, each of which stops the run and records the scene:
  - an unknown SVC (in the default modes no service is implemented and the
    first SVC is the stop; --kernel minimal-arbiter adds ONLY SVC 0x21,
    --kernel minimal-memory-query adds SVC 0x02, and --kernel
    minimal-process-info adds SVC 0x2B GetProcessInfo for this process'
    pseudo-handle with type 20),
  - a CP15/TLS coprocessor access (mcr/mrc/mcrr/mrrc); the one exception is
    the original TPIDRURO read when --thread-context kernel-tls is opted in,
    which the CPU executes natively against a kernel-programmed CP15 base,
  - a real Unicorn memory fault (unmapped or permission, read/write/fetch),
    reported by the engine's own UC_HOOK_MEM_INVALID hook -- not by a hand-
    rolled address estimator,
  - a TLS access the guest kernel never licensed (uninitialized byte read, or
    another slot of the page) when --thread-context kernel-tls is opted in,
  - an invalid/undecodable instruction,
  - the explicit instruction budget.

Default run (no flags) is still the pure baseline: no services, no TLS, no
fake handles, no auto-mapping of unmapped memory. The kernel/thread context is
explicitly opt-in (see --kernel / --thread-context).

The initial register/stack state is a documented host-synthesized ARM USER
launch environment. With --process-context ctr-exheader (opt-in) the stack is
instead the canonical [HEAP_VADDR_END - exheader.stack_size, HEAP_VADDR_END)
placement of the reference kernel, and the old host stack is not mapped. Either
way the report records the values the engine actually has after setup and at
the first executed instruction, read back from the VM rather than copied from
the constants, and neither profile is a real-hardware capture.

Trace output is bounded by design: a last-instruction ring and a bounded
control-flow event list. The BSS write hook reports what the guest actually
stored (count, range, zero-ness, byte coverage) so loader-zeroed BSS can
never be claimed as guest-written BSS.

Exit codes (documented in docs/formats/code-boot.md):
  0 = expected platform stop (a fail-closed boundary was reached and recorded)
  3 = stopped_budget (instruction budget exhausted before any platform stop)
  2 = tool/loader error (bad inputs, layout mismatch, unicorn error)

This is a boot trace, not an emulator: reaching the first platform dependency
is the finite completion of this task, never game_booted / menu_running.
"""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
import struct
import sys
import time
from collections import deque
from pathlib import Path
from typing import cast

import capstone
from capstone import CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB, CS_OP_IMM, CS_OP_REG
from unicorn import (
    UC_ARCH_ARM,
    UC_ERR_FETCH_PROT,
    UC_ERR_FETCH_UNMAPPED,
    UC_ERR_INSN_INVALID,
    UC_ERR_READ_PROT,
    UC_ERR_READ_UNMAPPED,
    UC_ERR_WRITE_PROT,
    UC_ERR_WRITE_UNMAPPED,
    UC_HOOK_CODE,
    UC_HOOK_MEM_INVALID,
    UC_HOOK_MEM_READ,
    UC_HOOK_MEM_WRITE,
    UC_MEM_FETCH_PROT,
    UC_MEM_FETCH_UNMAPPED,
    UC_MEM_READ,
    UC_MEM_READ_PROT,
    UC_MEM_READ_UNMAPPED,
    UC_MEM_WRITE,
    UC_MEM_WRITE_PROT,
    UC_MEM_WRITE_UNMAPPED,
    UC_MODE_ARM,
    UC_PROT_EXEC,
    UC_PROT_READ,
    UC_PROT_WRITE,
)
from unicorn.arm_const import (
    UC_ARM_REG_CPSR,
    UC_ARM_REG_FPEXC,
    UC_ARM_REG_FPSCR,
    UC_ARM_REG_FPSID,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_R4,
    UC_ARM_REG_R5,
    UC_ARM_REG_R6,
    UC_ARM_REG_R7,
    UC_ARM_REG_R8,
    UC_ARM_REG_R9,
    UC_ARM_REG_R10,
    UC_ARM_REG_R11,
    UC_ARM_REG_R12,
    UC_ARM_REG_SP,
    UC_CPU_ARM_11MPCORE,
    UC_CPU_ARM_1176,
    UC_CPU_ARM_CORTEX_A7,
    UC_CPU_ARM_CORTEX_A15,
)
from unicorn.unicorn import Uc, UcError
from unicorn.unicorn_py3.arch.arm import UcAArch32

import apt_glance_runner
import apt_init_boot
import apt_lock_3ds
import apt_lock_boot
import apt_mutex_3ds
import apt_mutex_boot
import apt_mutex_reacquire_boot
import apt_screen_capture_boot
import apt_target_platform_boot
import clock_boot
import cro
import event_boot
import exclusive_boot
import handle_boot
import kernel_3ds
import memory_boot
import mutex_boot
import ndm_service_boot
import notification_3ds
import notification_boot
import physical_3ds
import resource_3ds
import service_handles_3ds
import fs_priority_boot
import fs_registration_boot
import fs_service_boot
import service_handles_boot
import srv_ipc
import system_3ds
import thread_boot
import thread_wait_3ds
import thread_wait_boot
import threading_3ds
import tls_init_boot
import tls_read_boot
import watch_boot

# Explicit CPU models for the boot environment. The default is the engine
# default (legacy baseline, Cortex-A15 = id 17 on Unicorn 2.1.4); the explicit
# arm11mpcore model (id 6) is the ARMv6K/VFPv2-class model matching the
# original 3DS ARM11. The model is chosen at Uc construction (it cannot be
# swapped after open) and the report records the ACTUAL ctl_get_cpu_model()
# readback, never the requested name.
CPU_MODELS = {
    'unicorn-default': None,
    'arm11mpcore': UC_CPU_ARM_11MPCORE,
}
CPU_MODEL_NAMES = {
    UC_CPU_ARM_1176: 'ARM1176',
    UC_CPU_ARM_11MPCORE: 'ARM11MPCore',
    UC_CPU_ARM_CORTEX_A7: 'Cortex-A7',
    UC_CPU_ARM_CORTEX_A15: 'Cortex-A15',
}

# CPACR (p15,0,c1,c0,2) CP10/CP11 access fields per the ARM ARM: bits [21:20]
# = cp10, bits [23:22] = cp11; 0b11 = full access. FPEXC.EN is bit 30 (the
# VFPv2/ARMv6 position used by the Linux vfp.h the reference report cites).
CPACR_CP10_CP11_MASK = 0xF << 20
CPACR_CP10_CP11_FULL = 0xF << 20
FPEXC_EN = 1 << 30

PAGE = 0x1000
DEFAULT_MAX_INSTRUCTIONS = 2_000_000
DEFAULT_TRACE_RING = 64
DEFAULT_EVENT_LIMIT = 256

REG_IDS = [
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
    UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
    UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC,
]
REG_NAMES = [f'r{i}' for i in range(13)] + ['sp', 'lr', 'pc']

# Capstone ARM register id -> Unicorn ARM register id. The two enums are NOT
# interchangeable in general (e.g. capstone CPSR=3 vs unicorn CPSR=0x41);
# the general registers happen to coincide numerically, but a branch target
# register read must go through this table, never a raw cross-enum compare.
CAPSTONE_TO_UC_REG = {
    66: UC_ARM_REG_R0, 67: UC_ARM_REG_R1, 68: UC_ARM_REG_R2, 69: UC_ARM_REG_R3,
    70: UC_ARM_REG_R4, 71: UC_ARM_REG_R5, 72: UC_ARM_REG_R6, 73: UC_ARM_REG_R7,
    74: UC_ARM_REG_R8, 75: UC_ARM_REG_R9, 76: UC_ARM_REG_R10, 77: UC_ARM_REG_R11,
    78: UC_ARM_REG_R12, 12: UC_ARM_REG_SP, 10: UC_ARM_REG_LR, 11: UC_ARM_REG_PC,
}

# Host-synthesized ARM USER initial CPSR. Bits are selected values, not a
# real-hardware capture: mode [4:0]=0x10 (USER), T(bit5)=0 (ARM),
# E(bit9)=0 (little-endian), I(bit7)/F(bit6)=1 (interrupts masked, a safe
# entry convention), N/Z/C/V/Q=0. The report records the value the engine
# actually holds after setup, read back from the VM.
CPSR_USER_ARM = 0x000000D0

# Unicorn 2.1.4 mem-hook access codes. The VALID read/write hook
# (UC_HOOK_MEM_READ|UC_HOOK_MEM_WRITE) only fires on well-formed accesses;
# unmapped and permission faults are delivered to UC_HOOK_MEM_INVALID with
# one of these codes, which is how the engine itself reports the fault.
ACC_READ_VALID = UC_MEM_READ
ACC_WRITE_VALID = UC_MEM_WRITE
ACC_UNMAPPED = {UC_MEM_READ_UNMAPPED: 'read',
                UC_MEM_WRITE_UNMAPPED: 'write',
                UC_MEM_FETCH_UNMAPPED: 'fetch'}
ACC_PROT = {UC_MEM_READ_PROT: 'read',
            UC_MEM_WRITE_PROT: 'write',
            UC_MEM_FETCH_PROT: 'fetch'}

# CP15 / coprocessor transfer mnemonics (capstone). mcrm is a misspelling;
# the real instruction is mcrr. mrs/msr move to/from special registers and are
# NOT coprocessor transfers, so they are deliberately not in this set.
COPROC_MNEMONICS = ('mcr', 'mrc', 'mcrr', 'mrrc')

# Fail-closed boundaries (each one stops the run and records the scene).
#
# NOT in this set: the five NDM *internal* failure categories
# (``ndm_service_failclosed``, ``ndm_transaction_rolled_back``,
# ``ndm_transaction_rollback_failed``, ``stale_ndm_transaction_plan``,
# ``ndm_postcommit_observation_failed``). They are refusals/failures of ONE
# deferred ``ndm:u`` transaction, i.e. defects of this tool, so the report flag
# stays False and ``main()`` exits with ``EXIT_TOOL_ERROR`` -- a plain
# ``GetServiceHandle("ndm:u")`` must never be reported as an accepted platform
# boundary. The one genuinely unimplemented part (the ``ndm:u`` business RPC)
# keeps its own published boundary ``srv_ipc_failclosed`` (reason
# ``ndm_command_unimplemented``).
def _ndm_daemons_record(runner) -> dict | None:
    """Lazy accessor: the host-state-only NDM record module is imported on use."""
    import ndm_daemons_boot
    return ndm_daemons_boot.record(runner)


PLATFORM_STOPS = {
    'svc_unhandled',
    'wait_n_failclosed',
    'system_clock_failclosed',
    'handle_op_failclosed',
    'memory_control_failclosed',
    'memory_query_failclosed',
    'process_info_failclosed',
    'thread_id_failclosed',
    'srv_connect_failclosed',
    'srv_ipc_failclosed',
    'srv_ipc_unimplemented',
    'thread_wait_failclosed',
    'apt_mutex_failclosed',
    'apt_mutex_reacquire_failclosed',
    'apt_mutex_reacquire_observer_record_capacity',
    'apt_mutex_reacquire_observer_identity_mismatch',
    'apt_screen_capture_failclosed',
    'apt_screen_capture_observer_record_capacity',
    'apt_screen_capture_observer_identity_mismatch',
    'apt_screen_capture_postcommit_publish_failed',
    'resource_limit_failclosed',
    'cp15_coproc_access',
    'cp15_tpidruro_unexpected',
    'cp15_native_mismatch',
    'tls_uninitialized_read',
    'tls_unallocated_slot_read',
    'tls_unallocated_slot_write',
    'config_memory_unknown_read',
    'unmapped_access',
    'permission_violation',
    'invalid_instruction',
    'unsupported_platform_instruction',
    'kernel_limit',
    'apt_glance_postcommit_observation_failed',
}
# One fail-closed refusal family is only PARTLY implemented: an APT service mutex
# release whose typed plan is refused BEFORE any commit is a real platform
# boundary of this host, so it is an expected stop too. The allowance is exactly
# this stop+reason pair: every other release reason, a missing/unhashable reason
# and every stop outside PLATFORM_STOPS stay tool errors, and this set never
# widens PLATFORM_STOPS itself.
RELEASE_PLATFORM_REFUSAL_REASONS = frozenset(('invalid_release_plan',))


def stop_is_expected_platform_stop(stop: str, detail: object = None) -> bool:
    """The ONE expected-stop judgement behind the report flag and the exit code.

    It is never a claim that the game finished: an expected stop only means the
    recorded boundary is a known fail-closed platform limit, not a tool defect.
    """
    if stop in PLATFORM_STOPS:
        return True
    if stop != 'release_request_refused' or not isinstance(detail, dict):
        return False
    reason = detail.get('reason')
    return isinstance(reason, str) and reason in RELEASE_PLATFORM_REFUSAL_REASONS
# 3DS SVC numbers independently verified against libctru (svc.s) and the real
# .code by the parent; used ONLY to label the stop dependency in the report.
# An annotation is never a claim that the service was executed or that the
# game reached a later state.
KNOWN_3DS_SVC = {
    0x01: ('ControlMemory',
           ('libctru svc.s:43-50 `svcControlMemory(volatile VAddr* outAddr, '
            'VAddr addr0, VAddr addr1, u32 size, u32 op, u32 permissions)`: '
            'guest R0 = the operation word (with the memory region in the '
            'upper word) -- NOT an output pointer -- R1 = addr0, R2 = '
            'addr1, R3 = size, R4 = permissions; the kernel returns '
            'R0=Result and R1=allocated address. azahar svc.cpp:2242 '
            'SVC_Table row {0x01, ... "ControlMemory"} (the stop at '
            '0x127f54 is ControlMemory, not the earlier "CreateTimer" '
            'mislabel), svc.cpp:517-571; the original wrapper at '
            '0x127f48 (`push {r0,r4}` / `ldr r0,[sp,#8]` the op / '
            '`ldr r4,[sp,#0xc]` the permissions / `svc #1` / `ldr '
            'r2,[sp]` / `str r1,[r2]` / `add sp,#4` / `pop {r4}` / '
            '`bx lr`) stores the allocated address through the caller\'s '
            'out pointer')),
    0x02: ('QueryMemory',
           ('libctru svc.s:25-38 (kernel input address in R2; R0=Result, '
            'R1..R4=MemInfo base/size/permission/state, R5=PageInfo.flags); azahar '
            'svc.cpp QueryMemory/QueryProcessMemory:1500-1538; the original wrapper '
            'at 0x12b128 performs the five guest stores into the out buffers')),
    0x13: ('CreateMutex', ('libctru svc.s:142-148 / svc.h svcCreateMutex; input R1 initial_locked ONLY; '
                         'Result R0, new handle R1; original wrapper stores C outptr. '
                         'sync-objects opt-in supports only canonical zero; Azahar svc.cpp:1378-1392')),
    0x21: ('CreateAddressArbiter',
           ('ACIR:CreateAddressArbiter; libctru svc.s:235-241 (no kernel input, '
            'returns R0=Result, R1=Handle)')),
    0x24: ('WaitSynchronization1',
           ('libctru svcWaitSynchronization ABI: handle R0, signed timeout R2:R3; '
            'notification-infinite supports only its existing child/semaphore subset; '
            'this annotation does not acquire a mutex or complete the wait')),
    0x2B: ('GetProcessInfo',
           ('libctru svc.s:311-318 / svc.h:715 `Result svcGetProcessInfo(s64* out, '
            'Handle process, u32 type)` (R0/R1 = caller output buffer and process '
            'handle in, R2 = info type; kernel returns R0=Result, R1=low word, '
            'R2=high word); azahar svc.cpp:207/1975-1977 GetProcessInfo where type '
            '20 = LINEAR_BASE_ADDR_OFFSET = FCRAM_PADDR - linear heap base. The '
            'original wrapper at 0x12c254 performs the two guest stores into the '
            'runtime output pointer and the original caller at 0x12baac stores '
            'the low word into the original global 0xd612dc')),
    0x27: ('DuplicateHandle',
           ('libctru svc.s:280-286 / svc.h svcDuplicateHandle; kernel input R1 source ONLY, '
            'returns Result R0/new u32 handle R1. Original wrapper stores R1 through its '
            'saved C outptr; HLE does not write guest memory. Opt-in handle-ops supports '
            'only existing current ThreadState refs; Azahar handle_table.cpp:58-86')),
    0x28: ('GetSystemTick',
           ('Azahar svc.cpp:2281 SVC table row 0x28 GetSystemTick; '
            'svc.cpp:1660-1663 returns the running core timer ticks. '
            'Only --system-clock host-monotonic answers raw ticks, using an '
            'explicit host epoch rather than real-machine power-on time; none '
            'keeps this as an unhandled dependency')),
    0x2D: ('ConnectToPort',
           ('libctru svc.s:329-335 / svc.h:755 `Result svcConnectToPort(volatile '
            'Handle* out, const char* portName)`: guest R0 = the caller out-handle '
            'pointer, guest R1 = VAddr of the NUL-terminated port name (<= 11 chars '
            '+ NUL, azahar svc.cpp:644); kernel returns R0=Result, R1=session handle. '
            'The original wrapper at 0x12def8 (`str r0,[sp,#-4]!` / `svc #0x2d` / '
            '`ldr r2,[sp]` / `str r1,[r2]` / `add sp,#4` / `bx lr`) performs the '
            'store of the handle through that runtime outptr')),
    0x32: ('SendSyncRequest',
           ('libctru svc.s:337-340 `SendSyncRequest(Handle session)`: R0 = session '
            'handle; the request is the calling thread\'s TLS+0x80 command buffer '
            '(3dbrew Thread_Local_Storage; 0x100 bytes = azahar '
            'src/core/hle/ipc.h:15 COMMAND_BUFFER_LENGTH), first word = IPC::Header '
            '(bits 0-5 translate words, 6-11 normal words, 16-31 command id). '
            'Answered ONLY for srv: command 1 with the srv protocol opted in '
            '(kernel.srv_connect.implemented_commands); every other request stops '
            'the run with no reply')),
    0x37: ('GetThreadId',
           ('libctru svc.s:373-380 `svcGetThreadId(u32* threadId, Handle handle)`: '
            'guest R0 = the caller output pointer (a residue the kernel does not '
            'read), R1 = thread handle; the kernel returns R0=Result and R1 = the '
            'u32 thread id. Answered ONLY when --thread-queries current-id is opted '
            'in, and ONLY for the libctru pseudo-current-thread handle 0xFFFF8000 '
            '(svc.h:133) of this kernel\'s one ThreadState; the ORIGINAL wrapper at '
            '0x12d6b4 (`str r0,[sp,#-4]!` / `svc #0x37` / `ldr r2,[sp]` / '
            '`str r1,[r2]`) performs the store through that runtime outptr. Without '
            'the opt-in, reaching it stops the run')),
    0x23: ('CloseHandle',
           ('libctru svc.s:303-308 `svcClose(Handle handle)`: guest R0 = the handle '
            'to close; the kernel returns R0=Result. Answered ONLY when '
            '--resource-limits application-commit is opted in, and ONLY for a '
            'ResourceLimitQuery handle of this process; a wrong-kind, pseudo, '
            'unknown or already-closed handle fails closed. The ORIGINAL getter '
            '0x127d4c (`ldr r0,[sp,#8]` / `svc #0x23`) closes the query handle '
            'that 0x38 minted; the category backing and its Commit charges '
            'survive the close')),
    0x38: ('GetResourceLimit',           ('libctru svc.s:384-391 `svcGetResourceLimit(Handle* resourceLimit, '
            'Handle process)`: guest R0 = the caller out-handle pointer (a residue '
            'the kernel does not read), R1 = process handle; the kernel returns '
            'R0=Result and R1 = a new ResourceLimit handle. Answered ONLY when '
            '--resource-limits application-commit is opted in, and ONLY for the '
            'pseudo-current process handle 0xFFFF8001; each call mints a new '
            'typed query handle to the SAME shared Application backing (the '
            'charges are never reset). The ORIGINAL wrapper at 0x127f6c '
            '(`str r0,[sp,#-4]!` / `svc #0x38` / `ldr r2,[sp]` / `str r1,[r2]` / '
            '`add sp,sp,#4` / `bx lr`) stores the handle through that runtime '
            'outptr. Without the opt-in, reaching it stops the run')),
    0x3A: ('GetResourceLimitCurrentValues',           ('libctru svc.s:393-401 `svcGetResourceLimitCurrentValues(s64* values, '
            'Handle resourceLimit, u32* names, u32 count)`: guest R0 = values '
            'destination, R1 = resource handle, R2 = names pointer, R3 = count; the '
            'kernel returns R0=Result and writes each value as an s64. Answered '
            'ONLY when --resource-limits application-commit is opted in, for a '
            'live query handle, count 1 and the single name id 1 (Commit); the '
            'ORIGINAL getter 0x127d38 (`ldr r1,[sp,#8]` / `mov r3,#1` / '
            '`add r2,sp,#0xc` / `mov r0,sp` / `svc #0x3a`) reads the Commit value '
            'from sp. Every other id/count fails closed')),
}

# Address of the original program's global AddressArbiter-handle variable.
# Independently confirmed by disassembly: the caller at 0x12aaa0 loads the
# address from the literal pool via `ldr r4,[pc,#0x2c]` (0x12aaa4 -> literal at
# 0x12aad8 = 0x00d41058), and on a successful CreateAddressArbiter it stores
# the handle there with `strge r0,[r4]`. This is a static address of the
# original .code, not a guess.
GLOBAL_ARBITER_HANDLE_ADDR = 0xd41058

# Address of the original program's global that caches the thread's TLS base
# pointer. Independently confirmed by disassembly: 0x12ab7c reads TPIDRURO via
# mrc p15,#0,r0,c13,c0,#3; 0x12ab80 ldr r1,[pc,#4] (literal at 0x12ab8c =
# 0x00d3f574); 0x12ab84 str r0,[r1,#4] -- i.e. the original code stores the
# TLS base it just read from the CPU into 0xd3f578. A static address of the
# original .code, not a guess.
TLS_BASE_GLOBAL_ADDR = 0xd3f578

# Address of the original program's global that receives the LOW word of the
# GetProcessInfo(type 20) answer. Independently confirmed by disassembly of the
# original caller 0x12ba80..0x12bab4: `ldr r1,[pc,#0x10]` at 0x12baa4 loads the
# literal at 0x12babc (= 0x00d612d8), the wrapper's answer words are at [sp] and
# [sp,#4] (`ldr r0,[sp]` at 0x12baa8), and `str r0,[r1,#4]` at 0x12baac stores
# the LOW word to 0xd612dc. The high word is never consumed. This is a static
# address of the original .code, not a guess, and the host never writes it --
# only the original guest store does.
GLOBAL_PROCESS_INFO_LINEAR_OFFSET_ADDR = 0xd612dc

# Address of the original program's global that receives the srv: session handle
# from ConnectToPort. It is ALSO the out-handle pointer the caller passes in R0:
# 0x2e5f78 `ldr r0,[pc,#0x8c]` loads the literal at 0x2e600c = 0x00d41084, and
# the original wrapper's `str r1,[r2]` at 0x12df04 (r2 = the saved outptr)
# writes the session handle there. Static address of the original .code, not a
# guess; the host never writes it.
GLOBAL_SRV_SESSION_HANDLE_ADDR = 0xd41084

# Byte offset of the caller field that receives the SVC 0x37 thread id from the
# ORIGINAL L2 caller: 0x12b1a4 `str r0,[r4,#0x38]` (file_off 0x2b1a4), with the
# live r4 = 0x00d859fc in the accepted run, i.e. the BSS word 0x00d85a34. The
# base comes from the guest's own R4 register at the svc, so the watch address is
# derived per request; the host never writes it -- only the original guest store
# does.
CALLER_THREAD_ID_FIELD_OFFSET = 0x38


# Bit layout of the 32-bit ARM coprocessor-register-transfer encoding, per
# the ARM ARM (A8.8.104 MRC / A8.8.102 MCR) -- NOT hand-guessed:
#   cond  bits31..28
#   fixed bits27..24 = 0b1110
#   opc1  bits23..21   (previously mis-read as bits21..19 by the first draft)
#   L     bit20        (1 = MRC: coprocessor register -> ARM core register)
#   CRn   bits19..16
#   Rd    bits15..12   (the ARM core destination register)
#   cop   bits11..8
#   opc2  bits7..5
#   fixed bit4 = 1
#   CRm   bits3..0
# Verified against arm-none-eabi-as + capstone for every fixture in
# test_code_boot.py: `mrc p15,#0,r0,c13,c0,#3` == 0xEE1D0F70, whose
# (cop,opc1,CRn,CRm,opc2) is exactly (15,0,13,0,3).

def _mrc_tpidruro_fields(word: int) -> dict | None:
    """Decode the CP15 transfer fields of an ARM word; return them only for
    the TPIDRURO read (MRC p15, opc1=0, CRn=c13, CRm=c0, opc2=3).

    Returns None for anything else -- MCR (bit20=0), mrrc (bits27..24=0b1100),
    another coprocessor, another opc1/CRn/CRm/opc2, or Rd=pc. Matching on the
    decoded operands (never on the PC) means the whitelist admits exactly this
    register read and no other coprocessor instruction. Thumb callers must not
    pass an ARM word here: halfword-encoded Thumb instructions use a different
    layout, so the caller only calls this for the T-bit-clear (ARM) case.
    """
    if ((word >> 24) & 0xF) != 0b1110:  # fixed bits27..24
        return None
    opc1 = (word >> 21) & 0x7
    l_bit = (word >> 20) & 1
    crn = (word >> 16) & 0xF
    rd = (word >> 12) & 0xF
    cop = (word >> 8) & 0xF
    opc2 = (word >> 5) & 0x7
    bit4 = (word >> 4) & 1
    crm = word & 0xF
    if l_bit != 1 or bit4 != 1:        # MRC (read) and the fixed bit4=1
        return None
    if (cop, opc1, crn, crm, opc2) != (15, 0, 13, 0, 3):
        return None
    if rd == 15:
        return None  # `mrc p15,0,apsr_nzcv,...` is not a plain GPR destination
    return {'cond': (word >> 28) & 0xF, 'cop': cop, 'opc1': opc1, 'crn': crn,
            'crm': crm, 'opc2': opc2, 'rd': rd, 'l_bit': l_bit, 'bit4': bit4}


def _capstone_tpidruro_operands(ins) -> dict | None:
    """Independently decode the SAME bytes through Capstone's operands.

    A second, non-hand-rolled decoder for the whitelist: the disassembler
    already rendered `p15, #0, rN, c13, c0, #3`; parse that rather than
    trusting the bit mask alone. Returns None unless the rendered operands are
    exactly the TPIDRURO read, so a bit-mask/Capstone disagreement fails
    closed instead of whitelisting the wrong instruction.
    """
    if ins.mnemonic != 'mrc':
        return None
    parts = [p.strip() for p in ins.op_str.split(',')]
    if len(parts) != 6:
        return None
    try:
        if parts[0][:1] != 'p' or parts[3][:1] != 'c' or parts[4][:1] != 'c':
            return None
        cop = int(parts[0][1:])
        opc1 = int(parts[1].lstrip('#'))
        opc2 = int(parts[5].lstrip('#'))
        crn = int(parts[3][1:])
        crm = int(parts[4][1:])
        if parts[2][:1] != 'r':
            return None  # e.g. `pc` (APS R destination), not a plain GPR
        rd = int(parts[2][1:])
    except (ValueError, IndexError):
        return None
    if (cop, opc1, crn, crm, opc2) != (15, 0, 13, 0, 3):
        return None
    if not 0 <= rd <= 14:
        return None
    if len(parts[1].lstrip('#')) != 1 or len(parts[5].lstrip('#')) != 1:
        # Capstone prints opc fields as single digits; anything else is a
        # rendering this parser does not understand -> fail closed.
        return None
    return {'cop': cop, 'opc1': opc1, 'crn': crn, 'crm': crm, 'opc2': opc2,
            'rd': rd, 'op_str': ins.op_str}

EXIT_EXPECTED_STOP = 0
EXIT_STOPPED_BUDGET = 3
EXIT_TOOL_ERROR = 2


class LoaderError(Exception):
    """Input/layout validation failure: do not execute anything."""


def ceil_page(addr: int) -> int:
    return (addr + PAGE - 1) & ~(PAGE - 1)


# ---------------------------------------------------------------------------
# Exheader parsing (offsets per the project's parse_metadata.py, verified
# against the real 1024-byte exheader: name@0x00, text@0x10, stack@0x1C,
# rodata@0x20, data@0x30, bss_size@0x3C).
# ---------------------------------------------------------------------------
def parse_exheader(blob: bytes) -> dict:
    if len(blob) != 0x400:
        raise LoaderError(f'exheader must be 0x400 bytes, got {len(blob)}')
    t_addr, t_pages, t_size = struct.unpack_from('<3I', blob, 0x10)
    stack_size = struct.unpack_from('<I', blob, 0x1C)[0]
    r_addr, r_pages, r_size = struct.unpack_from('<3I', blob, 0x20)
    d_addr, d_pages, d_size = struct.unpack_from('<3I', blob, 0x30)
    bss_size = struct.unpack_from('<I', blob, 0x3C)[0]
    flags_byte = blob[0x0D]
    return {
        'name': blob[0:8].rstrip(b'\x00').decode('ascii', 'replace'),
        'text': (t_addr, t_pages, t_size),
        'stack_size': stack_size,
        'rodata': (r_addr, r_pages, r_size),
        'data': (d_addr, d_pages, d_size),
        'bss_size': bss_size,
        'flags_byte': flags_byte,
        'compress_exefs_code': bool(flags_byte & 1),
    }


# ---------------------------------------------------------------------------
# Layout validation + cross-check against the CRO0 module table.
# ---------------------------------------------------------------------------
def build_layout(code: bytes, exh: dict, crs, expect_hash: str | None,
                 process_layout: kernel_3ds.ProcessState | None = None) -> dict:
    t_addr, t_pages, t_size = exh['text']
    r_addr, r_pages, r_size = exh['rodata']
    d_addr, d_pages, d_size = exh['data']
    bss_size = exh['bss_size']
    stack_size = exh['stack_size']

    if expect_hash is not None:
        actual = hashlib.sha256(code).hexdigest()
        if actual.lower() != expect_hash.lower():
            raise LoaderError(f'code sha256 {actual} != expected {expect_hash}')
    if not (0 < bss_size < 0x4000000):
        raise LoaderError(f'bss size {bss_size} implausible')
    if stack_size == 0 or (stack_size & (PAGE - 1)) != 0:
        raise LoaderError(f'stack size {stack_size} not a positive page multiple')

    for name, (_addr, pages, size) in (('text', exh['text']),
                                      ('rodata', exh['rodata']),
                                      ('data', exh['data'])):
        if size == 0 or size > pages * PAGE:
            raise LoaderError(f'{name}: size {size:#x} exceeds {pages} pages')
        if (size + PAGE - 1) // PAGE != pages:
            raise LoaderError(f'{name}: page count {pages} is not the minimal span '
                              f'for size {size:#x}')

    # Contiguous page-region tiling: no holes between mapped segments.
    t_end = t_addr + t_pages * PAGE
    r_end = r_addr + r_pages * PAGE
    if r_addr != t_end:
        raise LoaderError(f'rodata {r_addr:#x} does not start at text region end {t_end:#x}')
    if d_addr != r_end:
        raise LoaderError(f'data {d_addr:#x} does not start at rodata region end {r_end:#x}')

    bss_start = d_addr + d_size
    bss_end = bss_start + bss_size
    if bss_start % 4 != 0:
        raise LoaderError(f'bss start {bss_start:#x} is not 4-byte aligned')
    data_region_end = d_addr + d_pages * PAGE
    if bss_start > data_region_end:
        raise LoaderError(f'bss start {bss_start:#x} beyond data page region {data_region_end:#x}')
    bss_region_end = ceil_page(bss_end)

    # Cross-validation against the CRO0 (static.crs) segment table.
    by_kind = {}
    for seg in crs.segments:
        by_kind.setdefault(seg.kind, seg)
    for kind in ('text', 'rodata', 'data'):
        seg = by_kind.get(kind)
        if seg is None:
            raise LoaderError(f'crs lacks a {kind!r} segment')
    if (by_kind['text'].offset, by_kind['text'].size) != (t_addr, t_size):
        raise LoaderError('crs text segment != exheader text segment')
    if (by_kind['rodata'].offset, by_kind['rodata'].size) != (r_addr, r_size):
        raise LoaderError('crs rodata segment != exheader rodata segment')
    if by_kind['data'].offset != d_addr:
        raise LoaderError('crs data segment base != exheader data base')
    if by_kind['data'].size != d_size + bss_size:
        raise LoaderError(f"crs data segment size {by_kind['data'].size:#x} != "
                          f"exheader data {d_size:#x} + bss {bss_size:#x}")
    if by_kind['data'].offset + by_kind['data'].size != bss_end:
        raise LoaderError('crs data segment end != exheader-derived bss end')

    # File geometry: file offset = vaddr - text base; the file must contain the
    # whole data page region (bss bytes inside it are part of that page).
    file_off_bss_start = bss_start - t_addr
    file_off_data_region_end = data_region_end - t_addr
    if file_off_bss_start < 0 or len(code) < file_off_data_region_end:
        raise LoaderError(f'code file {len(code):#x} bytes too small: layout needs '
                          f'at least {file_off_data_region_end:#x} up to the data region end')
    file_trailing = len(code) - file_off_data_region_end
    if file_trailing < 0:
        raise LoaderError('internal: trailing negative')

    # Stack placement. Default (baseline): host-synthesized directly above the
    # last mapped segment. With a real process layout (--process-context
    # ctr-exheader) the ONLY stack is the canonical one the reference kernel
    # derives from the exheader's declared stack_size
    # (HEAP_VADDR_END - stack_size); the old host stack is not kept as well.
    image_ranges = [(t_addr, t_end), (r_addr, r_end), (d_addr, data_region_end),
                    (ceil_page(bss_start), bss_region_end)]
    if process_layout is not None:
        if process_layout.stack_size != stack_size:
            raise LoaderError(
                f'process layout stack size {process_layout.stack_size:#x} != exheader '
                f'{stack_size:#x}: refusing to place two different stacks')
        stack_start = process_layout.stack_start
        stack_end = process_layout.stack_end
        if stack_end != stack_start + stack_size:
            raise LoaderError('internal: canonical stack range does not match its size')
        if stack_end > 0x100000000:
            raise LoaderError(f'canonical stack end {stack_end:#x} overflows the ARM32 '
                              'address space')
        if stack_start % PAGE:
            raise LoaderError(
                f'canonical stack start {stack_start:#x} is not {PAGE:#x}-aligned')
        for lo, hi in image_ranges:
            if stack_start < hi and lo < stack_end:
                raise LoaderError(
                    f'canonical stack [{stack_start:#x},{stack_end:#x}) overlaps '
                    f'image range [{lo:#x},{hi:#x})')
        stack_source = (
            f'process-context ctr-exheader: HEAP_VADDR_END('
            f'{kernel_3ds.HEAP_VADDR_END:#x}) - exheader stack_size '
            f'({stack_size:#x}), the reference kernel\'s main-thread stack rule '
            '(azahar process.cpp:247-248). EMULATED profile from the real exheader, '
            'NOT a real-hardware capture; the host-synthesized stack above the last '
            'segment is NOT mapped in this mode')
    else:
        stack_start = bss_region_end
        stack_end = stack_start + stack_size
        stack_source = ('host-synthesized: exheader stack size placed directly above '
                        'the last mapped segment, matching the crs size-0 placeholder '
                        'entry at the same address; NOT a real-hardware capture')
    crs_extra = [f'{s.kind}@{s.offset:#x}+{s.size}' for s in crs.segments
                 if s not in (by_kind['text'], by_kind['rodata'], by_kind['data'])]

    return {
        'text_base': t_addr,
        'segments': {
            'text': {'vaddr': t_addr, 'size': t_size, 'pages': t_pages,
                     'region_end': t_end, 'perm': 'rx',
                     'file_off': 0,
                     'padding_in_mapping': t_end - t_addr - t_size},
            'rodata': {'vaddr': r_addr, 'size': r_size, 'pages': r_pages,
                       'region_end': r_end, 'perm': 'r',
                       'file_off': r_addr - t_addr,
                       'padding_in_mapping': r_end - r_addr - r_size},
            'data': {'vaddr': d_addr, 'size': d_size, 'pages': d_pages,
                     'region_end': data_region_end, 'perm': 'rw',
                     'file_off': d_addr - t_addr,
                     'padding_in_mapping': data_region_end - d_addr - d_size,
                     'note': 'padding bytes are the leading BSS bytes of the last data page'},
        },
        'bss': {'start': bss_start, 'end': bss_end, 'size': bss_size,
                'region_start': ceil_page(bss_start), 'region_end': bss_region_end,
                'loader_zeroed_bytes': bss_end - max(bss_start, data_region_end)},
        'stack': {'start': stack_start, 'end': stack_end, 'size': stack_size,
                  'source': stack_source},
        'file': {'size': len(code), 'trailing_bytes_beyond_segments': file_trailing},
        'crs_cross_check': {
            'text': (by_kind['text'].offset, by_kind['text'].size),
            'rodata': (by_kind['rodata'].offset, by_kind['rodata'].size),
            'data': (by_kind['data'].offset, by_kind['data'].size,
                     by_kind['data'].offset + by_kind['data'].size),
            'bss_end_from_crs': by_kind['data'].offset + by_kind['data'].size,
            'crs_extra_entries': crs_extra,
        },
        'exheader': exh,
        'crs_module_name': crs.module_name,
        'process_context': (process_layout.as_record()
                            if process_layout is not None else None),
    }


# ---------------------------------------------------------------------------
# Unicorn runner.
# ---------------------------------------------------------------------------
class Runner:
    def __init__(self, layout: dict, code: bytes, max_instructions: int,
                 trace_ring: int, event_limit: int, kernel: kernel_3ds.Kernel3DS | None = None,
                 cpu: str = 'unicorn-default', fp_context: str = 'none', *, tls_init: str = 'none'):
        if cpu not in CPU_MODELS:
            raise ValueError(f'unknown CPU model choice {cpu!r}')
        if fp_context not in kernel_3ds.FP_CONTEXTS:
            raise ValueError(f'unknown FP context policy {fp_context!r}')
        if fp_context != 'none' and (kernel is None or kernel.thread_state is None):
            raise ValueError('an FP context policy requires a kernel with an allocated '
                             'main thread (--thread-context kernel-tls)')
        if tls_init not in tls_init_boot.tls.POLICIES:
            raise ValueError(f'unknown TLS initialization profile {tls_init!r}')
        if tls_init != 'none':
            tls_init_boot.validate_configuration(kernel, cpu)
            assert kernel is not None
            if getattr(kernel.thread_state, '_main_tls_allocation', None) is not None:
                raise ValueError('main TLS allocation is already bound to a Runner')
        self.tls_init = tls_init
        self._main_tls_allocation: tls_init_boot.MainAllocation | None = None
        self.tls_initialization: dict = {'profile': tls_init,
            'source': tls_init_boot.tls.SOURCE if tls_init != 'none' else None, 'main': None}
        self._tls_read_observer = tls_read_boot.Observer() if tls_init != 'none' else None
        if self._tls_read_observer is not None:
            self.tls_initialization['read_observations'] = self._tls_read_observer.data
        self.cpu = cpu
        self.fp_context = fp_context
        self.diagnose_wait_n = False
        self.event_ops = 'none'
        self.clear_event_calls: list[dict] = []
        self.wait_n_policy = 'none'
        self.wait_n_calls: list[dict] = []
        self.cpu_model_record: dict | None = None
        self.fp_context_record: dict | None = None
        self.layout = layout
        self.code = code
        self.max_instructions = max_instructions
        self.kernel = kernel
        self.handled_svcs: list[dict] = []
        self.watch_scope = watch_boot.Scope()
        if kernel is not None and kernel.thread_manager is not None:
            self.watch_scope.owner_thread_id = kernel.thread_manager.current_id
        elif kernel is not None and kernel.service_handles != 'none' and kernel.thread_state is not None:
            self.watch_scope.owner_thread_id = kernel.thread_state.thread_id
        self.handle_calls: list[dict] = []
        self.thread_ref_close_calls: list[dict] = []
        self.mutex_calls: list[dict] = []
        self.mutex_close_calls: list[dict] = []
        self.notification_calls: list[dict] = []
        self.notification_close_calls: list[dict] = []
        self.service_handle_calls: list[dict] = []
        # Deferred stopped-engine ndm:u transactions (get/close) and their records.
        self.ndm_service_records: list[dict] = []
        self._pending_ndm_get: dict | None = None
        self._pending_ndm_close: dict | None = None
        # Deferred stopped-engine fs:USER transactions (get/close) and their records;
        # a separate history so neither endpoint can displace the other's evidence.
        self.fs_user_service_records: list[dict] = []
        self._pending_fs_user_get: dict | None = None
        self._pending_fs_user_close: dict | None = None
        # Deferred stopped-engine fs:USER InitializeWithSdkVersion (0x861) client
        # registrations: a separate bounded family from the get/close history.
        self.fs_user_registration_records: list[dict] = []
        self._pending_fs_user_registration: dict | None = None
        # Deferred stopped-engine fs:USER SetPriority (0x862) transactions: the ONE
        # shared FS-service-object priority write, a separate bounded family.
        self.fs_user_priority_records: list[dict] = []
        self._pending_fs_user_priority: dict | None = None
        # Host-state-only OverrideDefaultDaemons transactions and their bounded records.
        self.ndm_daemons_records: list[dict] = []
        self._pending_ndm_daemons: dict | None = None
        self.service_close_calls: list[dict] = []
        self.apt_init_calls: list[dict] = []
        self.apt_screen_capture_calls: list[dict] = []
        # Deferred stopped-engine APT:A GetTargetPlatform (0x101) transactions.
        self.apt_target_platform_calls: list[dict] = []
        self.apt_target_platform_refusals: list[dict] = []
        self._pending_apt_target_platform: dict | None = None
        self.apt_target_platform_plan = None
        self.apt_glance_calls: list[dict] = []
        self.apt_glance_refusals: list[dict] = []
        self.glance_observer: apt_glance_runner.NativeObserver | None = None
        self.glance_observers: list[dict] = []
        self.glance_observer_errors: list[dict] = []
        self.glance_plan = None
        self.glance_trap_pc = None
        self.apt_lock_calls: list[dict] = []
        self.apt_lock_close_calls: list[dict] = []
        self.apt_mutex_calls: list[dict] = []
        # OPT-IN unlocked-contended reacquire subset: one bounded operation record per
        # committed reacquire (at most 8), appended by apt_mutex_reacquire_boot.
        self.apt_mutex_reacquire_operations: list[dict] = []
        self.pending_thread_transition: dict | None = None
        self.pending_apt_contention: dict | None = None
        self._pending_release_transaction: dict | None = None
        self.mutex_release = 'none'
        self.release_transactions: list[dict] = []
        self._pending_arbiter_signal: dict | None = None
        self.address_arbitration = 'none'
        self.arbiter_signal_records: list[dict] = []
        self.primary_thread_context_snapshot: dict | None = None
        self.clock_calls: list[dict] = []
        self.clock_store_watches: list[dict] = []
        self.watched_stores: dict[int, dict] = {}
        # SVC 0x02 observations: one record per handled QueryMemory, plus the
        # five guest-store watches the ORIGINAL wrapper must satisfy.
        self.memory_queries: list[dict] = []
        self.query_store_watches: list[dict] = []
        # SVC 0x2B GetProcessInfo observations: one record per handled request,
        # plus the real guest stores the original wrapper/caller must perform.
        self.process_info: list[dict] = []
        self.process_info_store_watches: list[dict] = []
        self.process_info_global_initial: int | None = None
        self.process_info_global_final: int | None = None
        # SVC 0x2D ConnectToPort observations (minimal-srv-connect only): one
        # record per handled connect, the store watches the ORIGINAL guest
        # instructions must satisfy, and the readback of the original global.
        self.srv_connects: list[dict] = []
        self.srv_global_initial: int | None = None
        # SVC 0x37 GetThreadId observations (thread_queries='current-id' only):
        # one record per answered request plus the two real guest stores the
        # ORIGINAL wrapper (outptr) and caller (r4+0x38) must perform.
        self.thread_id_calls: list[dict] = []
        self.thread_id_store_watches: list[dict] = []
        # SVC 0x38/0x3A/0x23 resource-limit observations (the opt-in
        # application-commit policy): one record per answered 0x38 query, 0x3A
        # value query and 0x23 close, the guest-store watch the ORIGINAL 0x38
        # wrapper must satisfy, and the read watch on the values word the
        # ORIGINAL getter reads back.
        self.resource_calls: list[dict] = []
        self.resource_value_calls: list[dict] = []
        self.resource_close_calls: list[dict] = []
        self.resource_store_watches: list[dict] = []
        self.resource_read_watches: list[dict] = []
        self._pending_resource_read: dict | None = None
        # SVC 0x01 ControlMemory observations (the opt-in application-commit
        # memory-control policy): one record per answered COMMIT, plus the
        # guest-store watches on the wrapper's out-pointer slot and the
        # caller's heap-size cache slot that the ORIGINAL guest stores must
        # satisfy (the host writes neither address).
        self.memory_control_calls: list[dict] = []
        self.memory_control_store_watches: list[dict] = []
        self.srv_ipc_request: dict | None = None
        # SVC 0x32 requests the opted-in srv protocol ANSWERED (one record each),
        # the stop record of a refused request, and the watches on the reply
        # bytes the ORIGINAL client itself reads back.
        self.srv_ipc_requests: list[dict] = []
        self.srv_ipc_stop_detail: dict | None = None
        self.reply_read_watches: list[dict] = []
        self._pending_reply_read: dict | None = None
        # Reads of the read-only CONFIG_MEMORY page (old3ds-exheader system
        # profile): one narrow watch per known field, mirroring the srv
        # reply-read mechanism. A capture observes the ORIGINAL load: the
        # value is read back from guest memory and the destination register is
        # read from the CPU at the NEXT instruction -- the host never writes
        # the register or skips the instruction.
        self.config_read_watches: list[dict] = []
        self._pending_config_read: dict | None = None
        # watch -> owning query record. Kept OUT of the records themselves so
        # the report has no back-references (ids are not serialized).
        self._query_by_watch: dict[int, dict] = {}
        self._pending_query_readback: dict | None = None
        self.memory_map_engine_check: dict | None = None
        self.global_initial_value: int | None = None
        self.arm_md = capstone.Cs(CS_ARCH_ARM, CS_MODE_ARM)
        self.arm_md.detail = True
        self.thumb_md = capstone.Cs(CS_ARCH_ARM, CS_MODE_THUMB)
        self.thumb_md.detail = True
        self.md = self.arm_md
        self.mode = 'arm'
        self.count = 0
        self.stopped = False
        self.stop_category = None
        self.stop_detail: dict = {}
        self.ring: deque = deque(maxlen=trace_ring)
        self.events: deque = deque(maxlen=event_limit)
        # Bounded call-candidate list: bl/blx targets observed, used only to
        # label a later branch as a return when its target equals the LR the
        # engine actually holds. Not claimed as a precise symbol stack.
        self.call_candidates: deque = deque(maxlen=event_limit)
        self.mode_transitions = 0
        self._prev_mode: str | None = None
        self.initial_configured: dict | None = None
        self.first_instruction_observed: dict | None = None
        # Thread-context (kernel-tls) observation state. Populated only when
        # the kernel carries a real ThreadState; otherwise every coprocessor
        # transfer still fails closed exactly as in the baseline.
        self.cpreg_setup: dict | None = None
        self.cpreg_at_mrc: int | None = None
        self.mrc_executed: dict | None = None
        self._pending_mrc: dict | None = None
        # The original guest VMSR observation (only when the FP context policy
        # licensed it): FPSCR read from the CPU immediately before the VMSR and
        # again at the next code hook, so the value change is attributable to
        # the guest's own mov/vmsr, never a host pre-write.
        self._pending_vmsr: dict | None = None
        self.vmsr_executed: dict | None = None
        self.bss_stats = {'writes': 0, 'zero_bytes': 0, 'nonzero_bytes': 0,
                          'min_addr': None, 'max_addr': None,
                          'nonzero_samples': [], 'covered': bytearray(layout['bss']['size'])}
        self.segment_write_bytes = {'text': 0, 'rodata': 0, 'data': 0, 'bss': 0,
                                    'stack': 0, 'config_memory': 0, 'other': 0}
        self.uc: UcAArch32 = None  # type: ignore[assignment]  # set in setup() before any use

    # -- helpers ----------------------------------------------------------
    def file_off(self, addr: int) -> int | None:
        base = self.layout['text_base']
        off = addr - base
        if 0 <= off < len(self.code):
            return off
        return None

    def segment_of(self, addr: int) -> str:
        lay = self.layout
        segs = lay['segments']
        for name in ('text', 'rodata', 'data'):
            s = segs[name]
            if s['vaddr'] <= addr < s['region_end']:
                return 'bss' if name == 'data' and addr >= lay['bss']['start'] else name
        bss = lay['bss']
        if bss['start'] <= addr < bss['end']:
            return 'bss'
        st = lay['stack']
        if st['start'] <= addr < st['end']:
            return 'stack'
        sm = self.kernel.system_memory_state if self.kernel is not None else None
        if sm is not None and sm.covers(addr, 1) != 'outside':
            return 'config_memory'
        return 'other'

    def _cpsr_now(self) -> int:
        assert self.uc is not None
        return self.uc.reg_read(UC_ARM_REG_CPSR)

    def _cpr_tpidruro(self) -> int:
        """Read TPIDRURO (CP15 c13,c0,3) through the engine's CP15 API.

        The instance is a UcAArch32, so cpr_read/cpr_write exist and operate
        on the engine's own coprocessor register file -- the same file the
        CPU's native MRC instruction reads. This is a readback, not a write.
        """
        assert self.uc is not None
        return self.uc.cpr_read(15, 0, 13, 0, 3, 0, False)

    def _arm_condition_true(self, word: int, cpsr: int) -> bool:
        """Evaluate the ARM 32-bit condition code (bits 31:28) against CPSR.

        Only meaningful for ARM (T=0) instructions; a Thumb-32 instruction is
        a 16-bit pair with no ARM condition prefix, so it must not be run
        through this. 0xE (AL) is always true. Used so a conditional SVC or
        coprocessor transfer whose condition is false is not reported as a
        boundary (it never executed).

        Bits 31:28 = 0b1111 is NOT a condition: it selects the ARM
        unconditional instruction space (ARM ARM A5.3 / A8.3: BLX(immediate),
        PLD/PLI, CLREX, ... are encoded there and always execute). This run
        reaches exactly such an instruction -- `blx #0x100534` (bytes
        `ed54fffa` = word 0xFAFF54ED) at 0x12b178 -- so treating 0xF as false
        would be wrong; treating it as a *condition* would be worse. It is
        handled as "the unconditional space executes", and every conditional
        instruction still goes through the NZCV table below.
        """
        cond = (word >> 28) & 0xF
        if cond == 0xE:
            return True
        if cond == 0xF:
            # Unconditional instruction space (not a predicate).
            return True
        n = bool(cpsr & 0x80000000)
        z = bool(cpsr & 0x40000000)
        c = bool(cpsr & 0x20000000)
        v = bool(cpsr & 0x00000008)
        return {
            0x0: z, 0x1: not z, 0x2: c, 0x3: not c, 0x4: n, 0x5: not n,
            0x6: v, 0x7: not v, 0x8: c and not z, 0x9: (not c) or z,
            0xA: n == v, 0xB: n != v, 0xC: (not z) and (n == v),
            0xD: z or (n != v),
        }[cond]

    def _glance_observer_error(self, uc, where: str, error: Exception, pc: int | None = None) -> None:
        """A post-commit observation fault: STOP honestly, never fake a rollback.

        The Glance transaction is already committed (reply + five counters), so the
        stop record keeps committed=True/transaction_committed=True/reply_sent=True
        and reports whether the guest had really executed anything yet. The guest is
        NOT allowed to continue past a failed observation.
        """
        observer = self.glance_observer
        self.glance_observer = None
        if len(self.glance_observer_errors) < 8:
            self.glance_observer_errors.append({'where': where, 'error': str(error),
                                                'error_reason': getattr(error, 'reason', type(error).__name__),
                                                'committed': True,
                                                'guest_resumed': bool(getattr(observer, 'had_guest_execution', False))})
        detail = apt_glance_runner.postcommit_stop_detail(self, uc, where, error, observer, pc=pc)
        self.stop('apt_glance_postcommit_observation_failed', detail)

    def stop(self, category: str, detail: dict) -> None:
        if self.stopped:
            return
        self.stopped = True
        self.stop_category = category
        self.stop_detail = detail
        assert self.uc is not None
        self.uc.emu_stop()

    def _branch_target(self, ins) -> int | None:
        """Target of a branch-like instruction. An immediate operand is used
        directly; a register operand is read from the engine through the
        explicit capstone->unicorn register table (never a raw enum compare)."""
        try:
            if not ins.operands:
                return None
            op = ins.operands[0]
        except capstone.CsError:
            return None
        if op.type == CS_OP_IMM:
            return op.imm
        if op.type == CS_OP_REG:
            uc_reg = CAPSTONE_TO_UC_REG.get(op.reg)
            if uc_reg is None:
                return None
            assert self.uc is not None
            return self.uc.reg_read(uc_reg)
        return None

    def _execute_address_arbiter(self, uc, addr, op, num, result, mode, raw) -> None:
        """Execute the HLE CreateAddressArbiter service in-VM.

        The original wrapper has already executed its prologue
        (`str r0,[sp,#-4]!`) before the svc, so the caller's output pointer is
        on the stack and R0 still holds it. The output-pointer address comes
        ONLY from that runtime R0 read here -- it is never guessed from SP.
        The HLE sets R0=Result and R1=Handle in the register file and writes
        NO guest memory itself; the ORIGINAL wrapper instructions that follow
        (`ldr r2,[sp]; str r1,[r2]`) perform the store through the pointer.
        """
        outptr = uc.reg_read(UC_ARM_REG_R0)
        regs_before = {name: uc.reg_read(rid) for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        uc.reg_write(UC_ARM_REG_R0, result['result'])
        uc.reg_write(UC_ARM_REG_R1, result['handle'])
        # Redirect PC past the svc. The code hook fires BEFORE the CPU executes
        # the svc, so if we merely set R0/R1 and return, the CPU would still
        # execute the svc: jump to the exception vector and switch to SVC mode
        # (UC_ERR_EXCEPTION). Writing PC to the next original instruction makes
        # the CPU resume the wrapper's `ldr r2,[sp]` in the same mode, as if the
        # kernel had returned. Guest bytes are never modified.
        next_pc = addr + (2 if mode == 'thumb' else 4)
        uc.reg_write(UC_ARM_REG_PC, next_pc)
        regs_after = {name: uc.reg_read(rid) for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs_after['pc'] = next_pc
        sp_now = uc.reg_read(UC_ARM_REG_SP)
        # Register the two addresses the original guest code must store the
        # handle at, so the MEM hook can capture the REAL guest stores:
        #   (a) outptr (the wrapper's `str r1,[r2]` store-through), and
        #   (b) the static global 0xd41058 (the caller's `strge r0,[r4]`).
        self.watched_stores[outptr] = {'address': outptr, 'label': 'wrapper_store_through_outptr',
                                       'expected_handle': result['handle'], 'captures': []}
        self.watched_stores[GLOBAL_ARBITER_HANDLE_ADDR] = {'address': GLOBAL_ARBITER_HANDLE_ADDR, 'label': 'caller_store_to_global',
                                       'expected_handle': result['handle'], 'captures': []}
        arbiter_watches = [self.watched_stores[outptr], self.watched_stores[GLOBAL_ARBITER_HANDLE_ADDR]]
        watch_boot.prepare(self, uc, 'CreateAddressArbiter', addr, arbiter_watches)
        obj = result['object']
        self.handled_svcs.append({
            'store_watches': arbiter_watches,
            'svc_number': hex(num),
            'name': 'CreateAddressArbiter',
            'contract': ('libctru svc.s:235-241 (no kernel input, returns R0=Result, '
                         'R1=Handle); original wrapper 0x12b110 pushes the caller output '
                         'pointer and stores R1 through it'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'outptr_at_svc': outptr,
            'sp_at_svc': sp_now,
            'result': result['result'],
            'handle': result['handle'],
            'object': obj.as_record(),
            'registers_before': regs_before,
            'registers_after': regs_after,
            'note': ('HLE service executed in-VM: R0=Result, R1=Handle set in the register '
                     'file; PC resumed at the original next instruction (the wrapper '
                     'ldr r2,[sp]); guest source bytes and wrapper unmodified; the store '
                     'through outptr is performed by the original guest wrapper, not by '
                     'the HLE'),
        })
        self.events.append({'pc': addr, 'file_off': self.file_off(addr), 'kind': 'svc_handled',
                            'insn': 'svc', 'op_str': op, 'svc': num,
                            'handle': result['handle'], 'mode': mode, 'inferred': False})

    def _execute_memory_query(self, uc, addr, op, num, result, mode, raw,
                              insn_size: int) -> None:
        """Execute the HLE QueryMemory (SVC 0x02) in-VM.

        ABI (libctru svc.s:25-38 + the ORIGINAL wrapper bytes at 0x12b128):
        the wrapper has already executed `push {r0,r1,r4,r5,r6}` before the
        svc, so R2 holds the query ADDRESS and R0/R1 the caller's MemInfo /
        PageInfo output buffers. The kernel returns R0=Result, R1=base,
        R2=size, R3=permission, R4=state, R5=PageInfo.flags. This HLE writes
        those six registers ONLY; the ORIGINAL wrapper's five stores
        (`str r1,[r6]` .. `str r5,[r6]`) write the guest buffers. Guest bytes
        are never modified and the svc is never executed by the CPU.
        """
        # Read the ABI inputs from the live register file -- never from SP or
        # from a static assumption about the caller.
        meminfo_out = uc.reg_read(UC_ARM_REG_R0)
        pageinfo_out = uc.reg_read(UC_ARM_REG_R1)
        query_addr = uc.reg_read(UC_ARM_REG_R2)
        # Observation only: what the guest buffers hold at the svc. If the HLE
        # had written them itself, the second float of these reads would
        # already show the answer; they are read, never written.
        meminfo_before = self._read_u32s(uc, meminfo_out, 4)
        pageinfo_before = self._read_u32s(uc, pageinfo_out, 1)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        if query_addr != result['query_addr']:
            # The address the kernel answered must be the one the guest put in
            # R2; a mismatch would mean a host-side re-interpretation.
            self.stop('memory_query_failclosed',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op,
                       'mode': mode, 'reason': 'input_mismatch',
                       'query_address': result['query_addr'],
                       'svc_input_r2': query_addr,
                       'detail': 'the answered address is not the guest R2 input'})
            return
        values = (result['result'], result['base'], result['size'],
                  result['perm'], result['state'], result['page_flags'])
        for reg_id, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                                  UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5),
                                 values, strict=True):
            uc.reg_write(reg_id, value & 0xFFFFFFFF)
        next_pc = addr + insn_size
        uc.reg_write(UC_ARM_REG_PC, next_pc)
        regs_after = {name: uc.reg_read(rid)
                      for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs_after['pc'] = next_pc
        # Register the five guest stores the original wrapper performs next.
        # A MemInfo is 4 u32 (base, size, permission, state) and a PageInfo is
        # 1 u32, so the ten-byte-spaced stores land exactly here.
        watches = []
        for offset, field in ((0, 'base_address'), (4, 'size'),
                              (8, 'permission'), (0xc, 'state')):
            watches.append({
                'address': meminfo_out + offset, 'buffer': 'MemInfo',
                'field': field, 'offset': offset,
                'expected_value': int(result[{'base_address': 'base', 'size': 'size',
                                              'permission': 'perm',
                                              'state': 'state'}[field]]) & 0xFFFFFFFF,
                'captures': []})
        watches.append({'address': pageinfo_out, 'buffer': 'PageInfo',
                        'field': 'flags', 'offset': 0,
                        'expected_value': int(result['page_flags']) & 0xFFFFFFFF,
                        'captures': []})
        watch_boot.prepare(self, uc, 'QueryMemory', addr, watches)
        self.query_store_watches.extend(watches)
        rec = {
            'svc_number': hex(num) if num is not None else None,
            'name': 'QueryMemory',
            'contract': ('libctru svc.s:25-38 and the original wrapper at 0x12b128: '
                         'kernel input address in R2; R0=Result, R1=MemInfo.base, '
                         'R2=MemInfo.size, R3=MemInfo.permission, R4=MemInfo.state, '
                         'R5=PageInfo.flags'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'query_address_r2': query_addr,
            'meminfo_outptr_r0': meminfo_out,
            'pageinfo_outptr_r1': pageinfo_out,
            'registers_before': regs_before,
            'registers_after': regs_after,
            'result': result['result'],
            'meminfo': {'base_address': result['base'], 'size': result['size'],
                        'permission': result['perm'], 'state': result['state']},
            'pageinfo': {'flags': result['page_flags']},
            'output_range': [hex(result['base']),
                             hex(result['base'] + result['size'])],
            'matched_vma': result['vma'],
            'vma_model_note': ('the matched VMA comes from this host kernel\'s model of '
                               'the regions it actually mapped; it is NOT a capture of a '
                               'real 3DS process address space'),
            'meminfo_before_at_svc': meminfo_before,
            'pageinfo_before_at_svc': pageinfo_before,
            'wrapper_store_watches': watches,
            'note': ('HLE wrote R0-R5 only (no guest memory write); the five stores '
                     'into the MemInfo/PageInfo buffers must be performed by the '
                     'original wrapper instructions at pc+4..pc+0x18'),
        }
        # Each watch is mapped to its owning record so the mem hook can
        # snapshot the buffers after the fifth store (the guest may legitimately
        # reuse its own stack buffer later in the run). The mapping is kept
        # outside the records: a back-reference would make the report cyclic.
        for w in watches:
            self._query_by_watch[id(w)] = rec
        self.memory_queries.append(rec)
        self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                            'kind': 'svc_handled', 'insn': 'svc', 'op_str': op,
                            'svc': num, 'query_address': query_addr,
                            'base': result['base'], 'size': result['size'],
                            'mode': mode, 'inferred': False})

    def _execute_process_info(self, uc, addr, op, num, result, mode, raw,
                              insn_size: int) -> None:
        """Execute the HLE GetProcessInfo (SVC 0x2B) for this one request.

        ABI (libctru svc.s:311-318 + the ORIGINAL wrapper bytes at 0x12c254):
        the wrapper has already executed `str r0,[sp,#-4]!`, so R0 still holds
        the caller's output pointer while R1 is the process handle and R2 the
        info type. The kernel returns R0=Result, R1=low word, R2=high word.
        This HLE writes those three registers ONLY and no guest memory: the
        ORIGINAL wrapper stores R1/R2 through the runtime outptr and the
        ORIGINAL caller stores the low word into the original global.
        """
        outptr = uc.reg_read(UC_ARM_REG_R0)
        process_handle = uc.reg_read(UC_ARM_REG_R1)
        info_type = uc.reg_read(UC_ARM_REG_R2)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        # Observation only: what the caller's out buffer holds at the svc. If
        # the HLE wrote it, this read (taken before any register write) would
        # already show the answer; it is read, never written.
        outptr_before = self._read_u32s(uc, outptr, 2)
        # The kernel answered exactly the request the guest made; a mismatch
        # would mean a host-side re-interpretation of the inputs.
        if (result['process_handle'] != process_handle
                or result['info_type'] != info_type):
            self.stop('process_info_failclosed',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op,
                       'insn_id': None, 'mode': mode,
                       'svc_immediate': num, 'reason': 'input_mismatch',
                       'process_handle_r1': process_handle,
                       'info_type_r2': info_type,
                       'answered_process_handle': result['process_handle'],
                       'answered_info_type': result['info_type'],
                       'detail': ('the answered request is not the guest R1/R2 request '
                                  'seen at the svc')})
            return
        low = result['low'] & 0xFFFFFFFF
        high = result['high'] & 0xFFFFFFFF
        for reg_id, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2),
                                 (result['result'], low, high), strict=True):
            uc.reg_write(reg_id, value & 0xFFFFFFFF)
        next_pc = addr + insn_size
        uc.reg_write(UC_ARM_REG_PC, next_pc)
        regs_after = {name: uc.reg_read(rid)
                      for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs_after['pc'] = next_pc
        # The runtime output pointer is the one the guest put in R0; the two
        # answer words and the original global the caller consumes are
        # registered so the engine's mem hook can capture the real guest
        # stores. Nothing here writes memory.
        watches = [
            {'address': outptr, 'buffer': 'wrapper_outptr',
             'field': 'low_word', 'offset': 0, 'expected_value': low,
             'writer': 'original wrapper `str r1,[r3]` at wrapper_pc+12',
             'captures': []},
            {'address': outptr + 4, 'buffer': 'wrapper_outptr',
             'field': 'high_word', 'offset': 4, 'expected_value': high,
             'writer': 'original wrapper `str r2,[r3,#4]` at wrapper_pc+16',
             'captures': []},
            {'address': GLOBAL_PROCESS_INFO_LINEAR_OFFSET_ADDR,
             'buffer': 'caller_global', 'field': 'low_word', 'offset': 0,
             'expected_value': low,
             'writer': ('original caller `str r0,[r1,#4]` at 0x12baac, r1 = literal '
                        '0x00d612d8'),
             'captures': []},
        ]
        watch_boot.prepare(self, uc, 'GetProcessInfo', addr, watches)
        self.process_info_store_watches.extend(watches)
        if self.kernel is None or self.kernel.process_state is None:
            raise LoaderError('internal: GetProcessInfo handled without a process state')
        ps_record = self.kernel.process_state.as_record()
        rec = {
            'svc_number': hex(num) if num is not None else None,
            'name': 'GetProcessInfo',
            'contract': ('libctru svc.s:311-318 / svc.h:715 and the original wrapper '
                         'at 0x12c254: R0 = caller out buffer, R1 = process handle, '
                         'R2 = info type; kernel returns R0=Result, R1=low word, '
                         'R2=high word (azahar svc.cpp:207/1975-1977, type 20 = '
                         'LINEAR_BASE_ADDR_OFFSET)'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'outptr_r0_at_svc': outptr,
            'process_handle_r1': process_handle,
            'info_type_r2': info_type,
            'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
            'outptr_before_at_svc': outptr_before,
            'registers_before': regs_before,
            'registers_after': regs_after,
            'result': result['result'],
            'low_word': low,
            'high_word': high,
            'process_state_source': {
                'raw_descriptor': ps_record['raw_descriptor'],
                'descriptor_index': ps_record['descriptor_index'],
                'descriptor_offset': ps_record['descriptor_offset'],
                'kernel_version': ps_record['kernel_version'],
                'linear_base': ps_record['linear_base'],
                'linear_base_rule': ps_record['linear_base_rule'],
                'fcram_paddr': ps_record['fcram_paddr'],
                'offset_u32': ps_record['offset_u32'],
                'offset_high_word_note': ps_record['offset_high_word_note'],
            },
            'store_watches': watches,
            'note': ('HLE wrote R0/R1/R2 only (no guest memory write); the two stores '
                     'into the runtime outptr and the low-word store into the original '
                     'global are performed by the original guest instructions'),
        }
        self.process_info.append(rec)
        self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                            'kind': 'svc_handled', 'insn': 'svc', 'op_str': op,
                            'svc': num, 'process_handle': process_handle,
                            'info_type': info_type, 'low_word': low,
                            'high_word': high, 'mode': mode, 'inferred': False})

    # -- SVC 0x2D ConnectToPort: guest-name read + session connect ----------
    def _execute_connect_to_port(self, uc, addr, op, num, result, mode, raw,
                                 insn_size, name_info) -> None:
        """Execute the HLE ConnectToPort (SVC 0x2D) in-VM.

        ABI (libctru svc.s:329-335 + the ORIGINAL wrapper bytes at 0x12def8):
        the wrapper has already executed `str r0,[sp,#-4]!`, so R0 still holds
        the caller's out-handle pointer while R1 is the port-name VAddr. The
        kernel returns R0=Result and R1=session handle; the HLE writes those two
        registers ONLY and never touches guest memory. The ORIGINAL wrapper's
        `str r1,[r2]` at 0x12df04 stores the handle through the caller's pointer.
        """
        outptr = uc.reg_read(UC_ARM_REG_R0)
        name_addr = uc.reg_read(UC_ARM_REG_R1)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        if name_info is None or not name_info.get('ok'):
            raise LoaderError('internal: ConnectToPort handled without a validated name')
        if name_info['name'] != result['port_name'] or name_info['address'] != hex(name_addr):
            self.stop('srv_connect_failclosed',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op,
                       'insn_id': None, 'mode': mode, 'svc_immediate': num,
                       'reason': 'name_input_mismatch',
                       'answered_port_name': result['port_name'],
                       'validated_name': name_info.get('name'),
                       'name_ptr_r1': hex(name_addr),
                       'validated_name_address': name_info.get('address'),
                       'detail': ('the port name this kernel connected is not the name '
                                  'validated from the guest R1 pointer seen at the svc')})
            return
        # Registers ONLY: the original wrapper performs the store-through.
        uc.reg_write(UC_ARM_REG_R0, result['result'])
        uc.reg_write(UC_ARM_REG_R1, result['handle'])
        next_pc = addr + insn_size
        uc.reg_write(UC_ARM_REG_PC, next_pc)
        regs_after = {name: uc.reg_read(rid)
                      for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs_after['pc'] = next_pc
        session = result['session']
        port = result['port']
        # Watch the REAL guest stores: the wrapper's `str r1,[r2]` through the
        # runtime outptr, and (when that pointer is not itself the original
        # global) the caller's store into 0x00d41084.
        self.watched_stores[outptr] = {
            'address': outptr,
            'label': 'wrapper_store_through_outptr',
            'writer': ('original wrapper `str r1,[r2]` at 0x12df04, r2 = the outptr the '
                       'caller passed in R0'),
            'expected_handle': result['handle'], 'captures': []}
        outptr_is_global = outptr == GLOBAL_SRV_SESSION_HANDLE_ADDR
        if not outptr_is_global:
            self.watched_stores[GLOBAL_SRV_SESSION_HANDLE_ADDR] = {
                'address': GLOBAL_SRV_SESSION_HANDLE_ADDR,
                'label': 'caller_store_to_global',
                'writer': 'original caller store into 0x00d41084',
                'expected_handle': result['handle'], 'captures': []}
        watches = [self.watched_stores[outptr]]
        if not outptr_is_global:
            watches.append(self.watched_stores[GLOBAL_SRV_SESSION_HANDLE_ADDR])
        watch_boot.prepare(self, uc, 'ConnectToPort', addr, watches)
        rec = {
            'svc_number': hex(num),
            'name': 'ConnectToPort',
            'contract': ('libctru svc.s:329-335 / svc.h:755 `Result '
                         'svcConnectToPort(volatile Handle* out, const char* portName)` '
                         'and the original wrapper at 0x12def8: guest R0 = out-handle '
                         'pointer, guest R1 = port-name VAddr; kernel returns R0=Result, '
                         'R1=session handle'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'outptr_r0_at_svc': outptr,
            'outptr_is_original_global_0xd41084': outptr_is_global,
            'name_ptr_r1_at_svc': name_addr,
            'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
            'port_name': result['port_name'],
            'name_read': name_info,
            'registers_before': regs_before,
            'registers_after': regs_after,
            'result': result['result'],
            'handle': result['handle'],
            'session': session.as_record(),
            'session_id': session.session_id,
            'server_session_id': session.server_session.session_id,
            'owner_process': dict(session.owner),
            'port_at_connect': port.as_record(),
            'active_sessions_at_connect': port.active_sessions,
            'max_sessions': port.max_sessions,
            'max_sessions_source': port.max_sessions_source,
            'store_watches': watches,
            'note': ('HLE wrote R0=Result and R1=session handle only (no guest memory '
                     'write); the handle is bound to the real ClientSession object, and '
                     'the ORIGINAL wrapper instructions after the svc perform the store '
                     'through the caller outptr'),
        }
        self.srv_connects.append(rec)
        self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                            'kind': 'svc_handled', 'insn': 'svc', 'op_str': op,
                            'svc': num, 'handle': result['handle'],
                            'port_name': result['port_name'],
                            'session_id': session.session_id, 'mode': mode,
                            'inferred': False})

    # -- SVC 0x37 GetThreadId: the pseudo-current-thread handle ----------
    def _execute_get_thread_id(self, uc, addr, op, num, result, mode, raw,
                               insn_size) -> None:
        """Execute the HLE GetThreadId (SVC 0x37) for this one request.

        ABI (libctru svc.s:373-380 + the ORIGINAL wrapper bytes at 0x12d6b4):
        the wrapper has already executed `str r0,[sp,#-4]!`, so R0 still holds
        the caller's output pointer while R1 is the thread handle. The kernel
        returns R0=Result and R1=thread id; this HLE writes those two registers
        ONLY and never touches guest memory. The ORIGINAL wrapper's
        `str r1,[r2]` at 0x12d6c0 stores the id through the runtime outptr and
        the ORIGINAL caller's `str r0,[r4,#0x38]` at 0x12b1a4 stores it into the
        caller's own field; both are registered as watches and only an observed
        engine write of the expected value counts.
        """
        outptr = uc.reg_read(UC_ARM_REG_R0)
        handle = uc.reg_read(UC_ARM_REG_R1)
        r4_at_svc = uc.reg_read(UC_ARM_REG_R4)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        caller_field = (r4_at_svc + CALLER_THREAD_ID_FIELD_OFFSET) & 0xFFFFFFFF
        if result['thread_handle'] != handle:
            # The kernel answered a different handle than the one the guest put
            # in R1: a host-side re-interpretation, so stop instead of lying.
            self.stop('thread_id_failclosed',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op,
                       'insn_id': None, 'mode': mode, 'svc_immediate': num,
                       'reason': 'input_mismatch',
                       'thread_handle_r1': handle,
                       'answered_thread_handle': result['thread_handle'],
                       'detail': ('the answered thread handle is not the guest R1 '
                                  'handle seen at the svc')})
            return
        thread_id = result['thread_id'] & 0xFFFFFFFF
        for reg_id, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1),
                                 (result['result'], thread_id), strict=True):
            uc.reg_write(reg_id, value & 0xFFFFFFFF)
        next_pc = addr + insn_size
        uc.reg_write(UC_ARM_REG_PC, next_pc)
        regs_after = {name: uc.reg_read(rid)
                      for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs_after['pc'] = next_pc
        ts = result['thread_state']
        # Register the two REAL guest stores. Nothing here writes memory: the
        # mem hook only records what the engine saw the guest store.
        watches = [
            {'address': outptr, 'buffer': 'wrapper_outptr', 'field': 'thread_id',
             'offset': 0, 'expected_value': thread_id,
             'writer': ('original wrapper `str r1,[r2]` at 0x12d6c0, r2 = the outptr '
                        'the caller passed in R0'),
             'captures': []},
            {'address': caller_field, 'buffer': 'caller_field_r4_plus_0x38',
             'field': 'thread_id', 'offset': CALLER_THREAD_ID_FIELD_OFFSET,
             'expected_value': thread_id,
             'writer': ('original caller `str r0,[r4,#0x38]` at 0x12b1a4, r4 = the '
                        'live R4 at the svc (the address is derived from that '
                        'register, not from a host constant)'),
             'captures': []},
        ]
        watch_boot.prepare(self, uc, 'GetThreadId', addr, watches)
        self.thread_id_store_watches.extend(watches)
        rec = {
            'svc_number': hex(num),
            'name': 'GetThreadId',
            'contract': ('libctru svc.s:373-380 / svc.h:913 `Result '
                         'svcGetThreadId(u32 *out, Handle handle)` and the original '
                         'wrapper at 0x12d6b4: guest R0 = caller out pointer (a '
                         'residue the kernel does not read), guest R1 = thread '
                         'handle; kernel returns R0=Result, R1=u32 thread id'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'outptr_r0_at_svc': outptr,
            'outptr_before_at_svc': self._read_u32s(uc, outptr, 1),
            'thread_handle_r1_at_svc': handle,
            'thread_handle_is_pseudo_current': handle == kernel_3ds.CUR_THREAD_HANDLE,
            'thread_handle_resolution': result.get('resolution', 'pseudo current ThreadState'),
            'r4_at_svc': r4_at_svc,
            'caller_field_address': caller_field,
            'caller_field_offset_from_r4': CALLER_THREAD_ID_FIELD_OFFSET,
            'caller_field_before_at_svc': self._read_u32s(uc, caller_field, 1),
            'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
            'registers_before': regs_before,
            'registers_after': regs_after,
            'result': result['result'],
            'thread_id': thread_id,
            'pseudo_resolved_to': {
                'object': 'ThreadState (Kernel3DS.thread_state)',
                'thread_id': ts.thread_id,
                'slot_index': ts.slot_index,
                'slot_base': ts.slot_base,
                'provenance': ('the pseudo-handle names the ONE thread this host '
                               'kernel carries, not a HandleTable entry; the id is '
                               'the value allocated on that ThreadState at creation'),
            },
            'thread_id_provenance': ts.thread_id_provenance,
            'store_watches': watches,
            'note': ('HLE wrote R0=Result and R1=thread id only (no guest memory '
                     'write); the store into the runtime outptr and the store into '
                     'the caller field are performed by the ORIGINAL guest '
                     'instructions after the svc'),
        }
        self.thread_id_calls.append(rec)
        self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                            'kind': 'svc_handled', 'insn': 'svc', 'op_str': op,
                            'svc': num, 'thread_handle': handle,
                            'thread_id': thread_id, 'mode': mode,
                            'inferred': False})

    def _license_values_write(self, uc, values_dst: int, size: int) -> dict:
        """May the kernel write ``size`` bytes at ``values_dst`` as an s64 reply?

        The 0x3A reply is the ONE direct guest-memory write of this round, so
        it is licensed explicitly before it lands: the whole extent must be a
        mapped, WRITABLE VMA of this run's model (never a free gap), it must
        not be the read-only CONFIG_MEMORY page or a code (RX) region, it must
        fit the ARM32 address space, and if it falls on the TLS page it must be
        the main thread's ALLOCATED slot (a kernel write may initialize a
        previously-unknown TLS byte, but never a byte of an unallocated slot).
        Returns an ``ok`` record; the caller writes only when ok.
        """
        kernel = self.kernel
        if kernel is None:
            return {'ok': False, 'reason': 'no_kernel',
                    'detail': 'no guest kernel is attached; nothing can be licensed'}
        if values_dst is None:
            return {'ok': False, 'reason': 'no_destination',
                    'detail': 'no values destination was supplied'}
        if size <= 0 or size > 8:
            return {'ok': False, 'reason': 'bad_size', 'size': size,
                    'detail': f'the reply extent of {size} bytes is not a legal s64 span'}
        if values_dst + size > 0xFFFFFFFF:
            return {'ok': False, 'reason': 'arm32_overflow', 'address': values_dst,
                    'size': size, 'detail': ('the write extent overflows the ARM32 '
                                             'address space')}
        mm = kernel.memory_map
        if mm is None or not mm.finalized:
            return {'ok': False, 'reason': 'no_memory_map', 'address': values_dst,
                    'detail': 'no VMA model is attached; refusing to write an unproven address'}
        res = mm.resolve(values_dst)
        if not res['ok'] or res['is_free_gap']:
            return {'ok': False, 'reason': 'not_mapped', 'address': values_dst,
                    'vma': res.get('vma'), 'detail': 'the destination is not a mapped VMA'}
        sm = kernel.system_memory_state
        if sm is not None and sm.covers(values_dst, size) != 'outside':
            return {'ok': False, 'reason': 'config_page_readonly', 'address': values_dst,
                    'detail': ('the destination is the read-only CONFIG_MEMORY page; a '
                               'kernel reply is never written there')}
        if not (res['perm'] & kernel_3ds.VMA_PERM_WRITE):
            return {'ok': False, 'reason': 'not_writable', 'address': values_dst,
                    'perm': res['perm'], 'state': res['state'],
                    'state_name': res.get('state_name'), 'vma': res.get('vma'),
                    'detail': ('the destination VMA is not writable (a code RX or '
                               'read-only region); the kernel reply is not written there')}
        if values_dst + size > res['end']:
            return {'ok': False, 'reason': 'crosses_vma', 'address': values_dst,
                    'size': size, 'vma_end': res['end'], 'vma': res.get('vma'),
                    'detail': ('the write extent leaves the containing VMA; a single '
                               'reply word must not straddle two regions')}
        ts = kernel.tls_owner(values_dst, size) or kernel.thread_state
        if ts is not None:
            cov = ts.covers(values_dst, size)
            if cov == 'slot_plus_other':
                return {'ok': False, 'reason': 'tls_unallocated_slot', 'address': values_dst,
                        'detail': ('the destination crosses into other slots of the '
                                   'TLS page, which this guest kernel never allocated')}
            if cov == 'slot':
                # A kernel reply MAY initialize previously-unknown TLS bytes; the
                # write marks exactly the bytes it wrote (see record_kernel_write).
                pass
        return {'ok': True, 'address': values_dst, 'size': size,
                'perm': res['perm'], 'state': res['state'], 'state_name': res.get('state_name'),
                'vma': res.get('vma')}

    def _execute_get_resource_limit(self, uc, addr, op, num, result, mode, raw,
                                    insn_size) -> None:
        """Execute the HLE GetResourceLimit (SVC 0x38) for this one request.

        ABI (libctru svc.s:384-391 + the ORIGINAL wrapper bytes at 0x127f6c):
        the wrapper has already executed `str r0,[sp,#-4]!`, so R0 still holds
        the caller's out-handle pointer while R1 is the process handle. The
        kernel returns R0=Result and R1=new query handle; this HLE writes those
        two registers ONLY and never touches guest memory. The ORIGINAL
        wrapper's `str r1,[r2]` at 0x127f78 stores the handle through the
        runtime outptr and is registered as a watch (only an observed engine
        write of the expected handle counts).
        """
        outptr = uc.reg_read(UC_ARM_REG_R0)
        process_handle = uc.reg_read(UC_ARM_REG_R1)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        if result['process_handle'] != process_handle:
            self.stop('resource_limit_failclosed',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op,
                       'insn_id': None, 'mode': mode, 'svc_immediate': num,
                       'reason': 'input_mismatch', 'process_handle_r1': process_handle,
                       'answered_process_handle': result['process_handle'],
                       'detail': ('the answered process handle is not the guest R1 '
                                  'handle seen at the svc')})
            return
        new_handle = result['handle'] & 0xFFFFFFFF
        for reg_id, value in zip((UC_ARM_REG_R0, UC_ARM_REG_R1),
                                 (result['result'], new_handle), strict=True):
            uc.reg_write(reg_id, value & 0xFFFFFFFF)
        next_pc = addr + insn_size
        uc.reg_write(UC_ARM_REG_PC, next_pc)
        regs_after = {name: uc.reg_read(rid)
                      for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs_after['pc'] = next_pc
        backing = result['backing']
        watch = {
            'address': outptr, 'buffer': 'wrapper_outptr', 'field': 'query_handle',
            'offset': 0, 'expected_value': new_handle,
            'writer': ('original wrapper `str r1,[r2]` at 0x127f78, r2 = the '
                       'outptr the caller passed in R0'),
            'captures': [],
        }
        watch_boot.prepare(self, uc, 'GetResourceLimit', addr, [watch])
        self.resource_store_watches.extend([watch])
        rec = {
            'svc_number': hex(num),
            'name': 'GetResourceLimit',
            'contract': ('libctru svc.s:384-391 `svcGetResourceLimit(Handle* '
                         'resourceLimit, Handle process)` and the original wrapper '
                         'at 0x127f6c: guest R0 = caller out-handle pointer (a '
                         'residue the kernel does not read), guest R1 = process '
                         'handle; kernel returns R0=Result, R1=new query handle'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'outptr_r0_at_svc': outptr,
            'process_handle_r1_at_svc': process_handle,
            'process_handle_is_pseudo_current': process_handle == kernel_3ds.CUR_PROCESS_HANDLE,
            'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
            'registers_before': regs_before,
            'registers_after': regs_after,
            'result': result['result'],
            'new_query_handle': new_handle,
            'category': result['category'],
            'category_name': result['category_name'],
            'backing': {**backing.as_record(),
                         'category_exheader': backing.category_exheader},
            'store_watches': [watch],
            'note': ('HLE wrote R0=Result and R1=query handle only (no guest '
                     'memory write); the store through the runtime outptr is '
                     'performed by the ORIGINAL guest wrapper. Each 0x38 mints a '
                     'new query handle to the SAME shared backing; the charges '
                     'are never reset'),
        }
        self.resource_calls.append(rec)
        self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                            'kind': 'svc_handled', 'insn': 'svc', 'op_str': op,
                            'svc': num, 'process_handle': process_handle,
                            'new_query_handle': new_handle, 'mode': mode,
                            'inferred': False})

    def _execute_get_resource_limit_current_values(self, uc, addr, op, num,
                                                   result, mode, raw, insn_size) -> None:
        """Execute the HLE GetResourceLimitCurrentValues (SVC 0x3A) for this one request.

        ABI (libctru svc.s:393-401 + the ORIGINAL getter at 0x127d38): the
        getter has loaded the query handle into R1, the name id into the
        stack array R2 points at (sp+0xc), the count 1 into R3 and the values
        destination (sp) into R0. The kernel returns R0=Result and writes the
        Commit s64 into the caller's values array -- the ONE direct
        guest-memory write of this round, licensed before it lands. The
        ORIGINAL getter's `ldr r0,[sp]` reads the low word back and is
        registered as a read watch.
        """
        values_dst = uc.reg_read(UC_ARM_REG_R0)
        rsrc_handle = uc.reg_read(UC_ARM_REG_R1)
        names_ptr = uc.reg_read(UC_ARM_REG_R2)
        rcount = uc.reg_read(UC_ARM_REG_R3)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        if result['handle'] != rsrc_handle or result['count'] != rcount:
            self.stop('resource_limit_failclosed',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op,
                       'insn_id': None, 'mode': mode, 'svc_immediate': num,
                       'reason': 'input_mismatch', 'resource_handle_r1': rsrc_handle,
                       'count_r3': rcount,
                       'answered_handle': result['handle'],
                       'answered_count': result['count'],
                       'detail': ('the answered handle/count is not the guest R1/R3 '
                                  'request seen at the svc')})
            return
        commit_value = result['commit_value'] & 0xFFFFFFFFFFFFFFFF
        license = self._license_values_write(uc, values_dst, 8)
        if not license['ok']:
            self.stop('resource_limit_failclosed',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op,
                       'insn_id': None, 'mode': mode, 'svc_immediate': num,
                       'reason': 'values_write_not_licensed',
                       'values_dst_r0': values_dst, 'license': license,
                       'detail': ('the Commit s64 could not be written to the guest '
                                  'values destination; nothing is written and no '
                                  'Result is returned')})
            return
        raw8 = commit_value.to_bytes(8, 'little')
        uc.mem_write(values_dst, raw8)
        if self.kernel is not None and self.kernel.thread_state is not None:
            ts = self.kernel.tls_owner(values_dst, 8) or self.kernel.thread_state
            if ts.covers(values_dst, 8) == 'slot':
                ts.record_kernel_write(values_dst, 8, 'resource_commit_reply', pc=addr)
        uc.reg_write(UC_ARM_REG_R0, result['result'] & 0xFFFFFFFF)
        next_pc = addr + insn_size
        uc.reg_write(UC_ARM_REG_PC, next_pc)
        regs_after = {name: uc.reg_read(rid)
                      for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs_after['pc'] = next_pc
        read_watch = {
            'base': values_dst, 'size': 4, 'field': 'commit_low_word',
            'expected_value': commit_value & 0xFFFFFFFF,
            'captures': [],
        }
        watch_boot.prepare_resource_read(self, uc, addr, read_watch)
        self.resource_read_watches.extend([read_watch])
        rec = {
            'svc_number': hex(num),
            'name': 'GetResourceLimitCurrentValues',
            'contract': ('libctru svc.s:393-401 `svcGetResourceLimitCurrentValues(s64* '
                         'values, Handle resourceLimit, u32* names, u32 count)` and the '
                         'original getter at 0x127d38: guest R0 = values dst, R1 = '
                         'resource handle, R2 = names pointer, R3 = count; kernel '
                         'returns R0=Result and writes each value as an s64'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'values_dst_r0_at_svc': values_dst,
            'resource_handle_r1_at_svc': rsrc_handle,
            'names_ptr_r2_at_svc': names_ptr,
            'count_r3_at_svc': rcount,
            'names': result['names'],
            'name_id': result['name_id'],
            'queried_name': result['name'],
            'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
            'registers_before': regs_before,
            'registers_after': regs_after,
            'result': result['result'],
            'commit_value': commit_value,
            'commit_value_bytes': commit_value,
            'commit_value_hex': f'0x{commit_value:08x}',
            'commit_raw_8_bytes_le': raw8.hex(),
            'values_write_license': license,
            'read_watches': [read_watch],
            'note': ('HLE wrote R0=Result and the 8-byte Commit s64 into the guest '
                     'values array (the one direct memory write of this round, '
                     'licensed before it landed); the ORIGINAL getter reads the low '
                     'word back with `ldr r0,[sp]`'),
        }
        self.resource_value_calls.append(rec)
        self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                            'kind': 'svc_handled', 'insn': 'svc', 'op_str': op,
                            'svc': num, 'resource_handle': rsrc_handle,
                            'name_id': result['name_id'], 'count': rcount,
                            'commit_value': commit_value, 'mode': mode,
                            'inferred': False})

    def _execute_close_handle(self, uc, addr, op, num, result, mode, raw,
                              insn_size) -> None:
        """Execute the HLE CloseHandle (SVC 0x23) for this one request.

        ABI (libctru svc.s:303-308 + the ORIGINAL getter at 0x127d4c): the
        getter loads the query handle into R0 and the kernel returns R0=Result.
        This HLE writes that register ONLY. Closing drops the query reference;
        the category backing and its Commit charges survive (the close does not
        clear the ledger).
        """
        closed_handle = uc.reg_read(UC_ARM_REG_R0)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        if result['handle'] != closed_handle:
            self.stop('resource_limit_failclosed',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op,
                       'insn_id': None, 'mode': mode, 'svc_immediate': num,
                       'reason': 'input_mismatch', 'handle_r0': closed_handle,
                       'answered_handle': result['handle'],
                       'detail': ('the answered handle is not the guest R0 handle '
                                  'seen at the svc')})
            return
        uc.reg_write(UC_ARM_REG_R0, result['result'] & 0xFFFFFFFF)
        next_pc = addr + insn_size
        uc.reg_write(UC_ARM_REG_PC, next_pc)
        regs_after = {name: uc.reg_read(rid)
                      for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs_after['pc'] = next_pc
        backing = result['backing']
        rec = {
            'svc_number': hex(num),
            'name': 'CloseHandle',
            'contract': ('libctru svc.s:303-308 `svcClose(Handle handle)` and the '
                         'original getter at 0x127d4c: guest R0 = the handle to '
                         'close; kernel returns R0=Result'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'handle_r0_at_svc': closed_handle,
            'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
            'registers_before': regs_before,
            'registers_after': regs_after,
            'result': result['result'],
            'backing': backing.as_record(),
            'backing_survives_close': result['backing_survives'],
            'commit_unchanged': result['commit_unchanged'],
            'commit_value_before_close': result['commit_value_before'],
            'commit_value_after_close': result['commit_value_after'],
            'note': ('HLE wrote R0=Result only (no guest memory write); closing the '
                     'query handle drops that reference while the per-category '
                     'backing and its Commit charges survive'),
        }
        self.resource_close_calls.append(rec)
        self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                            'kind': 'svc_handled', 'insn': 'svc', 'op_str': op,
                            'svc': num, 'handle': closed_handle, 'mode': mode,
                            'inferred': False})

    def _capture_ipc_request_and_stop(self, uc, addr, raw, op, num, mode,
                                      insn_size) -> None:
        """Capture the FIRST SendSyncRequest (SVC 0x32) request, then stop.

        Nothing is answered: the request is read from the caller thread's TLS
        command buffer (TLS+0x80, 0x100 bytes), its IPC header is decoded with
        the reference bitfields, and only the declared normal/translate words the
        guest actually initialized are captured. The reply is NOT produced, and
        no success is implied.
        """
        kernel = self.kernel
        handle_at_svc = uc.reg_read(UC_ARM_REG_R0)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        rec = {
            'svc_number': hex(num),
            'name': 'SendSyncRequest',
            'contract': ('libctru svc.s `SendSyncRequest(Handle session)`: R0 = the '
                         'session handle, no other register input; the request lives in '
                         "the calling thread's TLS+0x80 command buffer (3dbrew "
                         'Thread_Local_Storage; 0x100 bytes = azahar '
                         'src/core/hle/ipc.h:15 COMMAND_BUFFER_LENGTH)'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
            'session_handle_r0': handle_at_svc,
            'registers_before': regs_before,
            'implemented': False,
            'reply_sent': False,
            'reply': {'sent': False,
                      'note': ('no reply is written to the command buffer and no success '
                               'is implied; the srv: service object implements no '
                               'command this round')},
        }
        base_detail = {'pc': addr, 'file_off': self.file_off(addr), 'bytes': raw.hex(),
                       'mnemonic': 'svc', 'op_str': op, 'mode': mode,
                       'svc_immediate': num}

        def fail(reason: str, detail: str, extra: dict | None = None) -> None:
            rec['reason'] = reason
            rec['detail'] = detail
            if extra:
                rec.update(extra)
            self.srv_ipc_request = rec
            self.stop('srv_ipc_failclosed',
                      {**base_detail, 'reason': reason, 'detail': detail,
                       'session_handle_r0': handle_at_svc,
                       'ipc_request': rec})

        session = kernel.handles.lookup(handle_at_svc) if (kernel is not None
                                                           and kernel.handles is not None) else None
        is_client_session = isinstance(session, kernel_3ds.ClientSession)
        rec['session_lookup'] = self._ipc_session_lookup(handle_at_svc, session)
        if not is_client_session:
            fail('unknown_session_handle',
                 ('R0 is not an open ClientSession handle of this process; refusing to '
                  'parse or answer an IPC request on an unknown handle'))
            return
        # Count the request on the real object BEFORE snapshotting it, so the
        # capture record's session view includes the request it describes.
        session.requests_seen += 1
        rec['session'] = session.as_record()
        read = self._read_ipc_request(uc, session)
        rec.update(read['record'])
        if not read['ok']:
            fail(read['reason'], read['detail'], read.get('extra'))
            return
        self.srv_ipc_request = rec
        self.stop('srv_ipc_unimplemented',
                  {**base_detail, 'reason': 'no_command_implemented',
                   'session_handle_r0': handle_at_svc,
                   'session_id': session.session_id,
                   'command_buffer': rec['command_buffer'],
                   'header': rec['header'],
                   'declared_span': rec['declared_span'],
                   'normal_params': rec['normal_params'],
                   'translate_params': rec['translate_params'],
                   'reply_sent': False,
                   'detail': ('the request was CAPTURED from the TLS command buffer but '
                              'not interpreted and NOT answered: the srv: service '
                              'object implements no command, so there is no reply and '
                              'no implicit success')})

    # -- srv: IPC protocol: snapshot + the ONE answered command ------------
    def _ipc_session_lookup(self, handle: int, session) -> dict:
        """Describe how SVC 0x32's R0 resolved (an object, never an integer)."""
        return {
            'handle': handle,
            'found': session is not None,
            'object_type': getattr(session, 'type', None),
            'is_client_session': isinstance(session, kernel_3ds.ClientSession),
            'closed': bool(getattr(session, 'closed', False)),
            'port_name': getattr(session, 'port_name', None),
            'note': ('the handle must resolve to an OPEN ClientSession object of this '
                     'process; a bare integer, a closed session or any other object '
                     'type is refused'),
        }

    def _tls_provenance(self, ts) -> dict:
        """The TLS known-byte provenance, split by writer."""
        rec = ts.as_record()
        return {key: rec[key] for key in (
            'initialized_bytes', 'initialized_range_bytes',
            'kernel_written_bytes', 'kernel_written_range_bytes',
            'known_bytes', 'known_range_bytes')}

    def _client_pid_placeholder(self, uc, ts) -> dict | None:
        """The client's CallingPid placeholder word (command buffer +0x8).

        Reported as it really is at the end of the run: an unknown byte range
        stays unknown and is never returned as zero, and the host kernel never
        writes it (the translated request exists only in the server-side view).
        """
        if ts is None or self.notification_calls or self.service_handle_calls or self.apt_lock_calls:
            # After cmd2 the same scratch cell held a shared-handle descriptor,
            # not a PID write. Cmd1's frozen reply snapshot remains authoritative.
            return None
        addr = ts.slot_base + kernel_3ds.IPC_COMMAND_BUFFER_OFFSET + 8
        guest = ts.is_guest_written(addr, 4)
        known = ts.is_initialized(addr, 4)
        value = None
        if known:
            try:
                value = struct.unpack('<I', bytes(uc.mem_read(addr, 4)))[0]
            except UcError:
                known = False
        return {
            'address': hex(addr),
            'command_buffer_offset': '0x8',
            'guest_written': guest,
            'known': known,
            'value': hex(value) if value is not None else None,
            'written_by_host_kernel': False,
            'used_as_caller_pid': False,
            'note': ('this word is the client placeholder for the kernel-supplied '
                     'CallingPid (libctru include/3ds/ipc.h:63-67). It is NOT read '
                     'as a PID and NOT written back: the translated request uses the '
                     'session owner identity. `known` False means the guest never '
                     'wrote it -- engine zeros are not content'),
        }

    def _command_buffer_at_run_end(self, uc, ts) -> dict | None:
        """Read the command buffer as far as it is known content, at run end.

        The read stops at the first unknown byte, so the reply words show up
        while an untouched placeholder cell stays honestly unknown.
        """
        if ts is None:
            return None
        buf = ts.slot_base + kernel_3ds.IPC_COMMAND_BUFFER_OFFSET
        if self.apt_lock_calls:
            snapshot = service_handles_boot.command_buffer_snapshot(self, uc, ts)
            snapshot['source'] = 'current IPC scratch, not frozen24B GetLock COPY reply or historical PID/SM descriptor'
            return snapshot
        if self.service_handle_calls:
            return service_handles_boot.command_buffer_snapshot(self, uc, ts)
        if self.notification_calls:
            return notification_boot.command_buffer_snapshot(self, uc, ts)
        span = 12
        res = self._read_tls_initialized_bytes(uc, buf, span)
        return {
            'address': hex(buf),
            'requested_bytes': span,
            'captured_bytes': res.get('captured_bytes'),
            'captured_hex': res.get('captured_hex'),
            'initialized_mask': res.get('initialized_mask'),
            'first_unknown_offset': res.get('first_unknown_offset'),
            'source': ('uc.mem_read after the TLS mask check (host read, no engine '
                       'hook); unknown bytes are reported, never zero-filled'),
        }

    def _read_ipc_request(self, uc, session) -> dict:
        """Read the IPC request from this thread's TLS command buffer.

        Pure observation: nothing is marked initialized, nothing is written, and
        the read stops at the first byte the guest never wrote (an unknown word
        is reported unknown and is NEVER treated as zero). Returns the flat
        capture record plus, when the read succeeded, a pure
        :class:`srv_ipc.RequestSnapshot` for the ONE command entry point.
        """
        kernel = self.kernel
        ts = kernel.thread_state if kernel is not None else None
        rec: dict = {}
        if ts is None:
            return {'ok': False, 'reason': 'no_tls_command_buffer',
                    'detail': ('no TLS block is allocated for this guest thread, so '
                               'there is no command buffer to read'),
                    'record': rec, 'snapshot': None}
        buf = ts.slot_base + kernel_3ds.IPC_COMMAND_BUFFER_OFFSET
        rec['command_buffer'] = {
            'address': hex(buf),
            'tls_slot_base': hex(ts.slot_base),
            'offset': hex(kernel_3ds.IPC_COMMAND_BUFFER_OFFSET),
            'span_limit': kernel_3ds.IPC_COMMAND_BUFFER_SPAN,
            'source': ('3dbrew Thread_Local_Storage: IPC command buffer at TLS+0x80, '
                       '0x100 bytes (azahar src/core/hle/ipc.h:15 '
                       'COMMAND_BUFFER_LENGTH = 0x100/4 words)'),
        }
        hdr = self._read_tls_initialized_bytes(uc, buf, 4)
        rec['header_read'] = hdr
        if not hdr['ok']:
            return {'ok': False, 'reason': 'uninitialized_command_header',
                    'detail': ('the 4-byte command header is not fully guest-initialized; '
                               'it is reported unknown and is NOT treated as zero, so no '
                               'header is decoded and no reply is produced'),
                    'extra': {'initialized_mask': hdr.get('initialized_mask')},
                    'record': rec, 'snapshot': None}
        header = struct.unpack('<I', bytes.fromhex(hdr['captured_hex']))[0]
        translate_words = header & 0x3F
        normal_words = (header >> 6) & 0x3F
        command_id = (header >> 16) & 0xFFFF
        rec['header'] = {
            'raw_hex': hdr['captured_hex'],
            'value': hex(header),
            'command_id': command_id,
            'normal_params_words': normal_words,
            'translate_params_words': translate_words,
            'initialized_mask': hdr['initialized_mask'],
            'bitfield_source': ('azahar src/core/hle/ipc.h:42-47 `union Header { u32 raw; '
                                'BitField<0,6> translate_params_size; '
                                'BitField<6,6> normal_params_size; '
                                'BitField<16,16> command_id; }`'),
        }
        declared = 4 + 4 * normal_words + 4 * translate_words
        rec['declared_span'] = {'bytes': declared,
                                'limit': kernel_3ds.IPC_COMMAND_BUFFER_SPAN,
                                'within_limit': declared <= kernel_3ds.IPC_COMMAND_BUFFER_SPAN}
        if declared > kernel_3ds.IPC_COMMAND_BUFFER_SPAN:
            return {'ok': False, 'reason': 'declared_span_exceeds_command_buffer',
                    'detail': (f'the header declares {declared} bytes of '
                               f'header+parameters, past the '
                               f'{kernel_3ds.IPC_COMMAND_BUFFER_SPAN:#x}-byte TLS '
                               'command buffer'),
                    'record': rec, 'snapshot': None}
        normal_addr = buf + 4
        translate_addr = normal_addr + 4 * normal_words
        rec['normal_params'] = self._capture_ipc_words(uc, normal_addr, normal_words,
                                                      'normal')
        rec['translate_params'] = self._capture_ipc_words(uc, translate_addr,
                                                         translate_words, 'translate')
        snapshot = srv_ipc.RequestSnapshot(
            command_buffer=buf,
            span_limit=kernel_3ds.IPC_COMMAND_BUFFER_SPAN,
            header=srv_ipc.IpcWord('header', 0, buf, True, header),
            normal_words=self._snapshot_ipc_words('normal', normal_addr, normal_words,
                                                  rec['normal_params']),
            translate_words=self._snapshot_ipc_words('translate', translate_addr,
                                                     translate_words,
                                                     rec['translate_params']),
            capture_note=('read from the ORIGINAL guest TLS command buffer after the '
                          'TLS initialized-mask check; a word whose bytes the guest '
                          'never wrote stays unknown and is not read'))
        rec['snapshot'] = snapshot.as_record()
        return {'ok': True, 'reason': None, 'detail': None, 'record': rec,
                'snapshot': snapshot}

    def _snapshot_ipc_words(self, section: str, addr: int, count: int,
                            capture: dict) -> tuple:
        """Turn one captured section into IpcWord records (unknown = no value)."""
        words = []
        for i in range(count):
            waddr = addr + 4 * i
            if i < capture['captured_words']:
                value = int(capture['words'][i]['value'], 16)
                words.append(srv_ipc.IpcWord(section, i, waddr, True, value))
            else:
                words.append(srv_ipc.IpcWord(section, i, waddr, False, None))
        return tuple(words)

    def _handle_send_sync_request(self, uc, addr, raw, op, num, mode,
                                  insn_size) -> None:
        """SVC 0x32 in an opted-in ``srv_protocol`` run: answer command 1 only.

        The request is snapshotted from the guest TLS command buffer (the SAME
        reader the capture-only path uses), handed to the kernel's one command
        entry point, and either answered in place -- the reply is written into
        the command buffer as real guest memory, the transport Result is R0=0 and
        execution CONTINUES past the svc -- or the run stops fail-closed with the
        original scene and NO reply.
        """
        kernel = self.kernel
        if kernel is None:
            raise LoaderError('internal: SVC 0x32 handled without a guest kernel')
        handle_at_svc = uc.reg_read(UC_ARM_REG_R0)
        regs_before = {name: uc.reg_read(rid)
                       for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        base_detail = {'pc': addr, 'file_off': self.file_off(addr), 'bytes': raw.hex(),
                       'mnemonic': 'svc', 'op_str': op, 'mode': mode,
                       'svc_immediate': num}
        session = (kernel.handles.lookup(handle_at_svc)
                   if kernel.handles is not None else None)
        is_client_session = isinstance(session, kernel_3ds.ClientSession)
        rec = {
            'svc_number': hex(num),
            'name': 'SendSyncRequest',
            'contract': ('libctru svc.s `SendSyncRequest(Handle session)`: R0 = the '
                         'session handle; the request lives in the calling thread\'s '
                         'TLS+0x80 command buffer. R0 returns the kernel TRANSPORT '
                         'Result; the service Result is the reply word in the command '
                         'buffer and is read by the original caller'),
            'mode': mode,
            'pc': addr,
            'file_off': self.file_off(addr),
            'opcode': raw.hex(),
            'op_str': op,
            'insn_size': insn_size,
            'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
            'session_handle_r0': handle_at_svc,
            'registers_before': regs_before,
            'implemented_commands': kernel.service_endpoint_identity(session)['implemented_commands'],
            'endpoint_service': kernel.service_endpoint_identity(session)['service_name'],
            'session_lookup': self._ipc_session_lookup(handle_at_svc, session),
        }
        read: dict = {'ok': False, 'reason': 'unknown_session_handle',
                      'detail': ('R0 is not an open ClientSession handle of this '
                                 'process; refusing to parse or answer an IPC '
                                 'request on an unknown handle'),
                      'record': {}, 'snapshot': None, 'extra': None}
        if is_client_session:
            # Count the request on the real object before snapshotting it, and
            # record the session's bound PID BEFORE the kernel answers (the
            # kernel binds it as part of answering).
            session.requests_seen += 1
            rec['bound_pid_before'] = hex(session.server_session.bound_pid)
            rec['session'] = session.as_record()
            read = self._read_ipc_request(uc, session)
            rec.update(read['record'])
        # Whatever the handle resolved to is handed to the kernel: a non-session
        # object is refused BY KIND there (never silently treated as "unknown").
        if is_client_session and not read['ok']:
            # The capture itself failed (uninitialized header / oversize span):
            # report that cause, which is more precise than a 'missing snapshot'
            # refusal, and count it once.
            if (rec['endpoint_service'] == 'APT:A' and kernel.service_handles != 'none'
                    and isinstance(session.server_session.port.server_backend,
                                   kernel_3ds.APTServerService)):
                answer = kernel.refuse_apt_request(session, None)
                answer.reason, answer.detail = read['reason'], read['detail']
            elif (rec['endpoint_service'] == kernel_3ds.ndm_service_3ds.SERVICE_NAME
                    and isinstance(session.server_session.port.server_backend,
                                   kernel_3ds.NdmUserBackend)):
                # The SAME fail-closed NDM route as a well-formed request: an
                # unreadable NDM business request still creates no reply/state.
                answer = kernel.refuse_ndm_request(session, None)
                answer.reason, answer.detail = read['reason'], read['detail']
            else:
                answer = kernel.refuse_send_sync_request(read['reason'], read['detail'])
        else:
            answer = kernel.answer_send_sync_request(session, read['snapshot'], uc)
        rec['reply_sent'] = False
        if not answer.ok:
            reason = answer.reason
            rec['reason'] = reason
            rec['detail'] = answer.detail
            if read.get('extra'):
                rec.update(read['extra'])
            if answer.decision is not None:
                rec['decision'] = answer.decision.record
            if answer.failclosed is not None:
                rec['service_failure'] = answer.failclosed
            rec['session_pid_bound_after'] = (
                hex(session.server_session.bound_pid) if is_client_session else None)
            self.srv_ipc_request = rec
            self.srv_ipc_stop_detail = {
                **base_detail,
                'reason': reason,
                'detail': answer.detail,
                'session_handle_r0': handle_at_svc,
                'session_id': (session.session_id if is_client_session else None),
                'session_lookup': rec['session_lookup'],
                'session': (session.as_record() if is_client_session else None),
                'implemented_commands': rec['implemented_commands'],
                'service_name': rec['endpoint_service'],
                'known_command_label': (answer.failclosed or {}).get('known_command_label'),
                'source_reason': (answer.failclosed or {}).get('source_reason'),
                'command_buffer': rec.get('command_buffer'),
                'header': rec.get('header'),
                'declared_span': rec.get('declared_span'),
                'normal_params': rec.get('normal_params'),
                'translate_params': rec.get('translate_params'),
                'snapshot': rec.get('snapshot'),
                'ipc_request': rec,
                'reply_sent': False,
                'server_session_bound_pid': (
                    hex(session.server_session.bound_pid)
                    if is_client_session else None),
                'note': ('no reply was written and no success is implied: this host '
                         'answers only implemented_commands and refuses '
                         'everything else fail-closed instead of inventing an error '
                         'or a success Result'),
            }
            if (isinstance(answer.failclosed, dict)
                    and answer.failclosed.get('fs_user_internal_error') is True):
                # A host-side FsUserCommandHandler defect (exception, illegal
                # decision or a readonly-contract violation). It is NOT a guest
                # or platform boundary: the handler state was restored (or its
                # restoration is honestly unknown), no reply and no Result were
                # written, and this is a TOOL ERROR (exit 2). The pinned 34
                # PLATFORM_STOPS and the pinned test are untouched.
                self.srv_ipc_stop_detail['fs_user_internal_error'] = True
                self.srv_ipc_stop_detail['fs_user_state_restored'] = (
                    answer.failclosed.get('fs_user_state_restored'))
                self.srv_ipc_stop_detail['fs_user_state_mutated'] = (
                    answer.failclosed.get('fs_user_state_mutated'))
                self.stop('fs_user_service_internal_error', self.srv_ipc_stop_detail)
                return
            self.stop('srv_ipc_failclosed', self.srv_ipc_stop_detail)
            return
        if getattr(answer, 'fs_user_registration', None) is not None:
            # Typed fs:USER InitializeWithSdkVersion (0x861): read-only hook proof
            # now, the ONE per-session program_id write / 8B reply / CPU return
            # outside emu_start (fs_registration_boot) if and only if it verifies.
            import fs_registration_boot
            fs_registration_boot.request(self, uc, addr, raw, mode, insn_size, rec,
                                         answer, session)
            return
        if getattr(answer, 'fs_user_priority', None) is not None:
            # Typed fs:USER SetPriority (0x862): read-only hook proof now, the ONE
            # shared FS-service-object priority write / 8B reply / CPU return outside
            # emu_start (fs_priority_boot) if and only if it verifies.
            fs_priority_boot.request(self, uc, addr, raw, mode, insn_size, rec,
                                     answer, session)
            return
        if answer.ndm_override is not None:
            # Deferred stopped-engine host-state-only transaction: the read-only
            # hook proof now, the real daemon-state write / reply / CPU commit
            # outside emu_start (ndm_daemons_boot).
            import ndm_daemons_boot
            ndm_daemons_boot.request(self, uc, addr, raw, mode, insn_size, rec,
                                     answer, session)
            return
        if answer.apt_init is not None:
            apt_init_boot.answer_initialize(self, uc, addr, raw, mode, insn_size, rec, answer, session)
            return
        if answer.apt_screen_capture is not None:
            apt_screen_capture_boot.request(self, uc, addr, raw, mode, insn_size,
                                            rec, answer, session)
            return
        if answer.apt_lock is not None:
            apt_lock_boot.answer_get_lock(self, uc, addr, raw, mode, insn_size, rec, answer, session)
            return
        if answer.apt_glance is not None:
            # Default-off (kernel.apt_parameters): only an explicit glance-wakeup run
            # ever prepares this typed plan. The commit owns the request-seen vs
            # completion counter split exactly once.
            apt_glance_runner.answer_glance(self, uc, addr, raw, mode, insn_size,
                                            rec, answer, session)
            return
        if answer.apt_target_platform is not None:
            # Deferred stopped-engine transaction: the read-only hook proof now,
            # the real 12B reply / provider state / CPU commit outside emu_start.
            apt_target_platform_boot.request(self, uc, addr, raw, mode, insn_size,
                                             rec, answer, session)
            return
        if answer.service_handle is not None:
            if fs_service_boot.is_fs_user_plan(kernel, answer.service_handle):
                # Deferred stopped-engine transaction: the read-only hook proof now,
                # the real connect/handle/MOVE/CPU commit outside emu_start.
                fs_service_boot.request(self, uc, addr, raw, mode, insn_size, rec,
                                        answer, session)
                return
            if ndm_service_boot.is_ndm_service_plan(kernel, answer.service_handle):
                # Deferred stopped-engine transaction: the read-only hook proof now,
                # the real connect/handle/reply/CPU commit outside emu_start.
                ndm_service_boot.request(self, uc, addr, raw, mode, insn_size, rec,
                                         answer, session)
                return
            service_handles_boot.answer_get_service(self, uc, addr, raw, mode, insn_size, rec, answer, session)
            return
        if answer.notification is not None:
            notification_boot.answer_notification(self, uc, addr, raw, mode, insn_size, rec, answer, session)
            return
        self._execute_ipc_reply(uc, addr, raw, op, num, mode, insn_size, rec,
                                answer, session)

    def _execute_ipc_reply(self, uc, addr, raw, op, num, mode, insn_size, rec,
                           answer, session) -> None:
        """Write the ONE reply into the client command buffer and continue.

        Only the bytes of the reply plan are written (8 bytes: the reply header
        and the service Result word). They are marked as KERNEL-written bytes --
        a provenance disjoint from the guest-written mask -- so the original
        caller can read them while every other uninitialized TLS byte stays
        unknown. The server-side translated request is NOT written anywhere: the
        client's PID placeholder keeps its own (possibly unknown) state.
        """
        kernel = self.kernel
        if kernel is None or kernel.thread_state is None:
            raise LoaderError('internal: IPC reply without a TLS block')
        ts = kernel.thread_state
        decision = answer.decision
        if decision is None or decision.reply is None:
            raise LoaderError('internal: IPC reply without a reply plan')
        plan = decision.reply
        provenance_before = self._tls_provenance(ts)
        uc.mem_write(plan.address, plan.payload)
        marked = ts.record_kernel_write(
            plan.address, plan.byte_length,
            reason='srv: RegisterClient reply (0x00010040 / 0)', pc=addr)
        provenance_after = self._tls_provenance(ts)
        # The transport Result of the SVC is a REGISTER answer, independent of
        # the service Result word above: 0 here means "the request was
        # delivered", never "the service said success".
        uc.reg_write(UC_ARM_REG_R0, 0)
        uc.reg_write(UC_ARM_REG_PC, addr + insn_size)
        regs_after = {name: uc.reg_read(rid)
                      for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        # Watch the ORIGINAL client's own read of the reply words. The host does
        # not consume the reply for it: the read is observed, not emulated.
        watch = {'base': plan.address, 'size': plan.byte_length, 'captures': []}
        watch_boot.prepare_reply_read(self, uc, addr, watch)
        self.reply_read_watches.append(watch)
        rec.update({
            'reply_sent': True,
            'implemented': True,
            'transport_result': 0,
            'transport_result_note': ('SVC 0x32 returns the kernel TRANSPORT Result in '
                                      'R0 (written by this host kernel, as the real '
                                      'kernel does); the SERVICE Result is the reply '
                                      'word in the command buffer, read by the '
                                      'original caller -- the host does not consume '
                                      'it on the guest\'s behalf'),
            'reply': {**plan.as_record(),
                      'written_to_guest_memory': True,
                      'kernel_written_bytes_marked': marked,
                      'service_result_is_a_guest_read': True},
            'decision': decision.record,
            'translated_request': decision.record.get('translated_request'),
            'bound_pid_after': hex(session.server_session.bound_pid),
            'pid_bindings': session.server_session.pid_bindings,
            'client_placeholder': decision.record.get('placeholder'),
            'client_pid_placeholder_written_by_host': False,
            'client_pid_placeholder_address': (
                hex(plan.address + 8) if plan.byte_length == 8 else None),
            'client_pid_placeholder_still_unknown_after_reply': (
                not ts.is_initialized(plan.address + 8, 4)
                if plan.byte_length == 8 else None),
            'tls_provenance': {'before': provenance_before, 'after': provenance_after},
            'registers_after': regs_after,
            'session': session.as_record(),
            'read_watch': watch,
        })
        self.srv_ipc_request = rec
        self.srv_ipc_requests.append(rec)
        self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                            'kind': 'svc_handled', 'insn': 'svc', 'op_str': op,
                            'svc': num, 'ipc_command_id': srv_ipc.SRV_COMMAND_REGISTER_CLIENT,
                            'ipc_reply_sent': True, 'bound_pid': answer.bound_pid,
                            'mode': mode, 'inferred': False})

    def _decode_load_destination(self, uc, pc: int) -> dict | None:
        """Decode the load instruction at ``pc`` and name its destination reg.

        Used only to attribute the reply-word read to the register the ORIGINAL
        instruction writes: the value itself is never synthesized, and a decode
        that is not a simple single-register load returns None.
        """
        try:
            raw = bytes(uc.mem_read(pc, 4))
        except UcError:
            return None
        cpsr = self._cpsr_now()
        md = self.thumb_md if ((cpsr >> 5) & 1) else self.arm_md
        try:
            ins = next(md.disasm(raw, pc))
        except StopIteration:
            return None
        if not ins.operands or ins.operands[0].type != CS_OP_REG:
            return None
        rid = CAPSTONE_TO_UC_REG.get(ins.operands[0].reg)
        if rid is None:
            return None
        name = REG_NAMES[REG_IDS.index(rid)]
        return {'mnemonic': ins.mnemonic, 'op_str': ins.op_str,
                'destination_register': name}

    def _capture_reply_read(self, uc, addr: int, size: int) -> None:
        """Record the ORIGINAL client's own read of a kernel reply word.

        This is pure observation: the value is read back from guest memory (a
        read does not modify it) and the destination registers are captured at
        the NEXT instruction, so the report shows the caller actually consumed
        the reply -- the host never consumes it on the guest's behalf.
        """
        # Newest watch first: a repeated legal command installs a new watch for
        # the same addresses, and its read belongs to THAT reply.
        for watch in reversed(self.reply_read_watches):
            base, span = watch['base'], watch['size']
            if not (base <= addr and addr + size <= base + span):
                continue
            pc = uc.reg_read(UC_ARM_REG_PC)
            if not self.watch_scope.eligible(watch, uc, pc, size):
                continue
            capture = {
                'pc': pc,
                'file_off': self.file_off(pc),
                'address': hex(addr),
                'size': size,
                'word_index_in_reply': (addr - base) // 4,
                'value': (struct.unpack('<I', bytes(uc.mem_read(addr, 4)))[0]
                          if size == 4 else None),
                'value_source': ('read back from guest memory at the same address the '
                                 'CPU read; a read does not modify memory'),
                'instruction': self._decode_load_destination(uc, pc),
                'registers_before': {name: uc.reg_read(rid)
                                     for name, rid in zip(REG_NAMES, REG_IDS,
                                                          strict=True)},
                'producer': ('the ORIGINAL guest instruction at this PC (the engine\'s '
                             'own read hook); the host did not read or consume the '
                             'reply for the guest'),
            }
            capture['instruction_bytes'] = watch_boot.read(uc, pc,
                len(bytes.fromhex(watch['expected_instruction_bytes'])) if watch.get('expected_instruction_bytes') else 4).hex()
            if not watch['writer_verified']:
                capture['producer'] = 'bounded generic native read; original reply-reader scope unverified'
            self.watch_scope.record(watch, capture)
            self._pending_reply_read = capture
            return

    def _close_pending_reply_read(self, uc, at_pc: int | None = None,
                                  reason: str = 'next_instruction') -> None:
        """Attach the CPU's post-read register state to the reply read."""
        capture = self._pending_reply_read
        if capture is None:
            return
        self._pending_reply_read = None
        regs = {name: uc.reg_read(rid)
                for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        value = capture['value']
        instr = capture.get('instruction') or {}
        dest = instr.get('destination_register')
        holders = [name for name, rid in zip(REG_NAMES, REG_IDS, strict=True)
                   if value is not None and regs[name] == value]
        capture['observed_closed_at'] = reason
        capture['pc_at_close'] = at_pc
        capture['registers_after'] = regs
        capture['destination_register'] = dest
        capture['destination_value_after'] = regs.get(dest) if dest else None
        capture['destination_holds_the_read_value'] = (
            bool(dest) and value is not None and regs.get(dest) == value)
        capture['registers_holding_value'] = holders
        capture['note'] = ('verified original reply reader: ' if capture.get('writer_verified')
                           else 'generic native load; original reply reader NOT confirmed: ') + ('the load consumed the word: '
                           'the read fired at this PC/address and the decoded '
                           'destination register holds the read value at the next '
                           'instruction. The host neither read nor consumed the '
                           'reply for the guest')

    def _guest_byte_readable(self, addr: int) -> tuple:
        """Is this ONE guest byte readable by the kernel in this host model?

        ``uc.mem_read`` does NOT fire the engine's guest hooks, so the checks
        the CPU access path relies on have to be made explicitly here:
          * the address must be inside the VMA window and in a mapped, READABLE,
            non-free-gap VMA of the model built from the REAL engine mappings;
          * if it falls inside the TLS page, it must belong to the main thread's
            ALLOCATED slot and be KNOWN there -- known = written by the guest
            OR written by a real host kernel reply (the union mask, exactly
            what the CPU read path uses); a kernel read must not launder a
            byte that is neither into a validated port name;
          * if it falls on the read-only CONFIG_MEMORY page (system profile
            active), it must be one of the bytes the kernel initialization
            marked known; any other byte is refused here -- BEFORE
            ``uc.mem_read`` is called -- so an engine zero can never be served
            by a host read, mirroring the CPU read guard's known-byte mask.
        Returns ``(ok, reason, detail)``.
        """
        kernel = self.kernel
        if kernel is None:
            return (False, 'no_kernel', {'detail': 'no guest kernel is attached'})
        mm = kernel.memory_map
        ts = kernel.tls_owner(addr, 1) or kernel.thread_state
        if mm is None:
            return (False, 'no_memory_map',
                    {'detail': 'no VMA model is attached to this guest kernel'})
        res = mm.resolve(addr)
        if (not res['ok'] or res['is_free_gap']
                or not (res['perm'] & kernel_3ds.VMA_PERM_READ)):
            return (False, 'not_mapped_readable',
                    {'address': hex(addr), 'vma': res.get('vma'),
                     'resolve_reason': res.get('reason'),
                     'detail': ('the byte is not in a mapped, readable VMA of this '
                                'host kernel; it is not read')})
        if ts is not None:
            cov = ts.covers(addr, 1)
            if cov == 'slot' and not ts.is_initialized(addr, 1):
                return (False, 'tls_uninitialized',
                        {'address': hex(addr), 'tls_offset': addr - ts.slot_base,
                         'detail': ('the byte is in the main thread\'s TLS slot but is '
                                    'neither guest-written nor written by a host '
                                    'kernel reply; engine zeros are not known '
                                    'content')})
            if cov == 'slot_plus_other':
                return (False, 'tls_unallocated_slot',
                        {'address': hex(addr), 'tls_offset': addr - ts.slot_base,
                         'detail': ('the byte is in another slot of the TLS page, which '
                                    'this guest kernel never allocated')})
        sm = kernel.system_memory_state
        if sm is not None and sm.covers(addr, 1) != 'outside':
            ok, unknown = sm.guard_read(addr, 1)
            if not ok:
                return (False, 'config_memory_unknown_read',
                        {'address': hex(addr),
                         'page': hex(system_3ds.CONFIG_MEMORY_VADDR),
                         'unknown_bytes': [hex(a) for a in unknown],
                         'detail': ('the byte is on the read-only CONFIG_MEMORY page '
                                    'but the kernel initialization never marked it '
                                    'known; the same mask the CPU read guard uses '
                                    'applies to this host read, so it is refused '
                                    'before uc.mem_read is called and no engine '
                                    'zero is served')})
        return (True, None, None)

    def _read_port_name_from_guest(self, uc, addr: int | None) -> dict:
        """Read the SVC 0x2D port name from GUEST MEMORY, byte by byte.

        Rule (azahar svc.cpp:644-646): at most 11 characters plus the NUL; the
        12th byte is examined only to detect an over-long name. Each byte is
        validated (mapped/readable VMA + TLS initialized mask) BEFORE it is read,
        one byte at a time, so a legal NUL in the last byte of a mapped page is
        never refused by a 12-byte read that would cross into an unreadable page.
        """
        rec = {
            'address': hex(addr) if addr is not None else None,
            'max_length': kernel_3ds.PORT_NAME_MAX_LENGTH,
            'max_bytes_examined': kernel_3ds.PORT_NAME_MAX_LENGTH + 1,
            'rule': ('azahar src/core/hle/kernel/svc.cpp:644 PortNameMaxLength = 11: '
                     'ReadCString(name, 11+1) then `R_UNLESS(port_name.size() <= 11, '
                     'ResultPortNameTooLong)`'),
        }
        if addr is None:
            return {**rec, 'ok': False, 'reason': 'missing_name_pointer'}
        if addr + kernel_3ds.PORT_NAME_MAX_LENGTH + 1 > 0x1_0000_0000:
            return {**rec, 'ok': False, 'reason': 'address_overflow',
                    'detail': 'the 12-byte name window would overflow the u32 address space'}
        raw = bytearray()
        checked = []
        for i in range(kernel_3ds.PORT_NAME_MAX_LENGTH + 1):
            a = addr + i
            ok, reason, detail = self._guest_byte_readable(a)
            if not ok:
                return {**rec, 'ok': False, 'reason': reason,
                        'failing_byte_offset': i,
                        'bytes_examined': checked, 'detail': detail}
            try:
                b = bytes(uc.mem_read(a, 1))[0]
            except UcError:
                return {**rec, 'ok': False, 'reason': 'mem_read_failed',
                        'failing_byte_offset': i, 'bytes_examined': checked}
            checked.append({'offset': i, 'address': hex(a), 'value': hex(b)})
            if b == 0:
                return {**rec, 'ok': True, 'terminated': True, 'length': len(raw),
                        'bytes_hex': bytes(raw).hex(), 'null_terminator_offset': i,
                        'name': raw.decode('latin-1'),
                        'ascii_printable': all(0x20 <= c < 0x7f for c in raw),
                        'bytes_examined': checked,
                        'source': ('each byte read through uc.mem_read from guest memory '
                                   'AFTER the mapped/readable VMA check and the TLS '
                                   'initialized-mask check; the engine read hook does '
                                   'not fire for this host read, which is why both '
                                   'checks are explicit')}
            raw.append(b)
        return {**rec, 'ok': False, 'reason': 'port_name_too_long',
                'bytes_hex': bytes(raw).hex(), 'bytes_examined': checked,
                'detail': (f'{len(raw)} non-NUL bytes in the 12-byte window; the name must '
                           f'terminate within {kernel_3ds.PORT_NAME_MAX_LENGTH} characters')}

    def _read_tls_initialized_bytes(self, uc, addr: int, size: int) -> dict:
        """Read at most ``size`` TLS bytes, ONLY as far as the guest wrote them.

        Bytes the guest never wrote are reported as unknown (mask 0) and are
        never returned as zeros. Nothing is marked initialized here, and nothing
        outside the declared span is read (the TLS mask is never polluted).
        """
        kernel = self.kernel
        ts = (kernel.tls_owner(addr, size) or kernel.thread_state) if kernel is not None else None
        if ts is None:
            return {'ok': False, 'reason': 'no_tls_state', 'initialized_mask': []}
        out = bytearray()
        mask: list = []
        for i in range(size):
            a = addr + i
            cov = ts.covers(a, 1)
            if cov != 'slot':
                return {'ok': False, 'reason': 'outside_tls_slot', 'offset': i,
                        'address': hex(a),
                        'initialized_mask': mask + [0] * (size - i),
                        'captured_hex': out.hex(),
                        'detail': 'the byte is not inside the main thread TLS slot'}
            off = a - ts.slot_base
            if not ts.initialized[off]:
                return {'ok': False, 'reason': 'uninitialized_bytes', 'offset': i,
                        'requested': size, 'captured_bytes': len(out),
                        'captured_hex': out.hex(),
                        'initialized_mask': mask + [0] + [None] * (size - i - 1),
                        'first_unknown_offset': i,
                        'detail': ('the guest never wrote this byte; it is reported '
                                   'unknown and never as zero')}
            ok, reason, detail = self._guest_byte_readable(a)
            if not ok:
                return {'ok': False, 'reason': reason, 'offset': i,
                        'requested': size, 'captured_bytes': len(out),
                        'captured_hex': out.hex(),
                        'initialized_mask': mask + [0] * (size - i), 'detail': detail}
            try:
                b = bytes(uc.mem_read(a, 1))[0]
            except UcError:
                return {'ok': False, 'reason': 'mem_read_failed', 'offset': i,
                        'requested': size, 'captured_bytes': len(out),
                        'captured_hex': out.hex(),
                        'initialized_mask': mask + [0] * (size - i)}
            out.append(b)
            mask.append(1)
        return {'ok': True, 'requested': size, 'captured_bytes': len(out),
                'captured_hex': out.hex(), 'initialized_mask': mask,
                'first_unknown_offset': None, 'reason': None}

    def _read_resource_names(self, uc, names_ptr: int, count: int) -> dict:
        """Read the SVC 0x3A name array from GUEST MEMORY, byte by byte.

        Each u32 name is four little-endian bytes, and EVERY byte is guarded by
        :meth:`_guest_byte_readable` before the engine read (``uc.mem_read``
        does not fire the guest hooks, so the mapped/readable + TLS + config
        known-byte checks must be made explicitly). A byte that is not mapped
        and readable, or that sits on an unknown TLS/config byte, refuses the
        whole read. ``count`` is the guest R3; an implausible count (negative or
        over the 32-name ceiling) is malformed and refused before any byte is
        read. Returns an ``ok`` record carrying the name ids (never zeros for
        unread bytes).
        """
        if not isinstance(count, int) or count < 0 or count > 32:
            return {'ok': False, 'reason': 'implausible_count', 'names_ptr': names_ptr,
                    'count': count, 'names': [],
                    'detail': ('the guest count is not a small non-negative name-array '
                               'length; no names are read and no value is written')}
        names: list[int] = []
        for i in range(count):
            base = names_ptr + 4 * i
            for off in range(4):
                a = base + off
                ok, reason, detail = self._guest_byte_readable(a)
                if not ok:
                    return {'ok': False, 'reason': reason, 'names_ptr': names_ptr,
                            'count': count, 'names': names, 'first_unknown_name': i,
                            'detail': detail}
            try:
                word = struct.unpack('<I', bytes(uc.mem_read(base, 4)))[0]
            except (UcError, struct.error):
                return {'ok': False, 'reason': 'mem_read_failed', 'names_ptr': names_ptr,
                        'count': count, 'names': names, 'first_unknown_name': i,
                        'detail': 'the engine could not read the name word'}
            names.append(word)
        return {'ok': True, 'names_ptr': names_ptr, 'count': count, 'names': names,
                'reason': None}

    def _capture_ipc_words(self, uc, addr: int, count: int, section: str) -> dict:
        """Capture the DECLARED IPC words of one section, word by word.

        Capture stops at the first word containing a byte the guest never wrote;
        the remaining declared words are recorded as unknown, never as zeros.
        """
        words = []
        for i in range(count):
            waddr = addr + 4 * i
            r = self._read_tls_initialized_bytes(uc, waddr, 4)
            if not r['ok']:
                return {'section': section, 'declared_words': count,
                        'captured_words': len(words), 'words': words,
                        'stopped_at_word': i, 'reason': r['reason'],
                        'initialized_mask_at_stop': r.get('initialized_mask'),
                        'unknown_words': count - len(words),
                        'note': ('the remaining declared words were NOT read and are NOT '
                                 'treated as zero')}
            words.append({'word_index': i, 'address': hex(waddr),
                          'value': hex(struct.unpack('<I', bytes.fromhex(r['captured_hex']))[0]),
                          'raw_hex': r['captured_hex']})
        return {'section': section, 'declared_words': count,
                'captured_words': len(words), 'words': words,
                'stopped_at_word': None, 'reason': None}

    def _snapshot_query_buffers(self, uc, rec: dict, at_file_off) -> None:
        """Observation-only readback of the MemInfo/PageInfo buffers the
        original wrapper just stored into (never a write)."""
        rec['readback_after_wrapper_stores'] = {
            'meminfo': self._read_u32s(uc, rec['meminfo_outptr_r0'], 4),
            'pageinfo': self._read_u32s(uc, rec['pageinfo_outptr_r1'], 1),
            'read_at_file_off': at_file_off,
            'provenance': ('read back from guest memory at the instruction after the '
                           'wrapper\'s fifth store (the mem hook fires before a store '
                           'completes); the HLE never wrote these bytes'),
        }

    def _read_u32s(self, uc, addr: int, count: int) -> list[int] | None:
        """Read observation-only u32 words from guest memory (None if the
        address is not readable -- never maps it, never writes it)."""
        try:
            data = bytes(uc.mem_read(addr, 4 * count))
        except (UcError, TypeError, ValueError):
            return None
        return list(struct.unpack(f'<{count}I', data))

    def _summarize_store_watches(self, watches: list[dict] | None = None) -> list:
        """Summarize the real guest stores expected at the registered buffer
        words.

        A store counts only when the engine's mem hook saw a write of the
        expected value at the exact word; otherwise it is reported as not
        observed (never fabricated with a host write)."""
        out = []
        for w in (self.query_store_watches if watches is None else watches):
            caps = w['captures']
            matching = [c for c in caps if c.get('matches_expected') and c.get('writer_verified')]
            out.append({
                'address': w['address'], 'buffer': w['buffer'], 'field': w['field'],
                'offset': w['offset'], 'expected_value': w['expected_value'],
                'store_observed': bool(matching),
                'matching_store': matching[0] if matching else None,
                'all_captures': caps,
                'watch_scope': {k: w.get(k) for k in ('expected_pc', 'expected_instruction_bytes', 'capture_limit', 'closed', 'closed_reason', 'total_accesses', 'rejected_pc_accesses')},
                'note': ('the original guest wrapper stored the expected value here'
                          if matching else
                          'NO verified scoped store matched: same-value writes '
                          'by another PC or an unknown caller do not confirm '
                          'the original wrapper'),
            })
        return out

    def _summarize_watched_stores(self, watches: list[dict] | None = None) -> list:
        """Summarize the REAL guest stores into the addresses registered by the
        HLE service. A store is confirmed only if the engine's mem hook observed
        a write of the expected handle value at that address (i.e. the original
        guest code performed it). If no such store is observed, it is reported
        as NOT reached -- never fabricated with a host write.

        ``watches`` selects a subset of the registered stores (the ConnectToPort
        records summarize only their own); the default is all of them."""
        out = []
        items = (self.watched_stores.items() if watches is None
                 else [(w['address'], w) for w in watches])
        for addr, w in items:
            caps = w['captures']
            matching = [c for c in caps if c.get('matches_expected') and c.get('writer_verified')]
            out.append({
                'address': addr,
                'label': w['label'],
                'expected_handle': w['expected_handle'],
                'store_observed': bool(matching),
                'matching_store': matching[0] if matching else None,
                'all_captures': caps,
                'watch_scope': {k: w.get(k) for k in ('expected_pc', 'expected_instruction_bytes', 'capture_limit', 'closed', 'closed_reason', 'total_accesses', 'rejected_pc_accesses')},
                'note': ('the original guest code stored the expected handle at this address'
                          if matching else
                          'NO verified scoped handle store matched; unrelated '
                          'same-value writes do not confirm the original wrapper'),
            })
        return out

    def _close_pending_mrc(self, uc) -> None:
        """Record the CPU-produced destination value of the whitelisted MRC.

        The destination register is read from the engine's own register file at
        the instruction after the MRC -- the host never writes it and never
        skips the instruction. A value differing from the base the kernel
        programmed into TPIDRURO is a real backend fault and stops the run.
        """
        pm = self._pending_mrc
        if pm is None:  # only set by on_code for a whitelisted MRC
            return
        self._pending_mrc = None
        rd = pm['fields']['rd']
        dest_id = REG_IDS[rd]  # r0-r12, sp(13), lr(14)
        value_after = uc.reg_read(dest_id)
        r0_after = uc.reg_read(UC_ARM_REG_R0)
        self._mrc_observation_owner = pm.get('owner')
        self.mrc_executed = {
            'mrc_pc': pm['pc'], 'file_off': pm['file_off'], 'bytes': pm['bytes'],
            'op_str': pm['op_str'], 'insn_id': pm['insn_id'], 'mode': pm['mode'],
            'fields': pm['fields'], 'capstone_operands': pm['capstone_operands'],
            'next_pc': pm['next_pc'],
            'destination_register': REG_NAMES[rd],
            'value_after': value_after,
            'r0_after': r0_after,
            'expected_tls_base': pm['expected'],
            'value_matches_tls_base': value_after == pm['expected'],
            'r0_matches_tls_base': r0_after == pm['expected'],
            'provenance': ('destination register read back from the engine register '
                            'file at the instruction after the MRC: the CPU executed '
                            'the original mrc p15,#0,r0,c13,c0,#3 and produced it; '
                            'the host neither wrote that register nor skipped the '
                            'insn'),
        }
        tls_watch = self.watched_stores.get(TLS_BASE_GLOBAL_ADDR)
        if tls_watch is not None and 'capture_limit' not in tls_watch:
            pattern = bytes.fromhex('700f1dee04109fe5040081e51eff2fe1')
            witness = ((pm['pc'] + 8, bytes.fromhex('040081e5'))
                       if watch_boot.read(uc, pm['pc'], len(pattern)) == pattern else None)
            self.watch_scope.bind(tls_watch, self.count, witness,
                                  (pm['pc'] + 4, pm['pc'] + 16) if witness else None,
                                  key=('TLS global', TLS_BASE_GLOBAL_ADDR))
        if value_after != pm['expected']:
            self.stop('cp15_native_mismatch',
                      {'pc': pm['pc'], 'file_off': pm['file_off'],
                       'bytes': pm['bytes'], 'op_str': pm['op_str'],
                       'insn_id': pm['insn_id'], 'mode': pm['mode'],
                       'destination_register': REG_NAMES[rd],
                       'value_after': value_after, 'expected_tls_base': pm['expected'],
                       'detail': ('CPU-produced MRC destination value differs from '
                                  'the programmed TLS base; native MRC result not '
                                  'trustworthy')})

    # -- hooks ------------------------------------------------------------
    def on_code(self, uc, addr, size, ud) -> None:
        if self.stopped:
            return
        self.count += 1
        if self.glance_observer is not None:
            # A post-commit observation fault is NEVER turned into a rollback: the
            # transaction already committed, so the observer is disabled and the
            # error is recorded for the bounded report.
            try:
                self.glance_observer.on_code(self, uc, addr)
            except Exception as error:  # noqa: BLE001 - committed state is not renegotiated here
                self._glance_observer_error(uc, 'on_code', error, pc=addr)
            if self.stopped:
                return
        tls_read_boot.on_code(self, uc, addr)
        if self.stopped:
            return
        if self.release_transactions:
            import apt_release_boot
            apt_release_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        if self.arbiter_signal_records:
            import arbiter_signal_boot
            arbiter_signal_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        if getattr(self, 'wait_n_block_transactions', None):
            import wait_n_block_boot
            wait_n_block_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        if getattr(self, 'apt_mutex_reacquire_operations', None):
            import apt_mutex_reacquire_boot
            apt_mutex_reacquire_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        if getattr(self, 'apt_screen_capture_calls', None):
            apt_screen_capture_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        if apt_target_platform_boot.active(self):
            apt_target_platform_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        if getattr(self, 'ndm_daemons_records', None):
            import ndm_daemons_boot
            ndm_daemons_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        # ONE shared observer dispatch for BOTH deferred endpoints: engine.observe
        # already iterates every live binding (ndm:u and fs:USER), so calling it
        # twice when both record families exist processed the SAME code hook twice
        # and made the fs:USER witness advance two stages at one hook
        # (``code_hook_counter_not_increasing``).  One call when EITHER family has
        # a record keeps the per-hook counter check intact.
        if (getattr(self, 'ndm_service_records', None)
                or getattr(self, 'fs_user_service_records', None)):
            ndm_service_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        if (getattr(self, 'fs_user_registration_records', None)
                or getattr(self, 'fs_user_priority_records', None)):
            # The fs:USER native witnesses (0x861 and 0x862) share ONE READ-ONLY
            # registry: exactly one call per code hook, never a second dispatch into
            # the shared SM/NDM engine and never a double advance of a binding.
            fs_registration_boot.observe(self, uc, addr, size)
            if self.stopped:
                return
        exclusive_boot.next_instruction(self, addr)
        self.watch_scope.step(addr, self.count)
        if self.kernel is not None and self.kernel.sync_events != 'none':
            event_boot.after_instruction(self, uc, addr)
        if self.handle_calls:
            handle_boot.after_instruction(self, uc, addr)
        if self.mutex_calls:
            mutex_boot.after_instruction(self, uc, addr)
        if self.notification_calls:
            notification_boot.after_instruction(self, uc, addr)
        if self.service_handle_calls:
            service_handles_boot.after_instruction(self, uc, addr)
        if self.apt_init_calls:
            apt_init_boot.after_instruction(self, uc, addr)
        if self.apt_lock_calls:
            apt_lock_boot.after_instruction(self, uc, addr)
        if self.apt_mutex_calls:
            apt_mutex_boot.after_instruction(self, uc, addr)
        if self.clear_event_calls:
            import clear_event_runner
            clear_event_runner.after_instruction(self, uc, addr)
        if self.wait_n_calls:
            import wait_n_runner
            wait_n_runner.after_instruction(self, uc, addr)
        if self._pending_query_readback is not None:
            # The instruction after the wrapper's fifth store is starting, so
            # that store has completed: snapshot the guest buffers now.
            rec = self._pending_query_readback
            self._pending_query_readback = None
            self._snapshot_query_buffers(uc, rec, self.file_off(addr))
        cpsr = self._cpsr_now()
        t_bit = (cpsr >> 5) & 1
        mode = 'thumb' if t_bit else 'arm'
        md = self.thumb_md if t_bit else self.arm_md
        # Close out the previous instruction if it was the whitelisted TPIDRURO
        # MRC: the CPU has now executed it, so the destination register is what
        # the engine's register file actually holds -- read it here, never
        # synthesize it. A mismatch against the programmed base is a real
        # backend fault (stop), never a host-filled register.
        if self._pending_mrc is not None:
            if addr == self._pending_mrc['next_pc']:
                self._close_pending_mrc(uc)
                if self.stopped:
                    return
            else:
                # The instruction after the MRC was never reached (the engine
                # stopped first), so no CPU-produced value is claimed for it.
                self._pending_mrc = None
        thread_boot.observe(self, uc, addr)
        thread_wait_boot.after_instruction(self, uc, addr)
        if self.stopped:
            return
        # Same shape for the original guest VMSR: only when the FP policy is
        # enabled. The next code hook is after the VMSR executed, so FPSCR is
        # read from the CPU there and the change is attributable to the guest's
        # own mov/vmsr -- the host never writes FPSCR.
        if self._pending_vmsr is not None:
            if addr == self._pending_vmsr['next_pc']:
                self._close_pending_vmsr(uc)
            else:
                self._pending_vmsr = None
        # The OPTIONAL reply read (srv protocol only): the instruction after the
        # original client's reply-word load is starting, so its register file now
        # holds the loaded Service Result -- read it here, never synthesize it.
        if self._pending_reply_read is not None:
            self._close_pending_reply_read(uc, at_pc=addr)
        # Same shape for a CONFIG_MEMORY field read (system profile): the
        # instruction after the original guest load of the field is starting,
        # so its register file now holds the loaded field value -- the LDR was
        # executed by the CPU, never by the host.
        if self._pending_config_read is not None:
            self._close_pending_config_read(uc, at_pc=addr)
        # Same shape for the Commit reply-word read (resource-limits policy):
        # the instruction after the original getter's load of the values word is
        # starting, so its register file now holds the loaded low word -- the
        # LDR was executed by the CPU, never by the host.
        if self._pending_resource_read is not None:
            self._close_pending_resource_read(uc, at_pc=addr)
        # Observe the launch state on the very first executed instruction; the
        # report is generated from this read, not from the setup constants.
        if self.first_instruction_observed is None:
            self.first_instruction_observed = {
                'pc': addr,
                'cpsr': cpsr,
                'mode': (cpsr & 0x1F) | (t_bit << 5),
                't_bit': t_bit,
                'sp': uc.reg_read(UC_ARM_REG_SP),
                'lr': uc.reg_read(UC_ARM_REG_LR),
            }
        if self._prev_mode is not None and mode != self._prev_mode:
            self.mode_transitions += 1
        self._prev_mode = mode
        self.mode = mode

        # Fetch exactly the bytes the ENGINE says this instruction occupies.
        # The code hook's `size` is the real executed instruction size, so a
        # Thumb-32 (4 bytes) is never guessed from a 2-byte first half, and a
        # Thumb-16 instruction at the last 2 bytes of a mapped page never reads
        # past the mapping. The decode must agree with the engine's size; a
        # disagreement or an undecodable instruction is a fail-closed stop,
        # never a host-side guess of the second Thumb halfword.
        if size not in (2, 4):
            self.stop('invalid_instruction',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'mode': mode, 'engine_size': size,
                       'detail': 'engine reported an instruction size that is neither 2 nor 4'})
            return
        try:
            raw = bytes(uc.mem_read(addr, size))
        except UcError:
            self.stop('unmapped_access',
                      {'kind': 'fetch', 'addr': addr, 'size': size,
                       'detail': f'{mode} fetch outside mapped memory'})
            return
        try:
            ins = next(md.disasm(raw, addr))
        except StopIteration:
            self.stop('invalid_instruction',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mode': mode, 'engine_size': size,
                       'detail': 'engine-executed bytes are undecodable'})
            return
        if ins.size != size:
            self.stop('invalid_instruction',
                      {'pc': addr, 'file_off': self.file_off(addr),
                       'bytes': raw.hex(), 'mode': mode, 'engine_size': size,
                       'decoded_size': ins.size,
                       'detail': ('the decode length disagrees with the size the engine '
                                  'executed; refusing to guess a Thumb second halfword')})
            return
        raw = bytes(raw[:ins.size])
        self.ring.append({'pc': addr, 'file_off': self.file_off(addr), 'mode': mode,
                          'bytes': raw.hex(), 'size': ins.size, 't_bit': t_bit})

        mn = ins.mnemonic
        # A false-condition ARM instruction executes nothing, so neither an SVC
        # nor a coprocessor transfer under a false condition is a boundary.
        # Thumb instructions have no ARM condition prefix, so they are taken.
        executes = True
        if not t_bit:
            executes = self._arm_condition_true(struct.unpack('<I', raw + b'\x00' * (4 - len(raw)))[0], cpsr)

        if not exclusive_boot.guard(self, uc, addr, raw, mn, bool(t_bit)):
            return
        # Original guest VMSR into FPSCR: observe (do NOT host-execute or
        # rewrite it). Only reached when the FP launch policy licensed VFP;
        # without it the engine raises UC_ERR_INSN_INVALID before this hook's
        # instruction can complete, and the existing fail-closed path reports
        # the unsupported platform instruction.
        if (self.fp_context != 'none' and executes and mn == 'vmsr'
                and 'fpscr' in ins.op_str):
            self._pending_vmsr = {
                'pc': addr, 'file_off': self.file_off(addr), 'bytes': raw.hex(),
                'mnemonic': mn, 'op_str': ins.op_str, 'mode': mode,
                'thread_id': (self.kernel.thread_state.thread_id
                              if self.kernel is not None and self.kernel.thread_state is not None else None),
                'fpscr_before': uc.reg_read(UC_ARM_REG_FPSCR),                'r0_at_vmsr': uc.reg_read(UC_ARM_REG_R0),
                'fpexc_before': uc.reg_read(UC_ARM_REG_FPEXC),
                'cpacr_before': self._fp_state(uc)['cpacr'],
                'next_pc': addr + ins.size,
            }
            return

        if mn == 'svc' and executes:
            op = ins.op_str
            # The SVC number is the instruction's immediate operand (Capstone
            # CS_OP_IMM), not a #0x-only text parse: `svc #2` is decimal and
            # was reported with a None number before this fix.
            num = _svc_immediate(ins)
            svc_inputs = None
            name_info = None
            if (self.kernel is not None
                    and self.kernel.mode in kernel_3ds.Kernel3DS.MEMORY_QUERY_MODES):
                # SVC 0x02 carries its input ADDRESS in R2 (the caller's R0/R1
                # are its output pointers); SVC 0x2B carries the process handle
                # in R1 and the info type in R2. Both are read from the live
                # register file here, never assumed from the caller.
                svc_inputs = {'address': uc.reg_read(UC_ARM_REG_R2),
                              'process': uc.reg_read(UC_ARM_REG_R1),
                              'type': uc.reg_read(UC_ARM_REG_R2)}
            if (self.kernel is not None
                    and self.kernel.mode in kernel_3ds.Kernel3DS.SRV_MODES
                    and num == kernel_3ds.SVC_CONNECT_TO_PORT):
                # SVC 0x2D: guest R1 is the VAddr of the NUL-terminated port
                # name. It is read from GUEST MEMORY here (never from a host
                # constant) after an explicit mapped/readable VMA check and TLS
                # initialized-mask check, because uc.mem_read does not fire the
                # guest hooks. dispatch() stays pure: it receives only the
                # validated name and its metadata.
                name_info = self._read_port_name_from_guest(
                    uc, uc.reg_read(UC_ARM_REG_R1))
                if svc_inputs is None:
                    svc_inputs = {}
                svc_inputs['port_name'] = name_info['name'] if name_info['ok'] else None
                svc_inputs['name_validation'] = name_info
            if (self.kernel is not None
                    and self.kernel.thread_queries == 'current-id'
                    and num == kernel_3ds.SVC_GET_THREAD_ID):
                # SVC 0x37: guest R1 is the thread handle. Read from the live
                # register file here (the kernel never guesses which register
                # held it).
                if svc_inputs is None:
                    svc_inputs = {}
                svc_inputs['thread'] = uc.reg_read(UC_ARM_REG_R1)
            if (self.kernel is not None
                    and self.kernel.resource_limits == 'application-commit'
                    and num == kernel_3ds.SVC_GET_RESOURCE_LIMIT):
                # SVC 0x38: guest R1 is the process handle. Read from the live
                # register file here (the kernel never guesses which register
                # held it).
                if svc_inputs is None:
                    svc_inputs = {}
                svc_inputs['process'] = uc.reg_read(UC_ARM_REG_R1)
            if (self.kernel is not None
                    and self.kernel.resource_limits == 'application-commit'
                    and num == kernel_3ds.SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES):
                # SVC 0x3A: guest R0 = values dst, R1 = resource handle, R2 =
                # names pointer, R3 = count. The name array is read from GUEST
                # MEMORY byte by byte (guarded) here; dispatch() stays pure and
                # receives only the validated names and metadata.
                values_dst = uc.reg_read(UC_ARM_REG_R0)
                rsrc_handle = uc.reg_read(UC_ARM_REG_R1)
                names_ptr = uc.reg_read(UC_ARM_REG_R2)
                rcount = uc.reg_read(UC_ARM_REG_R3)
                names_info = self._read_resource_names(uc, names_ptr, rcount)
                if svc_inputs is None:
                    svc_inputs = {}
                svc_inputs['values'] = values_dst
                svc_inputs['handle'] = rsrc_handle
                svc_inputs['count'] = rcount
                svc_inputs['names'] = names_info['names']
                svc_inputs['names_validation'] = names_info
            if (self.kernel is not None
                    and (self.kernel.resource_limits == 'application-commit' or self.kernel.handle_ops != 'none'
                         or self.kernel.sync_objects != 'none' or self.kernel.sync_events != 'none' or self.kernel.srv_protocol == 'app-notifications')
                    and num == kernel_3ds.SVC_CLOSE_HANDLE):
                # SVC 0x23: guest R0 is the handle to close. Read from the live
                # register file here.
                if svc_inputs is None:
                    svc_inputs = {}
                svc_inputs['handle'] = uc.reg_read(UC_ARM_REG_R0)
            if (self.kernel is not None
                    and self.kernel.memory_control != 'none'
                    and num == kernel_3ds.SVC_CONTROL_MEMORY):
                # SVC 0x01 ControlMemory: guest R0 is the OPERATION word
                # (NOT an output pointer), R1 = addr0, R2 = addr1, R3 =
                # size, R4 = permissions. All five are read from the live
                # register file here (the kernel never guesses which
                # register held which input).
                if svc_inputs is None:
                    svc_inputs = {}
                svc_inputs['op'] = uc.reg_read(UC_ARM_REG_R0)
                svc_inputs['addr0'] = uc.reg_read(UC_ARM_REG_R1)
                svc_inputs['addr1'] = uc.reg_read(UC_ARM_REG_R2)
                svc_inputs['size'] = uc.reg_read(UC_ARM_REG_R3)
                svc_inputs['perms'] = uc.reg_read(UC_ARM_REG_R4)
            if (num == kernel_3ds.SVC_CLOSE_HANDLE and self.kernel is not None
                    and event_boot.is_event_handle(self.kernel, uc.reg_read(UC_ARM_REG_R0))):
                event_boot.request_close(self, uc, addr, raw, mode, ins.size)
                return
            mutex_state_before = None
            if (self.kernel is not None and self.kernel.sync_objects != 'none'
                    and num in (0x13, kernel_3ds.SVC_CLOSE_HANDLE)):
                mutex_state_before = handle_boot.shared_snapshot(self, uc)
                if num == 0x13:
                    if svc_inputs is None:
                        svc_inputs = {}
                    svc_inputs['initial_locked'] = uc.reg_read(UC_ARM_REG_R1)
            if (num == 0x19 and self.event_ops != 'none' and mode == 'arm'
                    and ins.size == 4 and raw == bytes.fromhex('190000ef')):
                import clear_event_runner
                clear_event_runner.request(self, uc, addr, raw, mode)
                return
            if (num == 0x25 and self.wait_n_policy != 'none' and mode == 'arm'
                    and ins.size == 4 and raw == bytes.fromhex('250000ef')):
                import wait_n_runner
                wait_n_runner.request(self, uc, addr, raw, mode, ins.size)
                return
            if (num == 0x22 and self.address_arbitration != 'none'
                    and self.kernel is not None):
                import arbiter_signal_boot
                outcome = arbiter_signal_boot.request(self, uc, addr, raw, mode, ins.size)
                if not outcome['ok']:
                    self.stop('arbiter_signal_request_refused',
                              {**outcome, 'terminal': True, 'pc': addr})
                return
            if num == 0x14 and self.mutex_release in ('apt-single-waiter',
                                                      'apt-transfer-and-owner-release',
                                                      'apt-transfer-owner-primary-cycle'):
                import apt_release_boot
                outcome = apt_release_boot.request(self, uc, addr, raw, mode, ins.size)
                if not outcome['ok']:
                    self.stop('release_request_refused', {**outcome, 'terminal': True, 'pc': addr})
                return
            if num == 0x17 and self.kernel is not None and self.kernel.sync_events != 'none':
                event_boot.request(self, uc, addr, raw, mode, ins.size)
                return
            if num == 0x24 and self.kernel is not None and self.kernel.mutex_waits != 'none':
                obj = self.kernel.handles.lookup(uc.reg_read(UC_ARM_REG_R0)) if self.kernel.handles is not None else None
                if not isinstance(obj, notification_3ds.SemaphoreRef):
                    if (self.kernel.mutex_waits in apt_mutex_3ds.CONTENDED_WAIT_PROFILES
                            and isinstance(obj, apt_lock_3ds.ServiceMutexRef)
                            and self.kernel.thread_manager is not None
                            and self.kernel.thread_state is not self.kernel.thread_manager.primary):
                        import apt_contended_boot
                        apt_contended_boot.request(self, uc, addr, raw, mode, ins.size)
                        return
                    apt_mutex_boot.request(self, uc, addr, raw, mode, ins.size)
                    return
            if num == 0x24 and self.kernel is not None and self.kernel.thread_waits != 'none':
                thread_wait_boot.request(self, uc, addr, raw, mode, ins.size)
                return
            if num == 8 and self.kernel is not None and self.kernel.threading != 'none':
                thread_boot.request(self, uc, addr, raw, mode, ins.size)
                return
            handle_state_before = None
            if (self.kernel is not None and self.kernel.handle_ops != 'none'
                    and num in (0x27, kernel_3ds.SVC_CLOSE_HANDLE)):
                handle_state_before = handle_boot.shared_snapshot(self, uc)
                if num == 0x27:
                    if svc_inputs is None:
                        svc_inputs = {}
                    svc_inputs['source'] = uc.reg_read(UC_ARM_REG_R1)  # sole kernel input
            if (num == kernel_3ds.SVC_CLOSE_HANDLE and self.kernel is not None
                    and fs_service_boot.request_close(self, uc, addr, raw, mode, ins.size,
                                                     uc.reg_read(UC_ARM_REG_R0))):
                # Deferred: the fs:USER client session is closed OUTSIDE emu_start by
                # the real transaction (no state changed in this hook).
                return
            if (num == kernel_3ds.SVC_CLOSE_HANDLE and self.kernel is not None
                    and ndm_service_boot.request_close(self, uc, addr, raw, mode, ins.size,
                                                      uc.reg_read(UC_ARM_REG_R0))):
                # Deferred: the ndm:u client session is closed OUTSIDE emu_start by
                # the real transaction (no state changed in this hook).
                return
            result = (self.kernel.dispatch(num, addr, self.count, svc_inputs)
                      if self.kernel is not None else None)
            if result is not None:
                if result.get('service') == 'GetSystemTick':
                    if 'failclosed' in result:
                        self.stop('system_clock_failclosed',
                                  {'pc': addr, 'file_off': self.file_off(addr),
                                   'bytes': raw.hex(), 'mnemonic': mn, 'op_str': op,
                                   'mode': mode, 'svc_immediate': num, **result['failclosed']})
                        return
                    clock_boot.answer_tick(self, uc, addr, raw, mode, ins.size, result)
                    self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                                        'kind': 'svc_handled', 'svc': num,
                                        'name': 'GetSystemTick', 'mode': mode})
                    return
                if 'limit' in result:
                    # Fail closed on capacity exhaustion: the real 3DS Result
                    # encoding for handle-table exhaustion is not verified, so
                    # we do not guess one.
                    limit_detail = {'pc': addr, 'file_off': self.file_off(addr),
                                    'bytes': raw.hex(), 'mnemonic': mn, 'op_str': op,
                                    'insn_id': ins.id, 'mode': mode,
                                    'detail': result['detail']}
                    if 'rollback' in result:
                        # A failed ConnectToPort handle allocation: the session
                        # pair and the port's capacity slot were undone, so no
                        # open orphan is left behind.
                        limit_detail['rollback'] = result['rollback']
                        limit_detail['note'] = ('the session pair and the port capacity '
                                               'slot were rolled back; no open session or '
                                               'handle was left behind')
                    self.stop('kernel_limit', limit_detail)
                    return
                if 'failclosed' in result:
                    # The service exists in this kernel mode but this host
                    # cannot answer it without guessing (address outside the
                    # window, unproven MemoryState, u32 overflow, unknown
                    # process handle, unimplemented info type...). Stop and
                    # record; never invent a Result/state to walk further.
                    fc = result['failclosed']
                    if result.get('service') == 'CreateMutex':
                        self.stop('sync_objects_failclosed',
                                  {'pc': addr, 'bytes': raw.hex(), 'mode': mode,
                                   'svc_immediate': num, **fc})
                        return
                    if result.get('service') == 'ConnectToPort':
                        self.stop('srv_connect_failclosed',
                                  {'pc': addr, 'file_off': self.file_off(addr),
                                   'bytes': raw.hex(), 'mnemonic': mn, 'op_str': op,
                                   'insn_id': ins.id, 'mode': mode,
                                   'svc_immediate': num,
                                   'name_ptr_r1': uc.reg_read(UC_ARM_REG_R1),
                                   'reason': fc.get('reason'),
                                   'port_name': fc.get('port_name'),
                                   'name_validation': (fc.get('name_validation')
                                                       or name_info),
                                   'registered_ports': fc.get('registered_ports'),
                                   'port': fc.get('port'),
                                   'detail': fc.get('detail')})
                        return
                    if result.get('service') == 'GetProcessInfo':
                        self.stop('process_info_failclosed',
                                  {'pc': addr, 'file_off': self.file_off(addr),
                                   'bytes': raw.hex(), 'mnemonic': mn, 'op_str': op,
                                   'insn_id': ins.id, 'mode': mode,
                                   'svc_immediate': num,
                                   'process_handle_r1': fc.get('process_handle',
                                                              svc_inputs.get('process')
                                                              if svc_inputs else None),
                                   'info_type_r2': fc.get('info_type',
                                                          svc_inputs.get('type')
                                                          if svc_inputs else None),
                                   'reason': fc.get('reason'),
                                   'detail': fc.get('detail')})
                        return
                    if result.get('service') == 'GetThreadId':
                        self.stop('thread_id_failclosed',
                                  {'pc': addr, 'file_off': self.file_off(addr),
                                   'bytes': raw.hex(), 'mnemonic': mn, 'op_str': op,
                                   'insn_id': ins.id, 'mode': mode,
                                   'svc_immediate': num,
                                   'thread_handle_r1': fc.get('thread_handle',
                                                              svc_inputs.get('thread')
                                                              if svc_inputs else None),
                                   'object_type': fc.get('object_type'),
                                   'reason': fc.get('reason'),
                                   'detail': fc.get('detail')})
                        return
                    if result.get('service') == 'ControlMemory':
                        svc_in = svc_inputs or {}
                        self.stop('memory_control_failclosed',
                                  {'pc': addr, 'file_off': self.file_off(addr),
                                   'bytes': raw.hex(), 'mnemonic': mn,
                                   'op_str': op, 'insn_id': ins.id, 'mode': mode,
                                   'svc_immediate': num,
                                   'reason': fc.get('reason'),
                                   'service': result.get('service'),
                                   'op_r0': fc.get('op_word',
                                                    svc_in.get('op')),
                                   'op_description': fc.get('op'),
                                   'addr0_r1': fc.get('addr0',
                                                        svc_in.get('addr0')),
                                   'addr1_r2': fc.get('addr1',
                                                        svc_in.get('addr1')),
                                   'size_r3': fc.get('size',
                                                      svc_in.get('size')),
                                   'perms_r4': fc.get('perms',
                                                       svc_in.get('perms')),
                                   'region_descriptor': fc.get('region_descriptor'),
                                   'vma': fc.get('vma'),
                                   'commit_before': fc.get('commit_before'),
                                   'capacity': fc.get('capacity'),
                                   'detail': fc.get('detail')})
                        return
                    if result.get('service') == 'DuplicateHandle':
                        self.stop('handle_op_failclosed',
                                  {'pc': addr, 'file_off': self.file_off(addr), 'bytes': raw.hex(),
                                   'mnemonic': mn, 'op_str': op, 'mode': mode, 'svc_immediate': num,
                                   'source_handle_r1': uc.reg_read(UC_ARM_REG_R1), **fc})
                        return
                    if result.get('service') in ('GetResourceLimit',
                                                 'GetResourceLimitCurrentValues',
                                                 'CloseHandle'):
                        svc_in = svc_inputs or {}
                        self.stop('resource_limit_failclosed',
                                  {'pc': addr, 'file_off': self.file_off(addr),
                                   'bytes': raw.hex(), 'mnemonic': mn, 'op_str': op,
                                   'insn_id': ins.id, 'mode': mode,
                                   'svc_immediate': num,
                                   'reason': fc.get('reason'),
                                   'service': result.get('service'),
                                   'process_handle_r1': fc.get('process_handle',
                                                               svc_in.get('process')),
                                   'resource_handle_r1': fc.get('handle',
                                                                svc_in.get('handle')),
                                   'object_type': fc.get('object_type'),
                                   'category': fc.get('category'),
                                   'count_r3': fc.get('count', svc_in.get('count')),
                                   'names': fc.get('names', svc_in.get('names')),
                                   'names_ptr_r2': fc.get('names_ptr'),
                                   'names_validation': fc.get('names_validation'),
                                   'detail': fc.get('detail')})
                        return
                    self.stop('memory_query_failclosed',
                              {'pc': addr, 'file_off': self.file_off(addr),
                               'bytes': raw.hex(), 'mnemonic': mn, 'op_str': op,
                               'insn_id': ins.id, 'mode': mode,
                               'svc_immediate': num,
                               'query_address': fc.get('address'),
                               'svc_input_r2': svc_inputs.get('address')
                               if svc_inputs else None,
                               'reason': fc.get('reason'),
                               'vma': fc.get('vma'), 'window': fc.get('window'),
                               'detail': fc.get('detail')})
                    return
                if result.get('service') == 'CreateMutex':
                    mutex_boot.answer_create(self, uc, addr, raw, mode, ins.size, result, mutex_state_before)
                    return
                if result.get('service') == 'CloseHandle' and result.get('closed_kind') == 'ServiceEventRef':
                    apt_lock_boot.answer_close(self, uc, addr, ins.size, result)
                    return
                if result.get('service') == 'CloseHandle' and result.get('closed_kind') == 'ServiceMutexRef':
                    apt_lock_boot.answer_close(self, uc, addr, ins.size, result)
                    return
                if result.get('service') == 'CloseHandle' and result.get('closed_kind') == 'ServiceClientSession':
                    service_handles_boot.answer_close(self, uc, addr, ins.size, result)
                    return
                if result.get('service') == 'CloseHandle' and result.get('closed_kind') == 'SemaphoreRef':
                    notification_boot.answer_close(self, uc, addr, ins.size, result)
                    return
                if result.get('service') == 'CloseHandle' and result.get('closed_kind') == 'Mutex':
                    mutex_boot.answer_close(self, uc, addr, raw, mode, ins.size, result, mutex_state_before)
                    return
                if result.get('service') == 'DuplicateHandle':
                    handle_boot.answer_duplicate(self, uc, addr, raw, mode, ins.size, result, handle_state_before)
                    return
                if result.get('service') == 'CloseHandle' and result.get('closed_kind') == 'ThreadRef':
                    handle_boot.answer_close(self, uc, addr, raw, mode, ins.size, result, handle_state_before)
                    return
                if result.get('service') == 'QueryMemory':
                    self._execute_memory_query(uc, addr, op, num, result, mode, raw, ins.size)
                    return
                if result.get('service') == 'GetProcessInfo':
                    self._execute_process_info(uc, addr, op, num, result, mode, raw,
                                               ins.size)
                    return
                if result.get('service') == 'ConnectToPort':
                    self._execute_connect_to_port(uc, addr, op, num, result, mode, raw,
                                                  ins.size, name_info)
                    # Do NOT stop: PC has advanced past the svc and the original
                    # wrapper resumes at its own `ldr r2,[sp]`.
                    return
                if result.get('service') == 'GetThreadId':
                    self._execute_get_thread_id(uc, addr, op, num, result, mode, raw,
                                               ins.size)
                    # Do NOT stop: the ORIGINAL wrapper continues with its own
                    # `ldr r2,[sp]` / `str r1,[r2]` and the caller stores the id
                    # into its own field.
                    return
                if result.get('service') == 'ControlMemory':
                    assert num is not None  # the decode already yielded an immediate
                    memory_boot.execute_memory_control_commit(
                        self, uc, addr, op, num, result, mode, raw, ins.size)
                    # Do NOT stop: the ORIGINAL wrapper continues with its
                    # own `ldr r2,[sp]` / `str r1,[r2]` and the caller
                    # performs its heap-size cache store; the next unknown
                    # SVC/IPC/CP15/memory boundary is where this run stops.
                    return
                if result.get('service') == 'GetResourceLimit':
                    self._execute_get_resource_limit(uc, addr, op, num, result, mode, raw,
                                                     ins.size)
                    # Do NOT stop: the ORIGINAL wrapper continues with its own
                    # `ldr r2,[sp]` / `str r1,[r2]` and the caller consumes the
                    # handle.
                    return
                if result.get('service') == 'GetResourceLimitCurrentValues':
                    self._execute_get_resource_limit_current_values(
                        uc, addr, op, num, result, mode, raw, ins.size)
                    # Do NOT stop: the ORIGINAL getter continues with its own
                    # `svc #0x23` close and `ldr r0,[sp]` consumption of the
                    # Commit value.
                    return
                if result.get('service') == 'CloseHandle':
                    self._execute_close_handle(uc, addr, op, num, result, mode, raw,
                                               ins.size)
                    # Do NOT stop: the ORIGINAL getter continues with its own
                    # `ldr r0,[sp]` read of the Commit value.
                    return
                self._execute_address_arbiter(uc, addr, op, num, result, mode, raw)
                # Do NOT stop: PC has already advanced past the svc and
                # execution resumes at the original next instruction.
                return
            if (self.kernel is not None
                    and self.kernel.mode in kernel_3ds.Kernel3DS.SRV_MODES
                    and num == kernel_3ds.SVC_SEND_SYNC_REQUEST):
                if self.kernel.srv_protocol != 'none':
                    # The opted-in srv protocol: the request is snapshotted and
                    # handed to the ONE command entry point. A verified
                    # RegisterClient is answered IN PLACE (the reply lands in the
                    # command buffer and execution continues past the svc);
                    # everything else stops here with no reply.
                    self._handle_send_sync_request(uc, addr, raw, op, num, mode,
                                                   ins.size)
                    return
                # No command is implemented for the srv: service in this run, so
                # the request is captured from the TLS command buffer and the run
                # stops -- no reply, no implicit success.
                self._capture_ipc_request_and_stop(uc, addr, raw, op, num, mode,
                                                   ins.size)
                return
            detail = {'pc': addr, 'file_off': self.file_off(addr), 'bytes': raw.hex(),
                      'mnemonic': mn, 'op_str': ins.op_str, 'insn_id': ins.id,
                      'svc_immediate': num, 'mode': mode}
            if (self.diagnose_wait_n and num == 0x25 and mode == 'arm'
                    and raw == bytes.fromhex('250000ef') and self.kernel is not None
                    and self.kernel.thread_state is not None):
                import wait_n_diagnostic
                detail['wait_n_input_observation'] = wait_n_diagnostic.inspect(self, uc, addr)
            self.stop('svc_unhandled', detail)
            return
        if mn in COPROC_MNEMONICS and executes:
            ts = self.kernel.thread_state if self.kernel is not None else None
            # The bit-field decoder only makes sense for a 32-bit ARM word; a
            # Thumb instruction (or a Thumb-32) uses a different encoding and
            # is never whitelisted. Fields and Capstone's own operands must
            # both identify the TPIDRURO read, or the access stops.
            fields = None
            if not t_bit:
                fields = _mrc_tpidruro_fields(
                    struct.unpack('<I', raw + b'\x00' * (4 - len(raw)))[0])
            cap_ops = _capstone_tpidruro_operands(ins)
            if (ts is not None and fields is not None and cap_ops is not None
                    and cap_ops['rd'] == fields['rd']):
                # The one whitelisted instruction: the original TPIDRURO read.
                # Nothing here writes R0 or skips the instruction -- the CPU
                # executes the MRC natively. The pre-read is a consistency
                # guard: if the engine no longer holds the base we programmed,
                # that is a real backend fault and stops the run.
                cp_now = uc.cpr_read(15, 0, 13, 0, 3, 0, False)
                self.cpreg_at_mrc = cp_now
                if cp_now != ts.slot_base:
                    self.stop('cp15_tpidruro_unexpected',
                              {'pc': addr, 'file_off': self.file_off(addr),
                               'bytes': raw.hex(), 'mnemonic': mn, 'op_str': ins.op_str,
                               'insn_id': ins.id, 'mode': mode,
                               'cp15_c13_c0_3': cp_now, 'expected_tls_base': ts.slot_base,
                               'detail': ('TPIDRURO no longer holds the TLS base the kernel '
                                          'programmed; the backend did not retain it (no R0 '
                                          'hack, no instruction skip)')})
                    return
                self._pending_mrc = {'pc': addr, 'file_off': self.file_off(addr),
                                     'bytes': raw.hex(), 'op_str': ins.op_str,
                                     'insn_id': ins.id, 'mode': mode,
                                     'fields': fields, 'capstone_operands': cap_ops,
                                     'next_pc': addr + ins.size,
                                     'expected': ts.slot_base, 'owner': ts}
                return
            self.stop('cp15_coproc_access',
                      {'pc': addr, 'file_off': self.file_off(addr), 'bytes': raw.hex(),
                       'mnemonic': mn, 'op_str': ins.op_str, 'insn_id': ins.id,
                       'mode': mode})
            return

        if mn in ('bl', 'blx'):
            target = self._branch_target(ins)
            if target is None:
                self.stop('unsupported_platform_instruction',
                          {'pc': addr, 'file_off': self.file_off(addr), 'bytes': raw.hex(),
                           'mnemonic': mn, 'op_str': ins.op_str, 'insn_id': ins.id,
                           'reason': 'unresolved branch operand', 'mode': mode})
                return
            self.call_candidates.append({'target': target, 'mode': mode})
            self.events.append({'pc': addr, 'file_off': self.file_off(addr), 'kind': 'call',
                                'insn': mn, 'target': target,
                                'target_file_off': self.file_off(target),
                                'mode': mode, 'inferred': False})
            return
        if mn in ('bx', 'blx'):
            target = self._branch_target(ins)
            if target is None:
                self.stop('unsupported_platform_instruction',
                          {'pc': addr, 'file_off': self.file_off(addr), 'bytes': raw.hex(),
                           'mnemonic': mn, 'op_str': ins.op_str, 'insn_id': ins.id,
                           'reason': 'unresolved branch operand', 'mode': mode})
                return
            lr_now = uc.reg_read(UC_ARM_REG_LR)
            kind = 'return_inferred' if target == lr_now else 'branch'
            if kind == 'return_inferred' and self.call_candidates:
                self.call_candidates.pop()
            self.events.append({'pc': addr, 'file_off': self.file_off(addr), 'kind': kind,
                                'insn': mn, 'target': target, 'lr': lr_now,
                                'target_file_off': self.file_off(target),
                                'mode': mode, 'inferred': kind == 'return_inferred'})
            return
        if mn == 'b':
            target = self._branch_target(ins)
            self.events.append({'pc': addr, 'file_off': self.file_off(addr), 'kind': 'branch',
                                'insn': mn, 'target': target if target is not None else 0,
                                'target_file_off': self.file_off(target) if target else None,
                                'mode': mode, 'inferred': False})
            return
        if mn in ('pop', 'ldm') and executes and \
                any(o.type == CS_OP_REG and CAPSTONE_TO_UC_REG.get(o.reg) == UC_ARM_REG_PC
                    for o in ins.operands):
            # Returning via a register write (pop {pc} / ldm ...!{pc}); the
            # target is the restored value, observed at the next code hook.
            self.events.append({'pc': addr, 'file_off': self.file_off(addr),
                                'kind': 'branch', 'insn': mn, 'op_str': ins.op_str,
                                'mode': mode, 'inferred': False})
            return

    def _close_pending_vmsr(self, uc) -> None:
        """Read FPSCR after the original guest VMSR executed on the CPU.

        Provenance of the change is a readback comparison, not a host claim:
        the pre-VMSR FPSCR (read at this instruction's own code hook) differs
        from the post-VMSR FPSCR (read at the next code hook), and the post
        value equals the guest R0 the preceding instruction loaded. The host
        neither wrote FPSCR nor skipped/altered the instruction.
        """
        pv = self._pending_vmsr
        if pv is None:
            return
        self._pending_vmsr = None
        after = uc.reg_read(UC_ARM_REG_FPSCR)
        r0_after = uc.reg_read(UC_ARM_REG_R0)
        before = pv['fpscr_before']
        r0_at = pv['r0_at_vmsr']
        rec = {
            **{k: v for k, v in pv.items() if k not in ('fpscr_before', 'r0_at_vmsr')},
            'fpscr_before_vmsr': before,
            'fpscr_after_next_hook': after,
            'r0_value_from_guest_mov': r0_at,
            'r0_after_vmsr': r0_after,
            'fpscr_changed': after != before,
            'fpscr_equals_guest_r0': after == r0_at,
            'r0_preserved_by_vmsr': r0_after == r0_at,
            'executed_natively': True,
            'produced_by_original_guest_vmsr': (
                after != before and after == r0_at and r0_after == r0_at),
            'observed_at_next_pc': True,
            'note': ('FPSCR values are reg_read from the engine immediately before '
                     'and after the original guest instruction; the host never '
                     'writes FPSCR and never emulates the VMSR'),
        }
        self.vmsr_executed = rec

    def on_mem_invalid(self, uc, access, addr, size, value, ud) -> bool:
        """Fail-closed handler for the engine's own memory-fault hook.

        Unicorn delivers unmapped and permission faults here with an access
        code naming the exact fault. We record the scene and stop; we do NOT
        auto-map the address or reinterpret ARM memory semantics. Returning
        False (and having called emu_stop) ends the run at the fault.

        The scene carries the faulting instruction when the engine's last code
        hook executed at the current PC: those are the bytes the engine really
        was executing, taken from the ring -- not a guessed decode.
        """
        if self.stopped:
            return False
        scene: dict = {}
        pc = uc.reg_read(UC_ARM_REG_PC)
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        scene = {'pc': pc, 'file_off': self.file_off(pc),
                 'mode_at_fault': 'thumb' if (cpsr >> 5) & 1 else 'arm'}
        if self.ring and self.ring[-1]['pc'] == pc:
            rec = self.ring[-1]
            md = self.thumb_md if rec['mode'] == 'thumb' else self.arm_md
            try:
                ins = next(md.disasm(bytes.fromhex(rec['bytes']), pc))
            except StopIteration:
                ins = None
            scene.update({'bytes': rec['bytes'],
                          'mnemonic': ins.mnemonic if ins is not None else None,
                          'op_str': ins.op_str if ins is not None else None})
        if access in ACC_UNMAPPED:
            kind = ACC_UNMAPPED[access]
            self.stop('unmapped_access',
                      {'kind': kind, 'addr': addr, 'size': size,
                       'segment': self.segment_of(addr),
                       **scene,
                       'detail': f'access code {access:#x} = {kind} unmapped',
                       **self._config_page_fault_note(addr)})
        elif access in ACC_PROT:
            kind = ACC_PROT[access]
            self.stop('permission_violation',
                      {'kind': kind, 'addr': addr, 'size': size,
                       'segment': self.segment_of(addr),
                       **scene,
                       'detail': f'access code {access:#x} = {kind} permission fault',
                       **self._config_page_fault_note(addr)})
        else:
            self.stop('unmapped_access',
                      {'kind': 'invalid', 'addr': addr, 'size': size,
                       **scene,
                       'detail': f'unrecognized invalid access code {access:#x}'})
        return False

    def _config_page_fault_note(self, addr: int) -> dict:
        """Annotate an engine fault that lands on the read-only config page.

        A guest WRITE to CONFIG_MEMORY cannot reach the guest write hook at
        all (the page is mapped UC_PROT_READ): the engine's own permission
        hook is the protection fault, and this note says exactly what the
        page is and why the store was refused. Returns {} off-page.
        """
        sm = (self.kernel.system_memory_state
              if self.kernel is not None else None)
        if sm is None or sm.covers(addr, 1) == 'outside':
            return {}
        return {
            'config_page_fault': {
                'page': hex(system_3ds.CONFIG_MEMORY_VADDR),
                'known_offsets': [f['offset_hex'] for f in sm.fields],
                'note': ('the fault is on the read-only CONFIG_MEMORY page of '
                          'the old3ds-exheader system profile: the reference '
                          'kernel maps it read-only (3dbrew Configuration_Memory; '
                          'azahar memory.cpp:168-172 Reproduct Read), so the '
                          'engine permission hook is the protection fault -- '
                          'no store landed and no host write is recorded'),
            },
        }

    def _capture_config_read(self, uc, addr: int, size: int) -> None:
        """Record the ORIGINAL guest read of a known CONFIG_MEMORY field.

        Pure observation, the same narrow mechanism as the srv reply-read
        capture: the value is read back from guest memory at the same address
        the CPU read (a read does not modify memory), the destination register
        is decoded from the fault-free load instruction and its post-read
        value is taken from the engine's register file at the NEXT
        instruction. The host never writes R0, never skips the PC and never
        substitutes its own arithmetic for the LDR.
        """
        for watch in self.config_read_watches:
            base, span = watch['base'], watch['size']
            if not (base <= addr and addr + size <= base + span):
                continue
            pc = uc.reg_read(UC_ARM_REG_PC)
            if not self.watch_scope.eligible(watch, uc, pc, size):
                continue
            # The value is read back from guest memory at the same address the
            # CPU read (a read does not modify memory). Size 1 is the opt-in
            # UNITINFO byte; size 4 is one of the four u32 region fields. Any
            # other width is not a licensable field shape.
            if size == 4:
                value = struct.unpack('<I', bytes(uc.mem_read(addr, 4)))[0]
            elif size == 1:
                value = bytes(uc.mem_read(addr, 1))[0]
            else:
                value = None
            capture = {
                'pc': pc,
                'file_off': self.file_off(pc),
                'address': hex(addr),
                'size': size,
                'field': watch['field'],
                'field_offset': addr - system_3ds.CONFIG_MEMORY_VADDR,
                'expected_value': watch['expected_value'],
                'value': value,
                'value_source': ('read back from guest memory at the same '
                                 'address the CPU read: the mapped '
                                 'CONFIG_MEMORY field initialized from the '
                                 'exheader profile; a read does not modify '
                                 'memory'),
                'instruction': self._decode_load_destination(uc, pc),
                'registers_before': {name: uc.reg_read(rid)
                                     for name, rid in zip(REG_NAMES, REG_IDS,
                                                          strict=True)},
                'producer': ('the ORIGINAL guest instruction at this PC '
                              '(the engine\'s own read hook); the host did '
                              'not read or consume the field for the guest'),
                'owner_thread_id': self.watch_scope.owner_thread_id,
            }
            capture['instruction_bytes'] = watch_boot.read(uc, pc, 4).hex()
            self.watch_scope.record(watch, capture)
            self._pending_config_read = capture
            return

    def _close_pending_config_read(self, uc, at_pc: int | None = None,
                                   reason: str = 'next_instruction') -> None:
        """Attach the CPU's post-read register state to the config-field read.

        The register file at the next code hook is attributed to this read ONLY
        when the same thread is still the scope owner. A code hook that runs
        after a context switch belongs to another thread, whose registers say
        nothing about this load, so the capture honestly reports that no value
        was claimed instead of crediting another thread's hook.
        """
        capture = self._pending_config_read
        if capture is None:
            return
        self._pending_config_read = None
        owner = capture.get('owner_thread_id')
        current = self.watch_scope.owner_thread_id
        if owner is not None and current is not None and owner != current:
            capture['observed_closed_at'] = 'owner_changed_before_next_hook'
            capture['pc_at_close'] = at_pc
            capture['registers_after'] = None
            capture['destination_register'] = (
                (capture.get('instruction') or {}).get('destination_register'))
            capture['destination_value_after'] = None
            capture['destination_holds_the_read_value'] = False
            capture['registers_holding_value'] = []
            capture['owner_thread_id_at_close'] = current
            capture['note'] = (
                'the next code hook is not the reading thread (owner '
                f'{owner} -> thread {current}): its register file is NOT '
                'attributed to this load, so no destination value is claimed. '
                'The read event itself (PC/address/size/value bytes) stays a '
                'real engine event')
            return
        regs = {name: uc.reg_read(rid)
                for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        value = capture['value']
        instr = capture.get('instruction') or {}
        dest = instr.get('destination_register')
        holders = [name for name, rid in zip(REG_NAMES, REG_IDS, strict=True)
                   if value is not None and regs[name] == value]
        capture['observed_closed_at'] = reason
        capture['pc_at_close'] = at_pc
        capture['registers_after'] = regs
        capture['destination_register'] = dest
        capture['destination_value_after'] = regs.get(dest) if dest else None
        capture['destination_holds_the_read_value'] = (
            bool(dest) and value is not None and regs.get(dest) == value)
        capture['registers_holding_value'] = holders
        capture['note'] = ('the ORIGINAL guest load consumed the mapped '
                           'CONFIG_MEMORY field: the read fired at this '
                           'PC/address and the decoded destination register '
                           'holds the read value at the next instruction. '
                           'The host neither wrote the register nor emulated '
                           'the LDR')

    def _capture_resource_read(self, uc, addr: int, size: int) -> None:
        """Record the ORIGINAL getter's read of the Commit reply word.

        The same narrow mechanism as the config/reply read capture: the value
        is read back from guest memory at the same address the CPU read (a
        read does not modify memory), the destination register is decoded from
        the fault-free load and its post-read value is taken from the engine's
        register file at the NEXT instruction. The host never writes R0, never
        skips the PC and never substitutes arithmetic for the LDR.
        """
        for watch in self.resource_read_watches:
            base, span = watch['base'], watch['size']
            if not (base <= addr and addr + size <= base + span):
                continue
            pc = uc.reg_read(UC_ARM_REG_PC)
            if not self.watch_scope.eligible(watch, uc, pc, size):
                continue
            capture = {
                'pc': pc,
                'file_off': self.file_off(pc),
                'address': hex(addr),
                'size': size,
                'field': watch['field'],
                'expected_value': watch['expected_value'],
                'value': (struct.unpack('<I', bytes(uc.mem_read(addr, 4)))[0]
                           if size == 4 else None),
                'value_source': ('read back from guest memory at the same address '
                                 'the CPU read: the Commit low word the kernel '
                                 'wrote into the values array; a read does not '
                                 'modify memory'),
                'instruction': self._decode_load_destination(uc, pc),
                'registers_before': {name: uc.reg_read(rid)
                                     for name, rid in zip(REG_NAMES, REG_IDS,
                                                          strict=True)},
                'producer': ('the ORIGINAL guest instruction at this PC (the '
                             'engine\'s own read hook); the host did not read '
                             'or consume the value for the guest'),
            }
            capture['instruction_bytes'] = watch_boot.read(uc, pc, 4).hex()
            if not watch['writer_verified']:
                capture['producer'] = 'bounded generic native read; original Commit getter unverified'
            self.watch_scope.record(watch, capture)
            self._pending_resource_read = capture
            return

    def _close_pending_resource_read(self, uc, at_pc: int | None = None,
                                     reason: str = 'next_instruction') -> None:
        """Attach the CPU's post-read register state to the Commit reply read."""
        capture = self._pending_resource_read
        if capture is None:
            return
        self._pending_resource_read = None
        regs = {name: uc.reg_read(rid)
                for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        value = capture['value']
        instr = capture.get('instruction') or {}
        dest = instr.get('destination_register')
        holders = [name for name, rid in zip(REG_NAMES, REG_IDS, strict=True)
                   if value is not None and regs[name] == value]
        capture['observed_closed_at'] = reason
        capture['pc_at_close'] = at_pc
        capture['registers_after'] = regs
        capture['destination_register'] = dest
        capture['destination_value_after'] = regs.get(dest) if dest else None
        capture['destination_holds_the_read_value'] = (
            bool(dest) and value is not None and regs.get(dest) == value)
        capture['registers_holding_value'] = holders
        capture['note'] = ('verified original Commit getter: ' if capture.get('writer_verified')
                           else 'generic native load; original getter NOT confirmed: ') + ('the load consumed the reply '
                           'word: the read fired at this PC/address and the '
                           'decoded destination register holds the read value '
                           'at the next instruction. The host neither wrote the '
                           'register nor emulated the LDR')

    def on_mem(self, uc, access, addr, size, value, ud) -> None:
        if self.stopped:
            return
        ts = (self.kernel.tls_owner(addr, size) or self.kernel.thread_state) if self.kernel is not None else None
        if ts is not None:
            cov = ts.covers(addr, size)
            if cov == 'slot_plus_other':
                kind = 'write' if access == ACC_WRITE_VALID else 'read'
                self.stop(f'tls_unallocated_slot_{kind}',
                          {'kind': kind, 'addr': addr, 'size': size,
                           'page_start': ts.page_start, 'slot_base': ts.slot_base,
                           'slot_end': ts.slot_end(), 'page_end': ts.page_start + kernel_3ds.TLS_PAGE_SIZE,
                           'segment': self.segment_of(addr),
                           'detail': (f'{size}-byte {kind} crosses the main-thread slot '
                                      'into other slots of the TLS page, which this guest '
                                      'kernel never allocated (not licensed by the page '
                                      'being mapped)')})
                return
            if cov == 'slot' and access == ACC_READ_VALID and not ts.is_initialized(addr, size):
                self.stop('tls_uninitialized_read',
                          {'kind': 'read', 'addr': addr, 'size': size,
                           'tls_offset': addr - ts.slot_base,
                           'segment': self.segment_of(addr),
                           'detail': ('the CPU read TLS bytes the guest never wrote; '
                                      'engine zeros are not initialized content and no '
                                      'SDK field default is guessed')})
                return
            if cov == 'slot' and access == ACC_READ_VALID:
                tls_read_boot.on_read(self, uc, ts, addr, size)
                if self.stopped:
                    return
            if cov == 'slot' and access == ACC_WRITE_VALID:
                ts.record_write(addr, size)
                thread_boot.observe_tls_write(self, uc, ts, addr, size, value)
        # Read-only CONFIG_MEMORY page (old3ds-exheader system profile):
        # any guest access that overlaps the page is checked against the
        # system state's known-byte mask BEFORE the load takes effect. The
        # read hook fires before the engine performs the read, so stopping
        # here prevents the backend's zero from reaching the guest. An
        # access that leaves the page, or touches a byte the kernel
        # initialization never marked known, is refused and recorded with
        # its PC/address/size and the offending offsets -- no backend zero
        # is served as if it were kernel content. A WRITE to the page is
        # never book-kept here: the page is mapped read-only, the engine's
        # own permission hook is the protection fault, and the store never
        # lands -- so no guest-write count, watched store or BSS stat may
        # claim it.
        sm = (self.kernel.system_memory_state
              if self.kernel is not None else None)
        if sm is not None and sm.covers(addr, size) != 'outside':
            if access == ACC_WRITE_VALID:
                # Let the engine's permission hook raise the fault; nothing
                # on this page may be counted as a guest write.
                return
            ok, unknown = sm.guard_read(addr, size)
            if not ok:
                self.stop('config_memory_unknown_read',
                          {'kind': 'read', 'addr': addr, 'size': size,
                           'page': hex(system_3ds.CONFIG_MEMORY_VADDR),
                           'page_size': hex(system_3ds.CONFIG_MEMORY_SIZE),
                           'segment': self.segment_of(addr),
                           'pc': uc.reg_read(UC_ARM_REG_PC),
                           'file_off': self.file_off(uc.reg_read(UC_ARM_REG_PC)),
                           'unknown_bytes': [hex(a) for a in unknown],
                           'known_offsets': [f['offset_hex']
                                              for f in sm.fields],
                           'detail': ('the CPU read CONFIG_MEMORY bytes the '
                                      'kernel initialization never marked '
                                      'known (or the access leaves the '
                                      'page); engine zeros are not '
                                      'initialized content and no SDK field '
                                      'default is guessed, so the load is '
                                      'refused before it can deliver a '
                                      'value')})
                return
            if access == ACC_READ_VALID:
                self._capture_config_read(uc, addr, size)
        # A reply word the ORIGINAL client reads back (srv protocol only): the
        # read already passed the TLS known-byte check above, so it is a real
        # read of content the kernel provably wrote.
        if access == ACC_READ_VALID:
            exclusive_boot.memory_read(self, uc, addr, size)
        if access == ACC_READ_VALID and self.glance_observer is not None:
            try:
                self.glance_observer.on_read(self, uc, addr, size)
            except Exception as error:  # noqa: BLE001 - observation only, never a rollback
                self._glance_observer_error(uc, 'on_read', error)
            if self.stopped:
                return
        if access == ACC_READ_VALID and self.reply_read_watches:
            self._capture_reply_read(uc, addr, size)
        if access == ACC_READ_VALID and getattr(self, 'apt_screen_capture_calls', None):
            apt_screen_capture_boot.capture_read(self, uc, addr, size)
        if access == ACC_READ_VALID and apt_target_platform_boot.active(self):
            apt_target_platform_boot.capture_read(self, uc, addr, size)
            if self.stopped:
                return
        # A Commit reply word the ORIGINAL getter reads back (resource-limits
        # policy only): the read already passed the TLS/config checks above,
        # so it is a real read of content the kernel provably wrote into the
        # values array.
        if access == ACC_READ_VALID and self.resource_read_watches:
            self._capture_resource_read(uc, addr, size)
        if access != ACC_WRITE_VALID:
            return
        value = int(value)
        seg = self.segment_of(addr)
        self.segment_write_bytes[seg] += size
        # Capture the real guest stores into the addresses registered by the
        # HLE service (the outptr store-through and the global store). These
        # are the original guest's own stores, observed by the engine's mem
        # hook -- never host writes. A capture matching expected_handle is the
        # proof that the guest (not the HLE) performed the store.
        watch_boot.capture_stores(self, uc, addr, size, value, seg)
        # The ORIGINAL guest store through its own out pointer (GetTargetPlatform):
        # observed by the engine's own write hook, never performed by the host.
        if apt_target_platform_boot.active(self):
            apt_target_platform_boot.capture_store(self, uc, addr, size, value)
            if self.stopped:
                return
        if seg == 'bss':
            bss = self.layout['bss']
            off = addr - bss['start']
            n = min(size, bss['size'] - off)
            st = self.bss_stats
            st['writes'] += 1
            st['min_addr'] = addr if st['min_addr'] is None else min(st['min_addr'], addr)
            st['max_addr'] = (addr + size) if st['max_addr'] is None else max(st['max_addr'], addr + size)
            if (value & ((1 << (8 * n)) - 1)) == 0:
                st['zero_bytes'] += n
            else:
                st['nonzero_bytes'] += n
                if len(st['nonzero_samples']) < 4:
                    st['nonzero_samples'].append({'addr': addr, 'size': size,
                                                   'value_hex': format(value, 'x')})
            st['covered'][off:off + n] = b'\x01' * n

    # -- run ----------------------------------------------------------------
    def setup(self) -> None:
        if self.tls_init != 'none' and (self._main_tls_allocation is not None or self.count != 0):
            raise ValueError('TLS initialization Runner is single-start; refusing remap/reuse')
        lay = self.layout
        # Uc(UC_ARCH_ARM, ...) returns the UcAArch32 subclass at runtime, which
        # is what carries cpr_read/cpr_write; cast it so the CP15 API below is
        # the engine's real API, not an assumption. The CPU model is fixed at
        # construction: Unicorn forbids replacing it after initialization.
        requested_model = CPU_MODELS[self.cpu]
        if requested_model is None:
            uc = cast(UcAArch32, Uc(UC_ARCH_ARM, UC_MODE_ARM))
            construction = 'Uc(UC_ARCH_ARM, UC_MODE_ARM) -- engine default'
        else:
            uc = cast(UcAArch32, Uc(UC_ARCH_ARM, UC_MODE_ARM, requested_model))
            construction = f'Uc(UC_ARCH_ARM, UC_MODE_ARM, cpu={requested_model})'
        self.uc = uc
        actual_model = uc.ctl_get_cpu_model()
        if requested_model is not None and actual_model != requested_model:
            raise LoaderError(
                f'requested CPU model {requested_model} but the engine reports '
                f'{actual_model}: refusing to run on a silently different model')
        self.cpu_model_record = {
            'requested': self.cpu,
            'requested_model_id': requested_model,
            'construction': construction,
            'actual_model_id': actual_model,
            'actual_model_name': CPU_MODEL_NAMES.get(actual_model, f'id {actual_model}'),
            'matches_request': requested_model is None or actual_model == requested_model,
            'note': ('the model is read back from ctl_get_cpu_model() after '
                     'construction, not inferred from the CLI name; '
                     'arm11mpcore (id 6) is the ARMv6K/VFPv2-class model matching '
                     'the original 3DS ARM11, while unicorn-default is the legacy '
                     'baseline model (Cortex-A15, id 17 on Unicorn 2.1.4) kept only '
                     'for baseline comparability'),
        }
        # Every region this setup actually maps in the engine, with the exact
        # protection it was mapped with. This list is the ONLY input to the
        # guest VMA model of the opt-in memory-query mode (see
        # _attach_memory_map): the model is built from real successful
        # mappings, not from a hand-written address-space table.
        mapped: list[dict] = []
        for name in ('text', 'rodata', 'data'):
            s = lay['segments'][name]
            prot = {'text': UC_PROT_READ | UC_PROT_EXEC,
                    'rodata': UC_PROT_READ,
                    'data': UC_PROT_READ | UC_PROT_WRITE}[name]
            uc.mem_map(s['vaddr'], s['region_end'] - s['vaddr'], prot)
            uc.mem_write(s['vaddr'], self.code[s['file_off']: s['file_off'] + (s['region_end'] - s['vaddr'])])
            mapped.append({'kind': name, 'base': s['vaddr'],
                           'size': s['region_end'] - s['vaddr'], 'prot': prot})
        bss = lay['bss']
        if bss['region_end'] > bss['region_start']:
            uc.mem_map(bss['region_start'], bss['region_end'] - bss['region_start'],
                       UC_PROT_READ | UC_PROT_WRITE)
            mapped.append({'kind': 'bss', 'base': bss['region_start'],
                           'size': bss['region_end'] - bss['region_start'],
                           'prot': UC_PROT_READ | UC_PROT_WRITE})
        st = lay['stack']
        uc.mem_map(st['start'], st['size'], UC_PROT_READ | UC_PROT_WRITE)
        mapped.append({'kind': 'stack', 'base': st['start'], 'size': st['size'],
                       'prot': UC_PROT_READ | UC_PROT_WRITE})
        # The explicit old3ds-exheader system profile: map EXACTLY one
        # read-only 0x1000 page at CONFIG_MEMORY_VADDR and write the 16
        # kernel-initialized bytes (the four region fields). Everything else
        # on the page stays UNKNOWN in the system state's mask, and a guest
        # read of an unknown byte stops the run -- the engine's zero fill is
        # never allowed to leak to the guest as if it were kernel content.
        # A guest WRITE cannot reach the write hook at all: the page is
        # mapped UC_PROT_READ, so the engine's own permission hook faults
        # (on_mem_invalid) before any store lands.
        sm = (self.kernel.system_memory_state
              if self.kernel is not None else None)
        if sm is not None:
            cfg_base = system_3ds.CONFIG_MEMORY_VADDR
            cfg_end = system_3ds.CONFIG_MEMORY_VADDR_END
            # Fail closed on any overlap with a range this run maps: the
            # image regions, the BSS region, the (canonical) stack and the
            # TLS page (0x1FF82000..0x1FF83000, disjoint by geometry and
            # checked here for exactly that).
            occupied = [(s['vaddr'], s['region_end'])
                        for s in lay['segments'].values()]
            if bss['region_end'] > bss['region_start']:
                occupied.append((bss['region_start'], bss['region_end']))
            occupied.append((st['start'], st['end']))
            ts_map = (self.kernel.thread_state
                      if (self.kernel is not None
                          and self.kernel.thread_state is not None) else None)
            if ts_map is not None:
                occupied.append((ts_map.page_start,
                                 ts_map.page_start + kernel_3ds.TLS_PAGE_SIZE))
            for lo, hi in occupied:
                if cfg_base < hi and lo < cfg_end:
                    raise LoaderError(
                        f'config page [{cfg_base:#x},{cfg_end:#x}) overlaps '
                        f'mapped range [{lo:#x},{hi:#x}): refusing to map two '
                        'different pages at the same address')
            uc.mem_map(cfg_base, system_3ds.CONFIG_MEMORY_SIZE, UC_PROT_READ)
            # Kernel initialization of the 16 known bytes (source: the
            # exheader-profile values on the system state). The runner's own
            # write hook does not fire for uc.mem_write, so no guest-write
            # record is produced: these are kernel-initialized bytes, not
            # guest stores and not TLS initialization.
            uc.mem_write(cfg_base, bytes(sm.page))
            mapped.append({'kind': 'config_page', 'base': cfg_base,
                           'size': system_3ds.CONFIG_MEMORY_SIZE,
                           'prot': UC_PROT_READ})
            # One narrow read watch per known field: the ORIGINAL guest load
            # of a field is observed (value read back from guest memory,
            # destination register read from the CPU at the next
            # instruction) -- the host never writes the register or skips
            # the instruction.
            self.config_read_watches = sm.read_watches()
            for watch in self.config_read_watches:
                self.watch_scope.bind(watch, self.count, kind='read', key=('config', watch['base']))
        # Kernel-TLS page: mapped in full (all 8 slots) because that is what a
        # per-process KThreadLocalPage is, but only slot 0 is licensed to the
        # main thread -- the mem hook stops any access to the other 7 slots.
        ts = self.kernel.thread_state if self.kernel is not None else None
        if ts is not None:
            uc.mem_map(ts.page_start, kernel_3ds.TLS_PAGE_SIZE, UC_PROT_READ | UC_PROT_WRITE)
            mapped.append({'kind': 'tls_page', 'base': ts.page_start,
                           'size': kernel_3ds.TLS_PAGE_SIZE,
                           'prot': UC_PROT_READ | UC_PROT_WRITE})
            # Program TPIDRURO through the engine's own CP15 register API so
            # the ORIGINAL MRC instruction reads it on the CPU. The CPU model
            # is deliberately the engine default (unchanged from the baseline
            # runs); no model swap is used to hide a problem.
            uc.cpr_write(15, 0, 13, 0, 3, 0, False, ts.slot_base)
            readback = uc.cpr_read(15, 0, 13, 0, 3, 0, False)
            self.cpreg_setup = {
                'coproc': 15, 'opc1': 0, 'crn': 13, 'crm': 0, 'opc2': 3,
                'el': 0, 'is_64': False,
                'written': ts.slot_base, 'readback': readback,
                'readback_matches_written': readback == ts.slot_base,
            }
            if readback != ts.slot_base:
                raise LoaderError(
                    f'TPIDRURO readback {readback:#x} != written {ts.slot_base:#x}: '
                    'the Unicorn backend did not retain the CP15 value; refusing to '
                    'fake the MRC result')
            if self.tls_init != 'none':
                tls_init_boot.bind_main_allocation(self, uc)
            # Watch the original program's global that the MRC function stores
            # the TLS base into (0xd3f578, verified address of the original
            # .code). The store must be the guest's own -- the expected value
            # is the TLS base the CPU read, never a host write.
            if self.segment_of(TLS_BASE_GLOBAL_ADDR) in ('data', 'bss'):
                self.watched_stores[TLS_BASE_GLOBAL_ADDR] = {
                    'address': TLS_BASE_GLOBAL_ADDR,
                    'label': 'original_guest_store_of_tls_base_to_global',
                    'expected_handle': ts.slot_base, 'captures': []}
        # The opt-in application-commit policy: the Application backing's
        # ledger is seeded from the ACTUAL page ranges this setup just mapped
        # into the engine (text/rodata/data/BSS/stack charged, the config page
        # and the TLS page excluded with their source). It happens after the
        # TLS page mapping so the exclusion is a real entry, and before the
        # VMA model attach so an unseeded ledger cannot answer a 0x3A query.
        # The charged total is verified to be within the APPMEMALLOC capacity
        # and non-zero; a violation is a loader error (fail closed).
        if (self.kernel is not None
                and self.kernel.resource_limits == 'application-commit'
                and self.kernel.resource_limit_state is not None
                and not self.kernel.resource_limit_state.seeded):
            charges = resource_3ds.build_charges_from_mapped(mapped)
            try:
                self.kernel.resource_limit_state.seed(charges)
            except resource_3ds.ResourceLimitError as e:
                raise LoaderError(f'app commit ledger seed failed: {e}') from e
        # The opt-in FP policy licenses the CPU to accept the original guest's
        # VFP access (CP10/CP11 + FPEXC.EN). The original FPSCR is deliberately
        # NOT pre-written: the guest's own vmsr is the value producer.
        self.fp_context_record = self._setup_fp_context(uc, ts)
        # The opt-in memory-query-capable modes answer SVC 0x02 from a VMA
        # model built from the mappings that just succeeded above,
        # cross-checked against the engine's own region list. The
        # minimal-process-info mode inherits this and rebuilds it from THIS
        # run's mappings, so a process-context stack placement is reflected in
        # every later answer (nothing is reused from an earlier run).
        if (self.kernel is not None
                and self.kernel.mode in kernel_3ds.Kernel3DS.MEMORY_QUERY_MODES):
            self._attach_memory_map(mapped)
        try:
            memory_boot.seed_physical_pool(self, mapped)
        except physical_3ds.PhysicalError as e:
            raise LoaderError(f'Application physical pool seed failed: {e}') from e
        # Host-synthesized launch state. CPSR is written FIRST so that, on a
        # banking engine, the subsequent SP write lands in the USER bank that
        # the entry code will actually use; the value is then read back.
        entry = lay['segments']['text']['vaddr']
        uc.reg_write(UC_ARM_REG_CPSR, CPSR_USER_ARM)
        uc.reg_write(UC_ARM_REG_SP, st['end'])
        for rid in REG_IDS[:-3]:  # r0-r12 only; sp/lr/pc/cpsr are set explicitly
            uc.reg_write(rid, 0)
        uc.reg_write(UC_ARM_REG_LR, 0)
        uc.reg_write(UC_ARM_REG_PC, entry)
        uc.hook_add(UC_HOOK_CODE, self.on_code, 0)
        uc.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, self.on_mem, 0)
        uc.hook_add(UC_HOOK_MEM_INVALID, self.on_mem_invalid, 0)
        # Record the state the engine actually holds after setup (read back,
        # not copied from the constants), for the report.
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        self.initial_configured = {
            'pc': uc.reg_read(UC_ARM_REG_PC),
            'sp': uc.reg_read(UC_ARM_REG_SP),
            'lr': uc.reg_read(UC_ARM_REG_LR),
            'cpsr': cpsr,
            'mode': cpsr & 0x1F,
            't_bit': (cpsr >> 5) & 1,
        }
        # Read the ORIGINAL static value of the global AddressArbiter-handle
        # variable from the mapped data segment (i.e. the original file bytes)
        # before any guest code runs. This is the real initial global value,
        # not a guess. Read as a 4-byte little-endian word.
        try:
            self.global_initial_value = struct.unpack('<I',
                bytes(uc.mem_read(GLOBAL_ARBITER_HANDLE_ADDR, 4)))[0]
        except (UcError, struct.error):
            self.global_initial_value = None
        # Same for the original global that the GetProcessInfo caller consumes
        # (0xd612dc): read its real static value from the mapped data segment.
        if self.kernel is not None and self.kernel.process_state is not None:
            self.process_info_global_initial = self._read_le32(
                uc, GLOBAL_PROCESS_INFO_LINEAR_OFFSET_ADDR)
            self.process_info_global_final = self.process_info_global_initial
        # The original global that receives the srv: session handle (and is also
        # the out-handle pointer the caller passes in R0): read its REAL static
        # value from the mapped data segment before any guest code runs.
        if self.kernel is not None and self.kernel.mode in kernel_3ds.Kernel3DS.SRV_MODES:
            self.srv_global_initial = self._read_le32(uc, GLOBAL_SRV_SESSION_HANDLE_ADDR)

    def _fp_state(self, uc) -> dict:
        """Read CPACR/FPEXC/FPSCR/FPSID through the engine's own APIs.

        CPACR (p15,0,c1,c0,2) has no dedicated register constant, so it is read
        through UcAArch32.cpr_read; FPEXC/FPSCR/FPSID through reg_read. These
        are readbacks of engine state, never values copied from constants.
        """
        return {
            'cpacr': uc.cpr_read(15, 0, 1, 0, 2, 0, False),
            'fpexc': uc.reg_read(UC_ARM_REG_FPEXC),
            'fpscr': uc.reg_read(UC_ARM_REG_FPSCR),
            'fpsid': uc.reg_read(UC_ARM_REG_FPSID),
        }

    def _setup_fp_context(self, uc, ts) -> dict:
        """Apply/record the FP launch policy and the actual readbacks.

        'none' (baseline): no register is written. FPEXC.EN stays clear, so the
        original `vmsr fpscr,r0` remains a fail-closed engine fault exactly as
        before.

        'kernel-enabled-vfp': read-modify-write ONLY the two proven fields --
        CP10/CP11 full access in CPACR (bits 20..23) and FPEXC.EN (bit 30) --
        preserving every other bit; FPSCR is not touched. If the engine does
        not retain FPEXC.EN/other bits, the setup fails closed instead of
        pretending the policy is in force. A CPACR field the backend does not
        retain is recorded honestly (it is not hidden or synthesized).
        """
        before = self._fp_state(uc)
        cpu_record = self.cpu_model_record
        if cpu_record is None:  # set by setup() immediately before this call
            raise LoaderError('CPU model record is missing before FP setup')
        record = {
            'policy': self.fp_context,
            'policy_source': kernel_3ds.FP_CONTEXT_POLICY.get(self.fp_context),
            'provenance': ('host guest-kernel launch policy, NOT a real-hardware '
                           'capture: the real 3DS entry CPACR/FPEXC/FPSCR values '
                           'were never captured'),
            'cpu_model_actual_id': cpu_record['actual_model_id'],
            'cpu_model_actual_name': cpu_record['actual_model_name'],
            'before': dict(before),
            'writes': [],
            'after': before,
            'fpscr_prewritten_by_host': False,
            'checks': {},
        }
        if self.fp_context == 'none':
            record['applied'] = False
            record['note'] = ('baseline: no CPACR/FPEXC/FPSCR write; the engine\'s '
                              'reset values above are what the guest starts from, '
                              'so an original VFP access stops the run')
            return record
        assert ts is not None  # guaranteed by Runner.__init__

        cpacr_before = before['cpacr']
        cpacr_target = cpacr_before | CPACR_CP10_CP11_FULL
        uc.cpr_write(15, 0, 1, 0, 2, 0, False, cpacr_target)
        cpacr_after = uc.cpr_read(15, 0, 1, 0, 2, 0, False)
        record['writes'].append({
            'register': 'CPACR (p15,0,c1,c0,2)',
            'before': cpacr_before, 'target': cpacr_target, 'readback': cpacr_after,
            'field': 'cp10/cp11 bits 20..23 = 0b11 each (full access)',
        })

        fpexc_before = before['fpexc']
        fpexc_target = fpexc_before | FPEXC_EN
        uc.reg_write(UC_ARM_REG_FPEXC, fpexc_target)
        fpexc_after = uc.reg_read(UC_ARM_REG_FPEXC)
        record['writes'].append({
            'register': 'FPEXC',
            'before': fpexc_before, 'target': fpexc_target, 'readback': fpexc_after,
            'field': 'EN bit 30 = 1; other bits preserved',
        })

        after = self._fp_state(uc)
        record['after'] = after
        checks = {
            'cpacr_other_bits_preserved': (
                (cpacr_after & ~CPACR_CP10_CP11_MASK)
                == (cpacr_before & ~CPACR_CP10_CP11_MASK)),
            'cpacr_cp10_cp11_full_access': (
                (cpacr_after & CPACR_CP10_CP11_MASK) == CPACR_CP10_CP11_FULL),
            'cpacr_write_retained_in_full': cpacr_after == cpacr_target,
            'fpexc_en_set': bool(fpexc_after & FPEXC_EN),
            'fpexc_other_bits_preserved': (
                (fpexc_after & ~FPEXC_EN) == (fpexc_before & ~FPEXC_EN)),
            'fpscr_unchanged_by_setup': after['fpscr'] == before['fpscr'],
            'fpsid_unchanged_by_setup': after['fpsid'] == before['fpsid'],
        }
        record['checks'] = checks
        # The decisive preconditions must actually hold in the engine; if they
        # do not, stop rather than claim a policy that is not in force. A CPACR
        # field the backend refuses to retain is recorded (not fatal) because
        # the engine's own VFP permission gate is still reported truthfully.
        if not checks['fpexc_en_set']:
            raise LoaderError('FPEXC.EN readback is clear after the write; the engine did '
                              'not license VFP -- refusing to fake the policy')
        if not checks['fpexc_other_bits_preserved']:
            raise LoaderError('FPEXC readback changed bits other than EN; the host will '
                              'not run with a corrupted FP exception register')
        if not checks['fpscr_unchanged_by_setup']:
            raise LoaderError('FPSCR changed during FP setup; the host must not pre-write '
                              'the value the original guest VMSR is supposed to produce')
        record['applied'] = True
        record['note'] = ('only CPACR cp10/cp11 and FPEXC.EN were written; FPSCR was left '
                          'at the engine\'s reset value and is written only by the '
                          'original guest `vmsr fpscr,r0`')
        self.kernel.record_fp_context(record)  # type: ignore[union-attr]
        return record

    def _attach_memory_map(self, mapped: list[dict]) -> None:
        """Build the guest VMA model from the REAL mappings of this setup.

        The registered set is cross-checked against `Uc.mem_regions()` -- the
        engine's own list of mapped regions and their protections -- so the
        model cannot claim a region the engine did not map, or map it with a
        different permission. The MemoryState of each kind comes from
        kernel_3ds.REGION_MEMORY_STATE (emulator authority); the placements of
        the host stack and the TLS page are host choices, recorded as such.
        """
        assert self.uc is not None
        engine = sorted((begin, end + 1, perm)
                        for begin, end, perm in self.uc.mem_regions())
        expected = sorted((m['base'], m['base'] + m['size'], m['prot'])
                          for m in mapped)
        if engine != expected:
            raise LoaderError(
                'engine region list does not match the mappings setup performed: '
                f'engine={[(hex(b), hex(e), p) for b, e, p in engine]} '
                f'setup={[(hex(b), hex(e), p) for b, e, p in expected]}')
        vmm = kernel_3ds.GuestMemoryMap()
        for m in sorted(mapped, key=lambda x: x['base']):
            state, state_source = kernel_3ds.REGION_MEMORY_STATE[m['kind']]
            vmm.register(m['base'], m['size'], m['prot'], state,
                         origin=f"{m['kind']}: host Unicorn mapping {m['base']:#x}"
                                f"+{m['size']:#x}",
                         state_source=state_source)
        vmm.finalize()
        if self.layout.get('process_context') is not None:
            vmm.provenance_override = (
                'host-kernel VMA model rebuilt from the mappings THIS run actually made '
                'in Unicorn, with the emulator-authority MemoryState for each kind. The '
                'main-thread stack placement comes from the REAL exheader stack_size via '
                'the reference kernel rule (HEAP_VADDR_END - stack_size), not from a host '
                'choice; the TLS page placement remains a host choice. Still NOT a capture '
                'of a real 3DS address space (linear heap / shared page / VRAM are absent)')
        self.kernel.attach_memory_map(vmm)  # type: ignore[union-attr]
        self.memory_map_engine_check = {
            'engine_regions': [{'begin': hex(b), 'end': hex(e), 'perms': p}
                               for b, e, p in engine],
            'registered_regions': [{'base': hex(b), 'end': hex(e), 'perm': p}
                                   for b, e, p in expected],
            'match': True,
            'note': ('the VMA model is built from these real successful Unicorn '
                     'mappings and verified against the engine\'s own region list; '
                     'the real 3DS additionally maps linear heap/shared page/VRAM, '
                     'which this host does not create'),
        }

    def run(self) -> dict:
        lay = self.layout
        self.setup()
        uc = self.uc
        entry = lay['segments']['text']['vaddr']
        if self.tls_init != 'none':
            tls_init_boot.initialize_main(self, uc)
        t0 = time.time()
        try:
            if not self.stopped:
                thread_boot.run_engine(self, uc, entry)
        except UcError as e:
            if self.stop_category is None or self.stop_category == 'tool_error':
                category = self.errno_to_category(e)
                detail = self._engine_fault_detail(e)
                if category == 'invalid_instruction' and detail.get('mnemonic'):
                    # The bytes ARE a real instruction (this run: `vmsr fpscr,r0`),
                    # but the engine refused to execute it. That is a real
                    # unsupported platform instruction, not a garbage opcode --
                    # and the host does not emulate it.
                    category = 'unsupported_platform_instruction'
                    detail['detail'] = (
                        f'the engine refused an instruction it decoded as '
                        f'`{detail["mnemonic"]} {detail["op_str"]}`; no host '
                        f'emulation of it is attempted')
                self.stop_category = category
                self.stop_detail = detail
        elapsed = time.time() - t0
        # A committed 0x861 registration whose native witness never reached the
        # caller follow hook is INCOMPLETE: mark it and stop as a tool error.
        fs_registration_boot.finalize(self)
        # If the whitelisted MRC was the LAST instruction the engine executed
        # (the budget/host stop landed on the instruction after it), its
        # CPU-produced destination value is still readable from the register
        # file: record it instead of claiming the MRC was never reached.
        if (self._pending_mrc is not None
                and uc.reg_read(UC_ARM_REG_PC) == self._pending_mrc['next_pc']):
            self._close_pending_mrc(uc)
        self._pending_mrc = None
        if self._pending_vmsr is not None:
            pv = self._pending_vmsr
            self._pending_vmsr = None
            if uc.reg_read(UC_ARM_REG_PC) == pv['next_pc']:
                # The VMSR was the last executed instruction (budget/host stop
                # landed on the next PC): the register file already holds the
                # CPU-produced FPSCR, so read it.
                self._pending_vmsr = pv
                self._close_pending_vmsr(uc)
            else:
                # The engine stopped ON the VMSR (e.g. refused it) or before
                # completing it: no post-VMSR value is claimed.
                self.vmsr_executed = {
                    **pv,
                    'fpscr_before_vmsr': pv['fpscr_before'],
                    'fpscr_after_next_hook': None,
                    'r0_value_from_guest_mov': pv['r0_at_vmsr'],
                    'r0_after_vmsr': uc.reg_read(UC_ARM_REG_R0),
                    'executed_natively': False,
                    'observed_at_next_pc': False,
                    'produced_by_original_guest_vmsr': False,
                    'note': ('the engine did not reach the instruction after the VMSR; '
                             'the before-value and the stop scene below are real '
                             'readbacks, and no FPSCR change is claimed'),
                }
        if self._pending_query_readback is not None:
            # The engine stopped on the instruction after the fifth wrapper
            # store, so that store has completed; snapshot before reporting.
            rec = self._pending_query_readback
            self._pending_query_readback = None
            self._snapshot_query_buffers(uc, rec, None)
        if self._pending_reply_read is not None:
            # The OPTIONAL srv reply read: if the engine stopped on the
            # instruction AFTER the client's load, the register file holds the
            # loaded Service Result; otherwise the capture honestly reports that
            # no register held it (no value is synthesized).
            self._close_pending_reply_read(uc, at_pc=uc.reg_read(UC_ARM_REG_PC),
                                           reason='run_end')
        if self._pending_config_read is not None:
            # Same rule for a CONFIG_MEMORY field read: if the engine stopped
            # on the instruction AFTER the original guest load of the field,
            # the register file already holds the CPU-loaded field value; a
            # stop on the load itself reports honestly that no register held
            # it yet (no value is synthesized).
            self._close_pending_config_read(uc, at_pc=uc.reg_read(UC_ARM_REG_PC),
                                            reason='run_end')
        if self._pending_resource_read is not None:
            # Same rule for the Commit reply-word read: if the engine stopped
            # on the instruction AFTER the original getter's load, the register
            # file already holds the CPU-loaded low word; a stop on the load
            # itself reports honestly that no register held it yet (no value is
            # synthesized).
            self._close_pending_resource_read(uc, at_pc=uc.reg_read(UC_ARM_REG_PC),
                                              reason='run_end')
        tls_read_boot.finish(self)
        self.watch_scope.finish()
        if self.stop_category is None:
            self.stop_category = 'stopped_budget'
            self.stop_detail = {'pc': uc.reg_read(UC_ARM_REG_PC)}
        regs = {name: uc.reg_read(rid) for name, rid in zip(REG_NAMES, REG_IDS, strict=True)}
        regs.pop('pc')  # reported separately as pc_at_stop
        regs['cpsr'] = uc.reg_read(UC_ARM_REG_CPSR)
        bss = lay['bss']
        st = self.bss_stats
        bss_report = {
            'exheader_range': [bss['start'], bss['end']],
            'write_count': st['writes'],
            'min_write_addr': st['min_addr'],
            'max_write_end': st['max_addr'],
            'zero_bytes_written': st['zero_bytes'],
            'nonzero_bytes_written': st['nonzero_bytes'],
            'nonzero_samples': st['nonzero_samples'],
            'covered_bytes': sum(st['covered']),
            'coverage_matches_exheader_range': (
                st['min_addr'] == bss['start'] and st['max_addr'] == bss['end']
                and sum(st['covered']) == bss['size']),
            'expected_store_count': bss['size'] // 4 if bss['size'] % 4 == 0 else None,
        }
        ring_decoded = []
        for rec in self.ring:
            try:
                md = self.thumb_md if rec['mode'] == 'thumb' else self.arm_md
                ins = next(md.disasm(bytes.fromhex(rec['bytes']), rec['pc']))
                ring_decoded.append({**rec, 'mnemonic': ins.mnemonic, 'op_str': ins.op_str})
            except (StopIteration, ValueError):
                ring_decoded.append({**rec, 'mnemonic': '<undecoded>', 'op_str': ''})
        # Read the FINAL value of the global AddressArbiter-handle variable
        # from the VM after execution. If the original guest code stored the
        # handle there, this differs from the initial static value.
        try:
            global_final_value = struct.unpack('<I',
                bytes(uc.mem_read(GLOBAL_ARBITER_HANDLE_ADDR, 4)))[0]
        except (UcError, struct.error):
            global_final_value = None
        # Finalize the QueryMemory observations per handled query: the five
        # real guest stores (from the engine's own write hook) and the values
        # the guest MemInfo/PageInfo buffers hold afterwards (read back).
        for rec in self.memory_queries:
            rec['wrapper_stores'] = self._summarize_store_watches(
                rec['wrapper_store_watches'])
            rec['wrapper_stores_all_observed'] = bool(rec['wrapper_stores']) and all(
                s['store_observed'] for s in rec['wrapper_stores'])
            snap = rec.get('readback_after_wrapper_stores') or {}
            expected_mi = [rec['meminfo']['base_address'], rec['meminfo']['size'],
                           rec['meminfo']['permission'], rec['meminfo']['state']]
            rec['readback_matches_returned'] = (
                snap.get('meminfo') == expected_mi
                and snap.get('pageinfo') == [rec['pageinfo']['flags']])
            # The caller legitimately reuses its own stack buffer later in the
            # run, so the end-of-run content is reported separately from the
            # post-wrapper snapshot and never used as the readback proof.
            rec['buffer_content_at_run_end'] = {
                'meminfo': self._read_u32s(uc, rec['meminfo_outptr_r0'], 4),
                'pageinfo': self._read_u32s(uc, rec['pageinfo_outptr_r1'], 1),
                'note': ('content at the end of the run; the guest may have reused '
                         'this stack buffer after consuming the query answer'),
            }
        query_stores = self._summarize_store_watches()
        # Finalize the GetProcessInfo observations: the real guest stores into
        # the runtime outptr and the original global, plus the FINAL value of
        # that global read back from the VM. The host never writes it.
        if self.kernel is not None and self.kernel.process_state is not None:
            self.process_info_global_final = self._read_le32(
                uc, GLOBAL_PROCESS_INFO_LINEAR_OFFSET_ADDR)
        process_info_stores = []
        for rec in self.process_info:
            rec['wrapper_stores'] = self._summarize_store_watches(rec['store_watches'])
            rec['all_stores_observed'] = bool(rec['wrapper_stores']) and all(
                s['store_observed'] for s in rec['wrapper_stores'])
            process_info_stores.extend(rec['wrapper_stores'])
        last_low = self.process_info[-1]['low_word'] if self.process_info else None
        process_record = None
        if self.kernel is not None and self.kernel.process_state is not None:
            process_record = {
                'process_state': self.kernel.process_state.as_record(),
                'service_calls': self.process_info,
                'store_observations': process_info_stores,
                'caller_global': {
                    'address': GLOBAL_PROCESS_INFO_LINEAR_OFFSET_ADDR,
                    'initial_static_value': self.process_info_global_initial,
                    'final_value': self.process_info_global_final,
                    'expected_low_word': last_low,
                    'final_equals_expected_low_word': (
                        last_low is not None
                        and self.process_info_global_final == last_low),
                    'note': ('read back from the VM: the original caller\'s '
                             '`str r0,[r1,#4]` at 0x12baac is the only writer of this '
                             'global; the HLE never writes guest memory'),
                },
                'note': ('GetProcessInfo type 20 returns the linear-heap VA->PA offset '
                         'as a PROCESS ADDRESS POLICY value. This host does NOT map a '
                         'linear heap, and answering the offset does not assert that any '
                         'linear-memory page is allocated or mapped'),
            }
        # Finalize the ConnectToPort observations: the real guest store-through
        # of the session handle and the readback of the original global.
        srv_record = None
        if self.kernel is not None and self.kernel.mode in kernel_3ds.Kernel3DS.SRV_MODES:
            for rec in self.srv_connects:
                rec['wrapper_stores'] = self._summarize_watched_stores(rec['store_watches'])
                rec['all_stores_observed'] = bool(rec['wrapper_stores']) and all(
                    s['store_observed'] for s in rec['wrapper_stores'])
                port = self.kernel.named_ports.get(rec['port_name'])
                if port is not None:
                    rec['port_at_run_end'] = port.as_record()
                # The session's live state at the end of the run (requests seen,
                # closed, ...), read from the real object -- not a copy of the
                # connect-time snapshot.
                live = (self.kernel.handles.lookup(rec['handle'])
                        if self.kernel.handles is not None else None)
                rec['session_at_run_end'] = (live.as_record()
                                             if isinstance(live, kernel_3ds.ClientSession)
                                             else None)
            srv_global_final = self._read_le32(uc, GLOBAL_SRV_SESSION_HANDLE_ADDR)
            handles = [r['handle'] for r in self.srv_connects]
            last_handle = handles[-1] if handles else None
            kernel = self.kernel
            service_commands = kernel.srv_commands_implemented
            identity = kernel.process_identity
            identity_record = identity.as_record() if identity is not None else None
            server_sessions = [s.as_record() for _, s in
                               (pair for port in kernel.named_ports.values()
                                for pair in port.sessions)]
            ts = kernel.primary_thread
            placeholder = self._client_pid_placeholder(uc, ts)
            buffer_at_end = self._command_buffer_at_run_end(uc, ts)
            tls_provenance = self._tls_provenance(ts) if ts is not None else None
            srv_record = {
                'named_ports': [p.as_record() for p in self.kernel.named_ports.values()],
                'registered_port_names': sorted(self.kernel.named_ports),
                'connect_calls': self.srv_connects,
                'connect_count': self.kernel.connect_count,
                'caller_global': {
                    'address': hex(GLOBAL_SRV_SESSION_HANDLE_ADDR),
                    'initial_static_value': self.srv_global_initial,
                    'final_value': srv_global_final,
                    'expected_session_handle': last_handle,
                    'final_equals_session_handle': (last_handle is not None
                                                    and srv_global_final == last_handle),
                    'note': ('read back from the VM; the original wrapper\'s '
                             '`str r1,[r2]` at 0x12df04 (r2 = the outptr the caller '
                             'passed in R0) is the only writer of this global -- the '
                             'HLE never writes guest memory'),
                },
                'ipc_request': self.srv_ipc_request,
                'ipc_reply_sent': bool(self.srv_ipc_requests),
                'srv_service_commands_implemented': list(service_commands),
                'implemented_commands': list(service_commands),
                'srv_protocol': self.kernel.srv_protocol,
                'port_endpoint_registered': bool(self.kernel.named_ports),
                'connected_session': bool(self.srv_connects),
                'ipc_implemented': bool(self.srv_ipc_requests),
                'ipc_requests_answered': self.srv_ipc_requests,
                'first_completed_request': (self.srv_ipc_requests[0]
                                            if self.srv_ipc_requests else None),
                'last_unsupported_request': (
                    self.srv_ipc_stop_detail['ipc_request']
                    if self.srv_ipc_stop_detail is not None else None),
                'unsupported_request_stop': self.srv_ipc_stop_detail,
                'implemented_commands_source': (
                    'only the commands this run can actually reply to; every other '
                    'srv: command is unimplemented and stops the run'),
                'process_identity': identity_record,
                'server_sessions': server_sessions,
                'client_pid_placeholder': placeholder,
                'reply_read_observations': self.reply_read_watches,
                'command_buffer_at_run_end': buffer_at_end,
                'tls_byte_provenance': tls_provenance,
                'note': ('registered named port endpoint(s) and connected session(s) are '
                         'real host objects. The srv: service answers ONLY the '
                         'commands in implemented_commands; it is NOT a full srv: implementation. '
                         'A refused request produces no reply at all -- neither an '
                         'error reply nor a fabricated success'),
            }
        # Finalize the SVC 0x37 observations: the two REAL guest stores (the
        # wrapper's store through the runtime outptr and the caller's own field
        # store), plus the values read back from the VM at the end of the run.
        # The host never writes either address.
        thread_id_record = None
        if self.kernel is not None and self.kernel.thread_queries != 'none':
            ts = self.kernel.thread_state
            calls = []
            for rec in self.thread_id_calls:
                rec['writer_stores'] = self._summarize_store_watches(rec['store_watches'])
                rec['all_stores_observed'] = bool(rec['writer_stores']) and all(
                    s['store_observed'] for s in rec['writer_stores'])
                rec['wrapper_outptr_final'] = self._read_u32s(
                    uc, rec['outptr_r0_at_svc'], 1)
                rec['caller_field_final'] = self._read_u32s(
                    uc, rec['caller_field_address'], 1)
                rec['caller_field_holds_thread_id'] = (
                    rec['caller_field_final'] is not None
                    and rec['caller_field_final'][0] == rec['thread_id'])
                calls.append(rec)
            allocator = self.kernel.thread_id_allocator
            thread_id_record = {
                'policy': self.kernel.thread_queries,
                'pseudo_handle': hex(kernel_3ds.CUR_THREAD_HANDLE),
                'pseudo_handle_source': (
                    'libctru include/3ds/svc.h:133 `#define CUR_THREAD_HANDLE '
                    '0xFFFF8000`; azahar handle_table.cpp:81-85 resolves it to the '
                    'current thread OBJECT, not to a handle-table slot. The original '
                    'L1 caller loads it from the image word at 0x00c65844 with '
                    '`ldr r1,[r0]` at 0x12dd38'),
                'pseudo_resolved_object': (
                    'Kernel3DS.thread_state is the dynamic current ThreadState; '
                    'threading report distinguishes primary/current/owned aliases. '
                    'Each query below retains the identity resolved at its own call'),
                'thread_state': ({
                    'thread_id': ts.thread_id,
                    'thread_id_provenance': ts.thread_id_provenance,
                    'slot_index': ts.slot_index,
                    'slot_base': hex(ts.slot_base),
                } if ts is not None else None),
                'identity_allocator': (allocator.as_record()
                                       if allocator is not None else None),
                'queries': calls,
                'query_count': len(calls),
                'distinct_thread_ids_answered': sorted({c['thread_id'] for c in calls}),
                'store_observations': [s for c in calls for s in c['writer_stores']],
                'note': ('the id is the value allocated on the ThreadState when the '
                         'guest thread was created; a repeated query for that backing returns '
                         'the SAME id (the allocator does not advance per query). It '
                         'is NOT the synthetic process PID, NOT the TLS slot address '
                         'and NOT a PSV host thread id. The host writes no guest '
                         'memory: both stores below are the ORIGINAL guest '
                         'instructions'),
            }
        return {
            'instruction_count': self.count,
            'count_semantics': (
                'number of code-hook observations, i.e. instructions the engine was '
                'about to execute; this includes the final instruction that blocked '
                'or was not completed and every SVC the HLE answered (its SVC itself '
                'was observed). It is NOT a count of fully native guest instructions, '
                'and the counting method is unchanged from the baseline runs'),
            'budget': self.max_instructions,
            'elapsed_seconds': round(elapsed, 2),
            'stop_category': self.stop_category,
            'stop_detail': self.stop_detail,
            'registers_at_stop': regs,
            'pc_at_stop': self.uc.reg_read(UC_ARM_REG_PC),
            'mode_at_stop': 'thumb' if (regs['cpsr'] & 0x20) else 'arm',
            'initial_configured': self.initial_configured,
            'first_instruction_observed': self.first_instruction_observed,
            'mode_transitions': self.mode_transitions,
            'bss_write_stats': bss_report,
            'segment_write_bytes': self.segment_write_bytes,
            'trace_ring_decoded': ring_decoded,
            'events': list(self.events),
            'call_candidates_remaining': list(self.call_candidates),
            'kernel_mode': self.kernel.mode if self.kernel is not None else 'none',
            'handled_svcs': self.handled_svcs,
            'object_table': (self.kernel.handles.as_record()
                             if (self.kernel is not None and self.kernel.handles is not None)
                             else None),
            'guest_store_observations': self._summarize_watched_stores(),
            'memory_queries': self.memory_queries,
            'memory_query_store_observations': query_stores,
            'memory_map': (self.kernel.memory_map.as_record()
                           if (self.kernel is not None
                               and self.kernel.memory_map is not None)
                           else None),
            'memory_map_engine_check': self.memory_map_engine_check,
            'process': process_record,
            'global_arbiter_handle': {
                'address': GLOBAL_ARBITER_HANDLE_ADDR,
                'initial_static_value': self.global_initial_value,
                'final_value': global_final_value,
            },
            'tls_base_global': (
                {
                    'address': TLS_BASE_GLOBAL_ADDR,
                    'note': ('the original MRC function stores the CPU-read TLS '
                             'base into this global; observed via the guest store '
                             'list, read back from the VM'),
                    'final_value': (self._read_le32(uc, TLS_BASE_GLOBAL_ADDR)
                                    if self.kernel is not None
                                    and self.kernel.thread_state is not None
                                    and self.segment_of(TLS_BASE_GLOBAL_ADDR) in ('data', 'bss')
                                    else None),
                } if self.kernel is not None
                and self.kernel.thread_state is not None else None),
            'thread_context': self._thread_context_record(),
            'tls_initialization': copy.deepcopy(self.tls_initialization),
            'thread_id': thread_id_record,
            'srv_connect': srv_record,
            'system_profile': self._system_profile_record(),
            'resource_limits': self._resource_limits_record(),
            'memory_control': self._memory_control_record(),
            'system_clock': clock_boot.record(self),
            'handle_ops': handle_boot.record(self),
            'sync_objects': mutex_boot.record(self),
            'sync_events': ({'registry_at_end': self.kernel.event_registry.as_record(),
                             'create_calls': [c for c in self.handled_svcs if c.get('name') == 'CreateEvent']}
                            if self.kernel is not None and self.kernel.event_registry is not None else None),
            'srv_notification': notification_boot.record(self),
            'service_handles': service_handles_boot.record(self),
            'ndm_service': ndm_service_boot.record(self),
            'fs_user_service': fs_service_boot.record(self),
            'fs_user_registration': fs_registration_boot.record(self),
            'fs_user_priority': fs_priority_boot.record(self),
            'ndm_daemons': _ndm_daemons_record(self),
            'apt_init': self.apt_init_calls,
            'apt_screen_capture': apt_screen_capture_boot.record(self),
            'apt_target_platform': apt_target_platform_boot.record(self),
            'wait_n': self.wait_n_calls,
            'wait_n_block': {'kind': 'wait_n_block_zero_ready',
                             'transactions': [copy.deepcopy(record) for record in
                                              getattr(self, 'wait_n_block_transactions', ())]},
            'clear_event': self.clear_event_calls,
            'apt_lock': apt_lock_boot.record(self),
            'apt_glance': apt_glance_runner.record(self),
            'apt_mutex': apt_mutex_boot.record(self),
            'apt_mutex_reacquire': apt_mutex_reacquire_boot.record(self),
            'mutex_release': {'profile': self.mutex_release, 'transactions': self.release_transactions},
            'address_arbitration': {'profile': self.address_arbitration,
                                    'transactions': self.arbiter_signal_records},
            'threading': thread_boot.record(self),
            'watch_observation_policy': self.watch_scope.as_record(),
            'cpu_model': self.cpu_model_record,
            'fp_context': self.fp_context_record,
            'vmsr_native_execution': self.vmsr_executed,
        }

    def _read_le32(self, uc, addr: int) -> int | None:
        try:
            return struct.unpack('<I', bytes(uc.mem_read(addr, 4)))[0]
        except (UcError, struct.error):
            return None

    def _system_profile_record(self) -> dict | None:
        """The read-only CONFIG_MEMORY page of the system profile, if active.

        None (the accepted baseline) maps no config page and the field is
        absent. When the profile is active, the record carries the caps parse,
        the four proven field values, the known/unknown byte split, the
        ACTUAL mapping registered in the guest VMA model (read back from the
        model built from this run's real engine mappings) and the ORIGINAL
        guest loads of the fields observed by the read watches.
        """
        sm = (self.kernel.system_memory_state
              if self.kernel is not None else None)
        if sm is None:
            return None
        rec = sm.as_record()
        # The actual mapping of this run, read back from the guest VMA model
        # (built from the engine's real region list and cross-checked in
        # setup): the model is rebuilt from THIS run's mappings, so a
        # registered config page proves the engine has exactly that page,
        # and a QueryMemory query of it answers from the same model.
        mm = (self.kernel.memory_map if self.kernel is not None
              else None)
        if mm is not None and mm.finalized:
            res = mm.resolve(system_3ds.CONFIG_MEMORY_VADDR + 4)
            rec['actual_mapping'] = {
                'registered_in_guest_vma_model': res['ok'],
                'resolved_vma': res.get('vma'),
                'perm': res.get('perm'),
                'state': res.get('state'),
                'state_name': res.get('state_name'),
                'engine_crosscheck': 'setup verified Uc.mem_regions() against '
                                     'every mapping this setup made',
            }
        else:
            rec['actual_mapping'] = None
        # The OPTIONAL UNITINFO byte: the engine's own page is read back here
        # (a host readback of the mapped page AFTER this run, which neither
        # fires nor claims a guest access) so "birth initialization",
        # "map/write/readback" and "native guest read event + next hook" can
        # never be confused with each other.
        if rec['unit_info']['applied']:
            rec['unit_info']['mapped_page_readback'] = \
                self._config_unit_info_page_readback(sm)
        rec['read_observations'] = [
            {**watch, 'captures': list(watch['captures'])}
            for watch in self.config_read_watches
            if watch['captures']
        ]
        rec['read_observation_count'] = sum(
            len(w['captures']) for w in self.config_read_watches)
        rec['all_reads_of_known_fields_only'] = all(
            cap['value'] == cap['expected_value']
            for w in self.config_read_watches for cap in w['captures'])
        rec['note'] = ('the values are the reference kernel\'s CONFIG_MEMORY '
                       'fields for the exheader-declared Old 3DS layout, '
                       'written by the host kernel at setup and read by the '
                       'ORIGINAL guest instructions on the CPU; the remaining '
                       '4080 bytes of the page are unknown and a guest read '
                       'of any of them stops the run. This is an emulated '
                       'profile from the real exheader, NOT a real-hardware '
                       'capture'
                       + ('' if not rec['unit_info']['applied'] else
                          '; the ONE extra known byte (0x14 UNITINFO = 0x1) is '
                          'the explicitly selected declared emulator birth '
                          'policy, not a hardware observation'))
        return rec

    def _config_unit_info_page_readback(self, sm) -> dict:
        """Read the UNITINFO byte and its neighbours back from guest memory.

        This is a host readback of the page THIS run mapped and initialized --
        it does not fire the engine mem hook (``uc.mem_read`` never does) and
        is never presented as a guest access. The neighbours are reported with
        their known flags so a zero storage byte is never mistaken for known
        kernel content.
        """
        base = system_3ds.CONFIG_MEMORY_VADDR + system_3ds.UNIT_INFO_OFFSET
        uc = self.uc
        neighbours = {}
        for off in (system_3ds.UNIT_INFO_OFFSET - 1,
                    system_3ds.UNIT_INFO_OFFSET + 1):
            try:
                neighbours[hex(off)] = bytes(
                    uc.mem_read(system_3ds.CONFIG_MEMORY_VADDR + off, 1)).hex()
            except UcError:
                neighbours[hex(off)] = None
        try:
            raw = bytes(uc.mem_read(base, 1))
        except UcError:
            raw = None
        field = sm.unit_info_field_record or {}
        expected = field.get('raw_bytes_hex')
        return {
            'address': hex(base),
            'size': 1,
            'byte_hex': raw.hex() if raw is not None else None,
            'declared_birth_bytes_hex': expected,
            'equals_declared_birth_value': (
                raw is not None and raw.hex() == expected),
            'neighbours_hex': neighbours,
            'neighbours_known': any(
                sm.known[off] for off in (system_3ds.UNIT_INFO_OFFSET - 1,
                                          system_3ds.UNIT_INFO_OFFSET + 1)),
            'kind': ('host readback of the mapped CONFIG_MEMORY page after the '
                     'birth initialization and the kernel write (a readback, '
                     'not a guest access: the engine mem hook does not fire '
                     'for uc.mem_read)'),
            'not_hardware': system_3ds.UNIT_INFO_NOT_HARDWARE,
        }

    def _memory_control_record(self) -> dict | None:
        """The opt-in ControlMemory commit record (None = the policy is off).

        The observations live in memory_boot (the transactional executor and
        the end-of-run record builder); this method is only the delegation.
        """
        if self.kernel is None or self.kernel.memory_control == 'none':
            return None
        return memory_boot.memory_control_record(self)

    def _resource_limits_record(self) -> dict | None:
        """The Application resource-limit observations, if the policy is active.

        None (the accepted baseline) answers no resource service and the
        field is absent. When the application-commit policy is active, the
        record carries the exheader category parse, the APPMEMALLOC capacity
        source, the structured App Commit ledger (charged entries from THIS
        run's actual mappings, excluded entries with their source, the total
        and the within-capacity check), the observed 0x38 queries (the
        ORIGINAL wrapper's store through its outptr), the observed 0x3A value
        queries (the 8 bytes the kernel wrote and the ORIGINAL getter's
        read-back) and the observed 0x23 closes (the backing survives).
        """
        kernel = self.kernel
        if kernel is None or kernel.resource_limits == 'none':
            return None
        backing = kernel.resource_limit_state
        if backing is None:
            return None
        for rec in self.resource_calls:
            rec['wrapper_stores'] = self._summarize_store_watches(rec['store_watches'])
            rec['all_stores_observed'] = bool(rec['wrapper_stores']) and all(
                s['store_observed'] for s in rec['wrapper_stores'])
        for rec in self.resource_value_calls:
            for w in rec['read_watches']:
                w['captures'] = list(w['captures'])
        seeded = backing.seeded
        commit = backing.commit_value() if seeded else None
        return {
            'policy': kernel.resource_limits,
            'category_exheader': backing.category_exheader,
            'backing': backing.as_record(),
            'capacity': backing.capacity,
            'capacity_hex': f'0x{backing.capacity:08x}',
            'commit_value': commit,
            'commit_value_hex': f'0x{commit:08x}' if commit is not None else None,
            'commit_value_bytes': commit,
            'within_capacity': (commit is not None and commit <= backing.capacity),
            'query_count': kernel.resource_limit_queries,
            'value_query_count': kernel.resource_limit_value_queries,
            'close_count': kernel.resource_limit_closes,
            'query_calls': self.resource_calls,
            'value_calls': self.resource_value_calls,
            'close_calls': self.resource_close_calls,
            'backing_survives_close': (all(c['backing_survives_close']
                                           for c in self.resource_close_calls)
                                       if self.resource_close_calls else None),
            'commit_unchanged_by_close': (all(c['commit_unchanged']
                                              for c in self.resource_close_calls)
                                          if self.resource_close_calls else None),
            'note': ('the Application Commit value is the sum of the page ranges '
                     'this run actually mapped for the process image and stack, '
                     'derived from the real mappings (not the capacity, not a '
                     'hardware capture); the config page and TLS page are '
                     'explicitly excluded with their source; the query and close '
                     'operations reference and drop references to the shared '
                     'backing but never alter the charges. This is a '
                     'reference-kernel (Azahar) compatibility model, NOT a '
                     'Nintendo real-machine capture'),
        }

    def _thread_context_record(self) -> dict | None:
        """The kernel-TLS state as actually observed by the engine: the CP15
        readback from setup, the CP15 value held when the original MRC was
        reached, the CPU-produced R0 after the MRC executed, and the guest's
        real byte mask of the TLS slot. None when the mode is not
        kernel-tls (the baseline reports no thread context at all)."""
        if self.primary_thread_context_snapshot is not None:
            return copy.deepcopy(self.primary_thread_context_snapshot)
        if self.kernel is None or self.kernel.thread_state is None:
            return None
        ts = self.kernel.thread_state
        rec = ts.as_record()
        rec['cpreg_setup_readback'] = self.cpreg_setup
        rec['cpreg_at_mrc'] = self.cpreg_at_mrc
        rec['mrc_native_execution'] = self.mrc_executed
        rec['page_note'] = getattr(self.kernel, 'thread_state_page_note', None)
        rec['cpu_model'] = self.cpu_model_record
        rec['fp_context'] = self.fp_context_record
        rec['vmsr_native_execution'] = self.vmsr_executed
        return rec

    def _engine_fault_detail(self, e: UcError) -> dict:
        """Complete scene for a fault the ENGINE raised on its own.

        The code hook runs before every instruction and has already recorded
        the bytes of the instruction the engine was about to execute, so the
        refused instruction is recovered from that record -- not guessed. The
        host never executes or emulates it.
        """
        assert self.uc is not None
        pc = self.uc.reg_read(UC_ARM_REG_PC)
        cpsr = self.uc.reg_read(UC_ARM_REG_CPSR)
        t_bit = (cpsr >> 5) & 1
        detail = {'pc': pc, 'file_off': self.file_off(pc),
                  'mode': 'thumb' if t_bit else 'arm',
                  'cpsr': cpsr,
                  'engine_error': str(e), 'errno': getattr(e, 'errno', None),
                  'bytes': None, 'mnemonic': None, 'op_str': None}
        if self.ring and self.ring[-1]['pc'] == pc:
            rec = self.ring[-1]
            detail['bytes'] = rec['bytes']
            md = self.thumb_md if rec['mode'] == 'thumb' else self.arm_md
            try:
                ins = next(md.disasm(bytes.fromhex(rec['bytes']), pc))
            except StopIteration:
                ins = None
            if ins is not None:
                detail['mnemonic'] = ins.mnemonic
                detail['op_str'] = ins.op_str
        return detail

    @staticmethod
    def errno_to_category(e: UcError) -> str:
        code = getattr(e, 'errno', None)
        if code in (UC_ERR_READ_UNMAPPED, UC_ERR_WRITE_UNMAPPED,
                    UC_ERR_FETCH_UNMAPPED):
            return 'unmapped_access'
        if code in (UC_ERR_READ_PROT, UC_ERR_WRITE_PROT, UC_ERR_FETCH_PROT):
            return 'permission_violation'
        if code == UC_ERR_INSN_INVALID:
            return 'invalid_instruction'
        return 'tool_error'


def _svc_immediate(ins) -> int | None:
    """Immediate operand of an SVC instruction, decoded from Capstone's
    operands (CS_OP_IMM), not from its rendered text.

    Capstone 5 renders `svc #2` as '#2' and `svc #0x21` as '#0x21', so a
    text parser that only accepts '#0x…' loses the decimal form (the real
    `svc #2` at 0x12b12c was reported with a None number). The operand carries
    the integer for both forms; the text parse is only a fallback and accepts
    decimal and hex.
    """
    try:
        ops = list(ins.operands)
    except capstone.CsError:
        ops = []  # detail not enabled: fall back to the rendered text below
    for op in ops:
        if op.type == CS_OP_IMM:
            return int(op.imm) & 0xFFFFFFFF
    s = (ins.op_str or '').strip().removeprefix('#')
    try:
        return int(s, 0) & 0xFFFFFFFF  # decimal or 0x-prefixed
    except ValueError:
        return None


def _svc_number_from_text(op_str: str) -> int | None:
    """Fallback SVC number parse for a recorded stop detail (decimal or hex)."""
    s = (op_str or '').strip().removeprefix('#')
    try:
        return int(s, 0) & 0xFFFFFFFF
    except ValueError:
        return None


def _svc_annotation(stop: str, detail: dict) -> dict:
    """Label a fail-closed SVC stop with its independently verified 3DS service
    name, when the operand matches a verified number. This is an annotation of
    the boundary dependency only; it does not mean the service ran or that the
    game reached any later state."""
    if stop not in ('svc_unhandled', 'system_clock_failclosed', 'handle_op_failclosed', 'memory_control_failclosed',
                    'srv_connect_failclosed', 'srv_ipc_failclosed',
                    'srv_ipc_unimplemented', 'thread_id_failclosed', 'thread_wait_failclosed', 'apt_mutex_failclosed'):
        return {}
    num = detail.get('svc_immediate')
    if not isinstance(num, int):
        num = _svc_number_from_text(detail.get('op_str', ''))
    if num is None:
        return {}
    if stop == 'srv_ipc_unimplemented':
        note = ('the request was reached and CAPTURED from the TLS command buffer, '
                'but the service was NOT answered: no reply and no implicit success')
    elif stop in ('srv_connect_failclosed', 'srv_ipc_failclosed',
                  'thread_id_failclosed'):
        note = ('the service was reached but refused fail-closed before it could '
                'answer; nothing was returned to the guest')
    else:
        note = 'dependency label only; the service was NOT executed'
    known = KNOWN_3DS_SVC.get(num)
    if known is None:
        return {'svc_number': hex(num), 'name': None, 'note':
                'unverified SVC number; no name asserted'}
    return {'svc_number': hex(num), 'name': known[0], 'contract': known[1],
            'note': note}


def build_report(args, layout: dict, run: dict, code_hash: str, trace_hash: str,
                 out_dir: Path) -> dict:
    lay = layout
    stop = run['stop_category']
    detail = run['stop_detail']
    cfg = run.get('initial_configured') or {}
    first = run.get('first_instruction_observed') or {}
    cfg_cpsr = cfg.get('cpsr', 0)
    fp = run.get('fp_context') or {}
    fp_state = fp.get('after') or {}
    if 'fpscr' in fp_state:
        vfp_fpscr = {
            'value': f"0x{fp_state['fpscr']:08x}",
            'source': ('actual reg_read of FPSCR after setup; the host never pre-writes '
                       'FPSCR, so this is the engine value the original guest starts '
                       'from'),
        }
    else:
        vfp_fpscr = {
            'value': 'unknown (engine value not recorded)',
            'source': 'FPSCR readback missing',
        }
    if fp.get('policy') == 'kernel-enabled-vfp':
        vfp_fpscr['note'] = ('not a real-3DS capture and not host-initialized to '
                             '0x03000000; the original guest `vmsr fpscr,r0` is the '
                             'only writer of FPSCR in this run')
    else:
        vfp_fpscr['note'] = ('UNKNOWN real-hardware value; left at the backend value, '
                             'not forced, so any early VFP use surfaces as a block')
    return {
        'schema': 'mhxx-code-boot/2',
        'task': 'original .code boot trace on host Unicorn to first platform block',
        'tool': {
            'python': sys.version.split()[0],
            'unicorn': __import__('unicorn').__version__ if hasattr(__import__('unicorn'), '__version__') else '2.1.4',
            'capstone': capstone.__version__,
            'tool_file': str(Path(__file__).resolve()),
        },
        'inputs': {
            'code': {'path': str(args.code), 'size': lay['file']['size'], 'sha256': code_hash},
            'exheader': {'path': str(args.exheader), 'size': 1024,
                          'sha256': hashlib.sha256(Path(args.exheader).read_bytes()).hexdigest()},
            'crs': {'path': str(args.crs), 'module_name': lay['crs_module_name'],
                     'sha256': hashlib.sha256(Path(args.crs).read_bytes()).hexdigest()},
        },
        'layout': lay,
        'cpu_model': run.get('cpu_model'),
        'fp_context': run.get('fp_context'),
        'initial_state': {
            'provenance': ('host-synthesized launch environment, NOT a real-hardware '
                            'capture; values below are read back from the engine'),
            'configured_after_setup': {
                'pc': hex(cfg.get('pc', 0)),
                'sp': hex(cfg.get('sp', 0)),
                'lr': hex(cfg.get('lr', 0)),
                'cpsr': hex(cfg_cpsr),
                'mode': hex(cfg.get('mode', 0)),
                'mode_name': {0x10: 'USER', 0x13: 'SVC', 0x1D: 'SYSTEM',
                               0x12: 'IRQ', 0x11: 'FIQ', 0x00: 'reset'}.get(cfg.get('mode', 0), f"0x{cfg.get('mode', 0):x}"),
                't_bit': cfg.get('t_bit'),
                'source': (f'CPSR_USER_ARM=0x{CPSR_USER_ARM:x} (mode USER 0x10, T=0/ARM, E=0/LE, '
                            'I/F=1 selected, flags 0); SP set after CPSR so it lands '
                            'in the USER bank'),
            },
            'first_instruction_observed': {
                'pc': hex(first.get('pc', 0)),
                'cpsr': hex(first.get('cpsr', 0)),
                'mode': hex(first.get('mode', 0)),
                't_bit': first.get('t_bit'),
                'sp': hex(first.get('sp', 0)),
                'lr': hex(first.get('lr', 0)),
                'source': 'read from the VM at the first executed instruction',
            },
            'vfp_fpscr': vfp_fpscr,
        },
        'execution': {
            'max_instructions': run['budget'],
            'instruction_count': run['instruction_count'],
            'instruction_count_semantics': run.get('count_semantics'),
            'elapsed_seconds': run['elapsed_seconds'],
            'stop_category': stop,
            # The SAME judgement main() uses for its exit code (one helper).
            'stop_is_expected_platform_stop': stop_is_expected_platform_stop(stop, detail),
            'stop_detail': detail,
            'stop_annotation': _svc_annotation(stop, detail),
            'stopped_pc': hex(run['pc_at_stop']),
            'stopped_pc_file_off': detail.get('file_off'),
            'registers_at_stop': {k: hex(v) for k, v in run['registers_at_stop'].items()},
            'mode_at_stop': run['mode_at_stop'],
            'mode_transitions': run['mode_transitions'],
        },
        'control_flow': {
            'note': ('bounded call-candidate/branch event list; returns are labeled '
                     'inferred when a branch target equals the LR the engine '
                     'actually holds. Not a precise symbol backtrace; pop/ldm-pc '
                     'returns are not individually resolved.'),
            'events': run['events'],
            'call_candidates_remaining': run['call_candidates_remaining'],
        },
        'bss_write_stats': run['bss_write_stats'],
        'segment_write_bytes': run['segment_write_bytes'],
        'kernel': {
            'mode': run.get('kernel_mode', 'none'),
            'srv_protocol': (run.get('srv_connect') or {}).get('srv_protocol', 'none'),
            'description': ('host-simulated kernel adaptation with real object state and '
                            'lifecycle; mode minimal-arbiter implements SVC 0x21 '
                            'CreateAddressArbiter, mode minimal-memory-query inherits it '
                            'and additionally answers SVC 0x02 QueryMemory from the VMA '
                            'model below, mode minimal-process-info inherits both and '
                            'additionally answers SVC 0x2B GetProcessInfo for this '
                            'process\' pseudo-handle with type 20 from the real-exheader '
                            'ProcessState, and mode minimal-srv-connect inherits all of '
                            'them and additionally registers the ONE named port srv: '
                            'with a server-side service object and answers SVC 0x2D '
                            'ConnectToPort for that name only (creating a real '
                            'ClientSession/ServerSession pair and an object-backed '
                            'handle). SVC 0x32 SendSyncRequest is answered ONLY when '
                            'the srv protocol is opted in (--srv-protocol '
                            'register-client), and then ONLY for srv: command 1 '
                            '(RegisterClient): the request header must be exactly '
                            '0x00010002 and the descriptor exactly 0x20, the session '
                            'is bound to this host kernel\'s synthetic process PID and '
                            'the reply 0x00010040/0 is written into the client command '
                            'buffer. No other IPC command is answered and no error '
                            'reply is ever fabricated. SVC 0x37 GetThreadId is answered '
                            'ONLY when --thread-queries current-id is opted in, and then '
                            'ONLY for the libctru pseudo-current-thread handle '
                            '0xFFFF8000 of the one ThreadState this kernel carries: the '
                            'returned id is the value allocated on that ThreadState at '
                            'creation (never per query, never a constant, never the '
                            'TLS base), and every other handle fails closed. NOT a real '
                            '3DS/Vita '
                            'kernel; the handles are identifiers of this simulated '
                            'process, the PID is a host allocation (not a retail PID) '
                            'and the VMA model is this host kernel\'s, not a '
                            'captured 3DS address space'),
            'object_table': run.get('object_table'),
            'handled_svcs': run.get('handled_svcs', []),
            'guest_store_observations': run.get('guest_store_observations', []),
            'global_arbiter_handle': run.get('global_arbiter_handle', {}),
            'tls_base_global': run.get('tls_base_global'),
            'memory_map': run.get('memory_map'),
            'memory_map_engine_check': run.get('memory_map_engine_check'),
            'memory_queries': run.get('memory_queries', []),
            'memory_query_store_observations': run.get('memory_query_store_observations', []),
            'process': run.get('process'),
            'thread_id': run.get('thread_id'),
            'srv_connect': run.get('srv_connect'),
            'note': ('this is host execution of the ORIGINAL .code with this round\'s '
                     'in-scope kernel adaptation; it is NOT a Vita game port, and the '
                     'original resources/menu/module flags below remain false unless the '
                     'guest genuinely reached them'),
        },
        'thread_context': run.get('thread_context'),
        'tls_initialization': run.get('tls_initialization'),
        'vmsr_native_execution': run.get('vmsr_native_execution'),
        'system_profile': run.get('system_profile'),
        'resource_limits': run.get('resource_limits'),
        'memory_control': run.get('memory_control'),
        'system_clock': run.get('system_clock'),
        'handle_ops': run.get('handle_ops'),
        'sync_objects': run.get('sync_objects'),
        'sync_events': run.get('sync_events'),
        'srv_notification': run.get('srv_notification'),
        'service_handles': run.get('service_handles'),
        'ndm_service': run.get('ndm_service'),
        'fs_user_service': run.get('fs_user_service'),
        'fs_user_registration': run.get('fs_user_registration'),
        'fs_user_priority': run.get('fs_user_priority'),
        'ndm_daemons': run.get('ndm_daemons'),
        'apt_init': run.get('apt_init'),
        'apt_screen_capture': run.get('apt_screen_capture'),
        'apt_target_platform': run.get('apt_target_platform'),
        'clear_event': run.get('clear_event', []),
        'wait_n': run.get('wait_n'),
        'wait_n_block': run.get('wait_n_block'),
        'apt_lock': run.get('apt_lock'),
        'apt_glance': run.get('apt_glance'),
        'apt_mutex': run.get('apt_mutex'),
        'apt_mutex_reacquire': run.get('apt_mutex_reacquire'),
        'mutex_release': run.get('mutex_release'),
        'address_arbitration': run.get('address_arbitration'),
        'threading': run.get('threading'),
        'watch_observation_policy': run.get('watch_observation_policy'),
        'claims': {
            'game_booted': False,
            'menu_running': False,
            'original_resource_read': False,
            'module_linked': False,
            'drawing': False,
            'note': ('execution stopped at the next unimplemented platform boundary of '
                     'this run; nothing beyond that boundary was executed'),
        },
        'budget_semantics': 'guest instruction budget inside the VM; not a subagent timeout',
        'trace': {
            'trace_file': str(out_dir / 'trace.json'),
            'trace_sha256': trace_hash,
            'ring_size': len(run['trace_ring_decoded']),
            'event_count': len(run['events']),
            'bounded': True,
        },
        'exit_semantics': {
            '0': 'expected platform stop (fail-closed boundary reached and recorded)',
            '3': 'stopped_budget (budget exhausted before any platform stop)',
            '2': 'tool/loader error',
            'note': 'exit 0 does NOT mean the game passed any check',
        },
        'output_hashes': {
            'report_note': 'sha256 of this report file is printed to stdout after writing',
        },
    }


def ipc_reply_sent_state(ipc: dict):
    """True/False exactly as the record states it; None when it does not state it.

    A missing key or an explicit None is UNKNOWN: it is never printed as False,
    "no reply" or a success, and it is never defaulted to a bool.
    """
    value = ipc.get('reply_sent')
    return value if (value is True or value is False) else None


def ipc_bound_pid_summary(ipc: dict) -> str:
    """Server PID binding summary built from FIELD PRESENCE only.

    A service record that never records a binding (e.g. the APT GlanceParameter
    transaction) prints n/a; no PID, 0 or placeholder is invented for it.
    """
    has_before, has_after = 'bound_pid_before' in ipc, 'bound_pid_after' in ipc
    if has_before and has_after:
        return f'bound_pid={ipc["bound_pid_before"]}->{ipc["bound_pid_after"]}'
    if has_before:
        return (f'bound_pid={ipc["bound_pid_before"]}->unrecorded '
                '(this service records no post-request binding)')
    if has_after:
        return (f'bound_pid=unrecorded->{ipc["bound_pid_after"]} '
                '(this service records no pre-request binding)')
    return 'bound_pid=n/a (no server PID binding is recorded for this service)'


def ipc_reply_summary(ipc: dict) -> str:
    """One stdout line for the recorded IPC reply state (unknown is never False)."""
    state = ipc_reply_sent_state(ipc)
    if state is None:
        return (f'code_boot: ipc reply_sent=unknown reason={ipc.get("reason")} '
                '(reply state not recorded; no success and no refusal is implied)')
    if state is False:
        return (f'code_boot: ipc reply_sent=False reason={ipc.get("reason")} '
                '(no reply, no implicit success)')
    rep = ipc.get('reply') or {}
    parts = ['code_boot: ipc reply_sent=True']
    if 'header' in rep:
        parts.append(f'header={rep["header"]}')
    if 'service_result' in rep:
        parts.append(f'service_result={rep["service_result"]}')
    if 'byte_length' in rep:
        parts.append(f'bytes={rep["byte_length"]}')
    parts.append(f'transport_result={ipc.get("transport_result")}')
    if 'translated_request' in ipc:
        parts.append(f'translated={(ipc.get("translated_request") or {}).get("words")}')
    parts.append(ipc_bound_pid_summary(ipc))
    return ' '.join(parts)


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description='Host Unicorn boot trace of the original .code image')
    ap.add_argument('--code', required=True, type=Path)
    ap.add_argument('--exheader', required=True, type=Path)
    ap.add_argument('--crs', required=True, type=Path)
    ap.add_argument('--out', required=True, type=Path)
    ap.add_argument('--max-instructions', type=int, default=DEFAULT_MAX_INSTRUCTIONS)
    ap.add_argument('--expect-code-hash', default=None)
    ap.add_argument('--trace-ring', type=int, default=DEFAULT_TRACE_RING)
    ap.add_argument('--event-limit', type=int, default=DEFAULT_EVENT_LIMIT)
    ap.add_argument('--kernel', choices=['none', 'minimal-arbiter', 'minimal-memory-query',
                                          'minimal-process-info', 'minimal-srv-connect'],
                    default='none',
                    help='kernel adaptation: none (default, first-SVC stop), '
                         'minimal-arbiter (dispatches SVC 0x21 CreateAddressArbiter '
                         'with a real allocated object), minimal-memory-query '
                         '(inherits minimal-arbiter and additionally answers SVC 0x02 '
                         'QueryMemory from this host kernel\'s VMA model), '
                         'minimal-process-info (inherits both and additionally answers '
                         'SVC 0x2B GetProcessInfo for the pseudo-current process with '
                         'type 20 from the real-exheader ProcessState), or '
                         'minimal-srv-connect (inherits all of them and additionally '
                         'registers the one named port srv: with a server-side service '
                         'object and answers SVC 0x2D ConnectToPort for that name only; '
                         'SVC 0x32 SendSyncRequest still stops -- no IPC is answered). '
                         'Every other SVC, port name and GetProcessInfo request still '
                         'stops')
    ap.add_argument('--thread-context', choices=['none', 'kernel-tls'], default='none',
                    help='opt-in guest thread environment. kernel-tls (requires an '
                         'arbiter-family --kernel mode) allocates a real per-thread TLS '
                         'block for the guest main thread and programs TPIDRURO so the '
                         'original mrc p15,#0,r0,c13,c0,#3 executes on the CPU. '
                         'none (default) keeps the baseline: every coprocessor access '
                         'still stops')
    ap.add_argument('--cpu', choices=sorted(CPU_MODELS), default='unicorn-default',
                    help='CPU model fixed at Uc construction. unicorn-default (default) '
                         'is the legacy baseline (engine default; Cortex-A15 on '
                         'Unicorn 2.1.4) kept for comparability; arm11mpcore is the '
                         'explicit ARMv6K/VFPv2-class model matching the original 3DS '
                         'ARM11. The report records the actual ctl_get_cpu_model() '
                         'readback, never the requested name')
    ap.add_argument('--fp-context', choices=list(kernel_3ds.FP_CONTEXTS), default='none',
                    help='FP launch policy. none (default) writes nothing, so an '
                         'original VFP access is a fail-closed stop. '
                         'kernel-enabled-vfp (requires --thread-context kernel-tls) '
                         'grants CP10/CP11 full access in CPACR and sets FPEXC.EN, '
                         'preserving all other bits, and leaves FPSCR untouched so '
                         'only the original guest vmsr writes it. This is a host '
                         'guest-kernel policy, NOT a captured real-3DS state')
    srv_protocol_choices = list(kernel_3ds.SRV_PROTOCOLS)
    _ = ap.add_argument(
        '--srv-protocol', choices=srv_protocol_choices, default='none',
        help='opt-in srv: IPC protocol support. none (default) keeps the accepted '
             'boundary: SVC 0x32 SendSyncRequest stops the run with the request '
             'captured and NO reply. register-client (requires --kernel '
             'minimal-srv-connect, --process-context ctr-exheader and '
             '--thread-context kernel-tls) answers EXACTLY ONE command -- srv: '
             'command 1 (RegisterClient) -- with the Luma3DS/3ds_sm-compatible '
             'whole-word header (0x00010002) and descriptor (0x20) match: the '
             'session is bound to the synthetic process PID of this host guest '
             'kernel and the reply 0x00010040/0 is written into the client '
             'command buffer. No other command, no ACL and no privilege is added; '
             'every other request still stops the run without a reply. '
             'app-notifications explicitly selects host-launch-sm34, registers the real '
             'exheader ACL before guest launch and additionally answers exact command2 '
             'with a shared unsignalled service-owned semaphore; no other services'),
    ap.add_argument('--process-context', choices=['none', 'ctr-exheader'], default='none',
                    help='opt-in guest process layout from the REAL exheader. none '
                         '(default) keeps the baseline host-synthesized stack. '
                         'ctr-exheader (requires --kernel minimal-process-info) parses the '
                         'exheader ARM11 kernel-capability release descriptor and '
                         'stack_size, places the ONLY stack at HEAP_VADDR_END-stack_size '
                         '(the reference kernel rule) and feeds SVC 0x2B type 20. It is '
                         'an emulated profile from the real exheader, NOT a hardware '
                         'capture; the old host stack is not mapped in this mode')
    ap.add_argument('--thread-queries', choices=list(kernel_3ds.THREAD_QUERIES),
                    default='none',
                    help='opt-in thread-service policy. none (default) keeps the '
                         'accepted boundary: SVC 0x37 GetThreadId stops the run '
                         'as an unhandled service. current-id (requires '
                         '--thread-context kernel-tls) answers SVC 0x37 for the '
                         'libctru pseudo-current-thread handle 0xFFFF8000 only, '
                         'returning the id this host kernel allocated on the ONE '
                         'ThreadState when the guest main thread was created. No '
                         'thread handle is created, no scheduler is added and '
                         'every other handle fails closed')
    ap.add_argument('--system-profile', choices=['none', 'old3ds-exheader'],
                    default='none',
                    help='opt-in guest system configuration. none (default) maps '
                         'no CONFIG_MEMORY page: the accepted 0x1FF80040 '
                         'unmapped-read boundary is unchanged. '
                         'old3ds-exheader (requires a memory-query kernel mode) '
                         'parses the REAL exheader ARM11 system-local caps '
                         '(system_mode = flags0 bits[4:7] at offset 0x20E), '
                         'selects the matching row of the Old 3DS '
                         'memory_region_sizes table (fail-closed for the unused '
                         'row 1, the New 3DS rows 6/7 and any undefined value) '
                         'and maps exactly one READ-ONLY 0x1000 page at '
                         '0x1FF80000 with ONLY the four region fields known '
                         '(APPMEMTYPE +0x30, APPMEMALLOC +0x40, SYSMEMALLOC '
                         '+0x44, BASEMEMALLOC +0x48 = 16 bytes); every other '
                         'byte stays unknown and a guest read of it stops the '
                         'run. The Old/New choice is this explicit host '
                         'profile, never inferred from the title')
    ap.add_argument('--config-unit-info',
                    choices=list(system_3ds.UNIT_INFO_POLICIES), default='none',
                    help='opt-in CONFIG_MEMORY unit-info byte at page birth. none '
                         '(default) keeps the accepted boundary: offset 0x14 stays '
                         'UNKNOWN and a guest read of it still stops the run with '
                         'config_memory_unknown_read. azahar-retail (requires '
                         '--system-profile old3ds-exheader) marks EXACTLY the one '
                         'u8 at offset 0x14 as known with value 0x1, taken from the '
                         'pinned reference emulator declaration (config_mem.h:29 '
                         'u8 unit_info // 14; config_mem.cpp:22 '
                         'config_mem.unit_info = 0x1, values extracted from '
                         'firmware 11.17.0-50E). That assignment is a declared '
                         'EMULATOR initialization policy, NOT a hardware/'
                         'device-model/exheader observation and not proof of a '
                         'retail Old3DS; the engine memset zero fill is NOT '
                         'adopted, so 0x13, 0x15, the firmware/version words and '
                         'every other byte stay unknown and fail closed. The '
                         'byte is written once at birth (before the page is '
                         'mapped and written into the guest) and the original '
                         'LDRB is then executed by the engine natively; nothing '
                         'patches memory/registers or skips an instruction. The '
                         'four u32 region fields and every other option keep '
                         'their default meaning')
    ap.add_argument('--resource-limits', choices=list(kernel_3ds.Kernel3DS.RESOURCE_LIMIT_POLICIES),
                    default='none',
                    help='opt-in Application resource-limit services. none (default) '
                         'keeps the accepted boundary: SVC 0x38/0x3A/0x23 stop the run. '
                         'application-commit (requires --kernel minimal-srv-connect, '
                         '--process-context ctr-exheader and --system-profile '
                         'old3ds-exheader) answers exactly three resource services for '
                         'this process\'s own Application category: SVC 0x38 '
                         'GetResourceLimit mints a new typed query handle to the '
                         'shared Application backing (the pseudo-current process '
                         'handle only; the charges are never reset), SVC 0x3A '
                         'GetResourceLimitCurrentValues answers the single name id 1 '
                         '(Commit) and writes the seeded s64 into the caller\'s values '
                         'array, and SVC 0x23 CloseHandle drops the query reference '
                         'while the backing and its charges survive. The initial '
                         'Commit value is computed from THIS run\'s actual mapped '
                         'page ranges (text/rodata/data/BSS/stack), with the config '
                         'page and TLS page explicitly excluded, and verified to be '
                         'within the APPMEMALLOC capacity. Every other resource '
                         'type id, count, category, or wrong-kind/unknown/pseudo/'
                         'closed handle fails closed. No ControlMemory, no other '
                         'resource type, no scheduler and no UI are added')
    ap.add_argument('--mutex-waits', choices=list(apt_mutex_3ds.POLICIES), default='none',
                    help='apt-unlocked: first Acquire; apt-unlocked-and-contended: also defer '
                         'narrow secondary wait; apt-unlocked-contended-reacquire: that combined '
                         'superset plus the narrow unlocked-contended RE-acquire (priority 63 -> '
                         '48, real primary owner, no waiter/Ready competitor); no wake')
    ap.add_argument('--mutex-release', choices=['none', 'apt-single-waiter',
                                                'apt-transfer-and-owner-release',
                                                'apt-transfer-owner-primary-cycle'],
                    default='none',
                    help='opt-in narrow APT mutex Release: apt-single-waiter = owner to the one '
                         'queued waiter transfer only; apt-transfer-and-owner-release = that same '
                         'transfer plus the later owner-held/no-waiter release (no wake, no '
                         'preemption); apt-transfer-owner-primary-cycle = the same two plus the '
                         'explicit PRIMARY-thread no-waiter release (mutex priority stays the stale '
                         '48, zero Ready competitors) and the 48 reacquire, never enabled implicitly')
    ap.add_argument('--address-arbitration', choices=['none', 'signal-all-empty'],
                    default='none',
                    help='signal-all-empty: opt-in SVC 0x22 type 0 Signal with R3 signed -1 ONLY, '
                         'for the typed AddressArbiter of this process whose wait set has been '
                         'empty since the ACTUAL SVC 0x21 creation (zero woken threads, no tick '
                         'compensation because the current priority must be < 49, no context '
                         'switch, no guest word read or written). Wait/timeout/increment/decrement, '
                         'non-empty wait sets, >= 49 priority and unknown handles fail closed. '
                         'Requires --kernel minimal-* , --threading create-preempt-core0-page8, '
                         '--thread-context kernel-tls and the srv: process identity of '
                         '--srv-protocol (register-client or app-notifications); nothing is '
                         'auto-configured')
    ap.add_argument('--apt-init', choices=['none', 'application-first'], default='none',
                    help='first Application Initialize only; no other APT commands')
    ap.add_argument('--apt-lock', choices=list(apt_lock_3ds.POLICIES), default='none',
                    help='get-lock-attr0: startup service-owned unlocked mutex, exact24B COPY reply; no Acquire or other APT commands')
    ap.add_argument('--apt-parameters', choices=list(kernel_3ds.APT_PARAMETER_POLICIES),
                    default='none',
                    help='opt-in APT parameter service. none (default) keeps the accepted '
                         'apt_command_unimplemented boundary: command E GlanceParameter stops '
                         'the run with no reply. glance-wakeup answers ONLY command E for the '
                         'exact ApplicationFirst Wakeup pending subset (sender0/dest300/'
                         'signal1/empty buffer/null object): the 36B translated reply and the '
                         '4096B zero static payload are written into the guest buffer, the '
                         'null MOVE allocates no handle, pending/events are not consumed and '
                         'the guest continues at the SVC return. Every other command, a '
                         'missing/different pending, DSP signals, an object-bearing or '
                         'nonempty buffer and an unknown TLS table still fail closed with no '
                         'fabricated Result. It requires --kernel minimal-srv-connect, '
                         '--process-context ctr-exheader, --thread-context kernel-tls, '
                         '--fp-context kernel-enabled-vfp, --srv-protocol app-notifications, '
                         '--service-handles apt-a, --apt-lock get-lock-attr0, --mutex-waits '
                         'apt-unlocked, --apt-init application-first and a real --threading '
                         'policy; nothing is enabled implicitly')
    ap.add_argument('--apt-screen-capture',
                    choices=list(kernel_3ds.APT_SCREEN_CAPTURE_POLICIES), default='none',
                    help='opt-in APT:A SetScreenCapturePostPermission (command 0x55) model. '
                         'none (default) keeps the accepted apt_command_unimplemented '
                         'boundary: the request stops the run with no reply. set-zero answers '
                         'ONLY the actual input u32==0 of a fully guest-known 8B request in '
                         'the current TLS command buffer: the 8B reply (header 0x00550040 + '
                         'Result 0) is really written and read back, the shared APT-module '
                         'field screen_capture_post_permission is assigned the KNOWN value 0 '
                         '(initially unknown; the Azahar CleanThePermission=0 initializer is '
                         'an emulator default with a verify-TODO and is never seeded), R0=0 / '
                         'PC=svc+4 return with the rest of the CPU/CP15 unchanged, and the '
                         'original caller\'s own LDR of reply word 1 is observed through the '
                         'engine read hook. A non-zero/partial request, Get (0x56), a foreign '
                         'or unbound-ownership session, an unsupported stored value and any '
                         'unverified caller shape fail closed with no reply and no write. It '
                         'requires --kernel minimal-srv-connect, --process-context '
                         'ctr-exheader, --thread-context kernel-tls, --srv-protocol '
                         'app-notifications and --service-handles apt-a; nothing is enabled '
                         'implicitly. This is NOT a screenshot/UI implementation')
    ap.add_argument('--apt-target-platform',
                    choices=list(kernel_3ds.APT_TARGET_PLATFORM_POLICIES), default='none',
                    help='opt-in APT:A GetTargetPlatform (command 0x101) model. none '
                         '(default) keeps the accepted apt_command_unimplemented boundary: '
                         'the request stops the run with no reply. old3ds-effective-target '
                         'answers ONLY the exact header 0x01010000 (0 normal / 0 translate '
                         'words, 4-byte declared span, all four request bytes guest-known) of '
                         'a typed owned APT:A session: the 12B reply (header 0x01010080 + '
                         'Result 0 + effective target 0) is really written and read back, '
                         'the replaceable provider owned by the shared APT:A backend records '
                         'its query, R0=0 / PC=svc+4 returns with the rest of the CPU/CP15 '
                         'unchanged, and the original caller (0x1012E2 cmp/blt/ldrb/strb/ldr) '
                         'is observed READ-ONLY: its ldr of reply word 1, its ldrb of reply '
                         'word 2 and its own strb through the caller out pointer are three '
                         'separate real engine events. The effective target is an explicit '
                         'HOST DECLARATION, not a hardware observation: no PTM/NS query, no '
                         'is_new_3ds/mode-blocked/PTM-initialized field and no inference from '
                         'the 80MiB backing or the exheader. Every other command/header/span/'
                         'ownership case fails closed with no Result. It requires --kernel '
                         'minimal-srv-connect, --process-context ctr-exheader, '
                         '--thread-context kernel-tls, --fp-context kernel-enabled-vfp, '
                         '--srv-protocol app-notifications, --service-handles apt-a (or '
                         'apt-a-and-ndm-u), --apt-lock get-lock-attr0, --apt-init '
                         'application-first and a real --threading policy; nothing is enabled '
                         'implicitly')
    ap.add_argument('--ndm-daemons', choices=list(kernel_3ds.ndm_daemons_3ds.POLICIES),
                    default='none',
                    help='opt-in host-state-only NDM daemon controller. none (default) '
                         'keeps the accepted ndm_command_unimplemented boundary: every '
                         'ndm:u business command stops the run with no reply and no state. '
                         'azahar-override-all-state answers ONLY command 0x14 '
                         'OverrideDefaultDaemons with a fully guest-written u32 mask of '
                         'exactly 0xF (default_daemon_bit_mask/daemon_bit_mask = 0xF, the '
                         'four status slots = Idle 1) and replies the real 8-byte '
                         '[0x00140040, 0] pair. Every other command/mask fails closed. '
                         'azahar-counter-zero-state is the explicit default-off second '
                         'policy: it ALSO models the four suspend counters as KNOWN 0 at '
                         'backend birth (pinned ndm_u.h:270 zero-initialisation, '
                         'operator-approved startup policy, recorded with provenance) '
                         'and therefore answers the first command 0x06 SuspendDaemons '
                         'with an exact bit mask of 0x6 (daemon_bit_mask = 0xF & ~0x6 = '
                         '0x9, counters 0 -> 1, status Suspended 3) and replies the real '
                         '8-byte [0x00060040, 0] pair; repeated suspends, unknown '
                         'counters, other masks and every other command still fail '
                         'closed. Both policies are host compatibility state only: no '
                         'daemon process, socket/network or hardware state is involved')
    ap.add_argument('--fs-user-init',
                    choices=list(kernel_3ds.fs_service_3ds.FS_INIT_POLICIES),
                    default='none',
                    help='opt-in fs:USER InitializeWithSdkVersion (command 0x861) client '
                         'registration. none (default) keeps the accepted '
                         'fs_user_command_unimplemented boundary: every command stops the '
                         'run with no reply. sdk-version-current-caller answers ONLY the '
                         'exact 16-byte header 0x08610042 request (1 normal = SDK '
                         '0x0B0500C8, translate 0x20 IPC_Desc_CurProcessId + one ignored '
                         'CallingPid placeholder) of an owned typed fs:USER session: the '
                         'ONE persisted change is the per-session ClientSlot.program_id '
                         '(u64, from the kernel ProcessState parsed from the real '
                         'exheader) and the 8-byte [0x08610040, 0] reply is written and '
                         'read back with R0=0 / PC=svc+4. The SDK-version word is only '
                         'LOGGED by the pinned source and is NEVER persisted as a model '
                         'field; initialized/archives/RomFS/file I/O stay None and the '
                         'server session stays unbound 0xFFFFFFFF. Command 0x801, other '
                         'SDK versions/descriptors/extra words and unknown bytes fail '
                         'closed with no Result. It requires --service-handles '
                         'apt-a-and-ndm-u-and-fs-user, --threading, '
                         '--kernel minimal-srv-connect, --process-context ctr-exheader, '
                         '--thread-context kernel-tls and --srv-protocol '
                         'app-notifications; nothing is enabled implicitly')
    ap.add_argument('--fs-user-priority',
                    choices=list(kernel_3ds.fs_service_3ds.FS_USER_PRIORITY_POLICIES),
                    default='none',
                    help='opt-in fs:USER SetPriority (command 0x862). none (default) '
                         'keeps the accepted fs_user_command_unimplemented boundary: '
                         'the command stops the run with no reply. set-zero answers '
                         'ONLY the exact 8-byte header 0x08620040 request whose ONE '
                         'normal word is the u32 zero of an owned typed fs:USER '
                         'session: the ONE persisted change is the SHARED FS SERVICE '
                         'OBJECT priority (unknown -> 0, azahar fs_user.h:770 - not a '
                         'ClientSlot, thread or archive priority; the source u32 '
                         'sentinel 0xFFFFFFFF is never adopted and 0 is never seeded) '
                         'and the 8-byte [0x08620040, 0] reply is written and read '
                         'back with R0=0 / PC=svc+4. That reply is BYTE-IDENTICAL to '
                         'the request, so the write is proven by the mem_write '
                         'readback, the kernel-write ledger entry and the independent '
                         'model delta, never by a byte difference. No SDK version, no '
                         'ProgramResolver and no known program_id is required (the '
                         'pinned handler needs none); GetPriority 0x863, other u32 '
                         'values, other descriptors/extra words and unknown bytes fail '
                         'closed with no Result. It requires --service-handles '
                         'apt-a-and-ndm-u-and-fs-user, --threading, '
                         '--kernel minimal-srv-connect, --process-context ctr-exheader, '
                         '--thread-context kernel-tls and --srv-protocol '
                         'app-notifications; nothing is enabled implicitly')
    ap.add_argument('--service-handles', choices=list(service_handles_3ds.POLICIES), default='none',
                    help='apt-a: exact authorized srv cmd5 MOVE to registered APT:A max2; all APT commands unsupported')
    ap.add_argument('--thread-waits', choices=list(thread_wait_3ds.POLICIES), default='none',
                    help='notification-infinite: block secondary on own SM notification semaphore0/-1 and resume real Ready primary; no wake')
    ap.add_argument('--event-ops', choices=('none', 'clear-owned-oneshot'), default='none',
                    help='opt-in owned OneShot ClearEvent only')
    ap.add_argument('--wait-n', choices=('none', 'event-any-signaled', 'event-any-signaled-or-block'),
                    default='none',
                    help='opt-in three distinct OneShot events, wait-any infinite: event-any-signaled '
                         'returns one ready; event-any-signaled-or-block additionally defers a zero-ready '
                         'block with a real Ready-main restore (no wake/timeout/all-wait/Result)')
    ap.add_argument('--diagnose-wait-n', action='store_true',
                    help='read-only guarded observation at ARM SVC25 before optional WaitN execution')
    ap.add_argument('--tls-init', choices=list(tls_init_boot.tls.POLICIES), default='none',
                    help='explicit Azahar host TLS allocation zero (not hardware); requires real threading and arm11mpcore')
    ap.add_argument('--threading', choices=list(threading_3ds.POLICIES), default='none',
                    help='core0 strict preemption: default cap2 or page8 single TLS page; no general scheduler/Exit')
    ap.add_argument('--sync-events', choices=['none', 'event-create-oneshot'], default='none',
                    help='SVC17 initial unsignaled OneShot only; no event waits or signal')
    ap.add_argument('--sync-objects', choices=list(kernel_3ds.Kernel3DS.SYNC_OBJECT_POLICIES),
                    default='none', help='SVC13 canonical R1=0 only; typed unlocked Mutex count/handle; no waits/releases')
    ap.add_argument('--handle-ops', choices=list(kernel_3ds.Kernel3DS.HANDLE_OP_POLICIES),
                    default='none', help='current-thread-duplicate: SVC27 creates a typed ref '
                    'to the existing kernel current ThreadState from its pseudo handle or '
                    'an open same-backing ThreadRef; SVC23 drops only such refs; no new thread/TLS')
    ap.add_argument('--system-clock', choices=list(kernel_3ds.Kernel3DS.SYSTEM_CLOCK_POLICIES),
                    default='none', help='explicit SVC28 raw-u64 clock. none stops; '
                    'host-monotonic uses host elapsed monotonic_ns at fixed 268111856 Hz, '
                    'guest epoch zero at kernel-clock construction; NOT 3DS power-on or cycle-accurate time')
    ap.add_argument('--memory-control', choices=list(kernel_3ds.Kernel3DS.MEMORY_CONTROL_POLICIES),
                    default='none',
                    help='opt-in ControlMemory (SVC 0x01) policy. none (default) keeps '
                         'the accepted boundary: the svc stops the run. '
                         'application-commit (requires --kernel minimal-srv-connect, '
                         '--process-context ctr-exheader, --system-profile '
                         'old3ds-exheader and --resource-limits application-commit) '
                         'answers the ONE operation this round supports: a plain '
                         'COMMIT (op=3, the MEMORY_OPERATION mask without the LINEAR '
                         'bit, no region bits) with addr1=0, RW permissions and a '
                         'page-aligned size that fits the exheader-declared '
                         'APPLICATION range [0x08000000, 0x10000000) and the live '
                         'free extent AND the Application budget. On success the host '
                         'performs the REAL engine mapping (RW), the kernel-semantics '
                         'zero fill of the fresh heap, the VMA-model rebuild with the '
                         'new Private/RW region and the ledger charge as one '
                         'transaction, then writes R0=Result and R1=allocated '
                         'address and lets the ORIGINAL wrapper store the address '
                         'through the caller\'s out pointer. Everything else -- '
                         'FREE (op=1), a LINEAR commit under application-commit, a region bit, an '
                         'unpage-aligned size, an address outside the heap range, '
                         'a budget overflow, a non-APPLICATION region descriptor -- '
                         'stops the run fail-closed with its guest inputs recorded. '
                         'A completed COMMIT is not a running game: the run '
                         'continues until the next unknown SVC/IPC/CP15 boundary. '
                         'application-linear adds only automatic LINEAR COMMIT '
                         '(op=0x10003, addr0=addr1=0, RW3): a shared Application '
                         'guest-physical allocator seeded from actual loader maps '
                         'and ordinary commits selects a continuous low-first-fit '
                         'interval; actual Unicorn RW storage is bound as '
                         'Continuous7. No physical alias, GPU, specified-target '
                         'LINEAR, FREE or other operation is supported')
    args = ap.parse_args(argv)

    inputs = [args.code, args.exheader, args.crs]
    for p in inputs:
        if not p.is_file():
            print(f'tool error: missing input {p}', file=sys.stderr)
            return EXIT_TOOL_ERROR
    out = args.out.resolve()
    for p in inputs:
        rp = p.resolve()
        if out == rp or out in rp.parents or rp in out.parents:
            print(f'tool error: out dir {out} overlaps input {rp}', file=sys.stderr)
            return EXIT_TOOL_ERROR
    try:
        out.mkdir(parents=True, exist_ok=True)
        code = args.code.read_bytes()
        exh_blob = args.exheader.read_bytes()
        crs_blob = args.crs.read_bytes()
        code_hash = hashlib.sha256(code).hexdigest()
        exh = parse_exheader(exh_blob)
        crs = cro.parse_cro(args.crs, crs_blob)
        process_state = None
        if args.process_context == 'ctr-exheader':
            process_state = kernel_3ds.ProcessState.from_exheader(exh_blob)
        layout = build_layout(code, exh, crs, args.expect_code_hash, process_state)
    except (LoaderError, kernel_3ds.ProcessStateError, cro.CroError, OSError,
            struct.error) as e:
        print(f'loader error: {e}', file=sys.stderr)
        return EXIT_TOOL_ERROR

    if args.thread_context == 'kernel-tls' and args.kernel not in (
            'minimal-arbiter', 'minimal-memory-query', 'minimal-process-info',
            'minimal-srv-connect'):
        print('tool error: --thread-context kernel-tls requires an arbiter kernel mode '
              '(minimal-arbiter, minimal-memory-query, minimal-process-info or '
              'minimal-srv-connect)', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.kernel in ('minimal-process-info', 'minimal-srv-connect') \
            and args.process_context != 'ctr-exheader':
        print(f'tool error: --kernel {args.kernel} requires --process-context '
              'ctr-exheader (SVC 0x2B must not answer without the real exheader '
              'process layout, and the session owner record is built from it)',
              file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.process_context != 'none' and args.kernel not in (
            'minimal-process-info', 'minimal-srv-connect'):
        print('tool error: --process-context ctr-exheader requires '
              '--kernel minimal-process-info or minimal-srv-connect', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.fp_context != 'none' and args.thread_context != 'kernel-tls':
        print('tool error: --fp-context kernel-enabled-vfp requires '
              '--thread-context kernel-tls (the policy is recorded on the guest main '
              'thread)', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.srv_protocol != 'none':
        if args.kernel not in ('minimal-srv-connect',):
            print('tool error: --srv-protocol requires '
                  '--kernel minimal-srv-connect (the command is answered on a real '
                  'connected srv: session only)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        if args.process_context != 'ctr-exheader':
            print('tool error: --srv-protocol requires '
                  '--process-context ctr-exheader (the session owner identity is '
                  'carried by the ProcessState record)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        if args.thread_context != 'kernel-tls':
            print('tool error: --srv-protocol requires '
                  '--thread-context kernel-tls (the IPC command buffer lives in the '
                  'guest thread TLS block)', file=sys.stderr)
            return EXIT_TOOL_ERROR
    if args.thread_queries != 'none' and args.thread_context != 'kernel-tls':
        print(f'tool error: --thread-queries {args.thread_queries} requires '
              '--thread-context kernel-tls (SVC 0x37 is answered from the real '
              'ThreadState of the guest main thread, never from a constant)',
              file=sys.stderr)
        return EXIT_TOOL_ERROR
    system_state = None
    if args.config_unit_info != 'none' and args.system_profile != 'old3ds-exheader':
        print(f'tool error: --config-unit-info {args.config_unit_info} requires '
              '--system-profile old3ds-exheader (the UNITINFO byte is a field of '
              'that profile\'s read-only CONFIG_MEMORY page; the policy never '
              'enables the profile or any other flag implicitly)',
              file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.system_profile != 'none':
        if args.kernel not in kernel_3ds.Kernel3DS.MEMORY_QUERY_MODES:
            print('tool error: --system-profile old3ds-exheader requires a '
                  'memory-query kernel mode (minimal-memory-query, '
                  'minimal-process-info or minimal-srv-connect): the read-only '
                  'config page is registered in the guest VMA model that only '
                  'those modes build from the run\'s real engine mappings',
                  file=sys.stderr)
            return EXIT_TOOL_ERROR
        try:
            system_state = system_3ds.select_profile(exh_blob,
                                                     args.system_profile,
                                                     args.config_unit_info)
        except system_3ds.SystemProfileError as e:
            print(f'loader error: {e}', file=sys.stderr)
            return EXIT_TOOL_ERROR
    resource_limit_state = None
    if args.resource_limits != 'none':
        if args.kernel not in kernel_3ds.Kernel3DS.RESOURCE_LIMIT_MODES:
            print(f'tool error: --resource-limits {args.resource_limits} requires '
                  '--kernel minimal-srv-connect (the resource services are answered '
                  'on the current profile only)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        if args.process_context != 'ctr-exheader':
            print(f'tool error: --resource-limits {args.resource_limits} requires '
                  '--process-context ctr-exheader (the query resolves the '
                  'pseudo-current process to its real ProcessState)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        if args.system_profile != 'old3ds-exheader':
            print(f'tool error: --resource-limits {args.resource_limits} requires '
                  '--system-profile old3ds-exheader (the APPMEMALLOC capacity is the '
                  'selected layout row\'s APPLICATION region size)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        try:
            category = resource_3ds.parse_resource_limit_category(exh_blob)
            if category['raw'] != resource_3ds.RESOURCE_LIMIT_CATEGORY_APPLICATION:
                raise resource_3ds.ResourceLimitError(
                    f'this feature supports only the Application category (0x00); '
                    f'the exheader names category {category["raw"]} '
                    f"({category['name']!r})")
            if system_state is None:
                # Unreachable: the gate above requires --system-profile
                # old3ds-exheader, which constructs system_state. Guarded
                # explicitly so the capacity access below is never on None.
                raise resource_3ds.ResourceLimitError(
                    'internal: no system profile was constructed, but the '
                    'application-commit capacity requires one')
            capacity = system_state.sizes[0]
            resource_limit_state = resource_3ds.ResourceLimit(
                category['raw'], capacity,
                capacity_source=(
                    'the APPMEMALLOC field of the old3ds-exheader system profile: '
                    f'{capacity:#x} = the APPLICATION region size of the exheader-'
                    'declared layout row (memory.cpp:30-41 memory_region_sizes, '
                    'written by MemoryInit); the whole APPLICATION region capacity, '
                    'not a free/allocatable remainder'),
                name='Applications')
            resource_limit_state.category_exheader = category
        except resource_3ds.ResourceLimitError as e:
            print(f'loader error: {e}', file=sys.stderr)
            return EXIT_TOOL_ERROR
    if args.memory_control != 'none':
        if args.kernel not in kernel_3ds.Kernel3DS.MEMORY_CONTROL_MODES:
            print(f'tool error: --memory-control {args.memory_control} requires '
                  '--kernel minimal-srv-connect (the commit is answered on the '
                  'current profile only)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        if args.process_context != 'ctr-exheader':
            print(f'tool error: --memory-control {args.memory_control} requires '
                  '--process-context ctr-exheader (the commit target region is '
                  'the exheader MISC descriptor, not an inference)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        if args.system_profile != 'old3ds-exheader':
            print(f'tool error: --memory-control {args.memory_control} requires '
                  '--system-profile old3ds-exheader (the heap range is the '
                  'exheader-declared APPLICATION region)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        if args.resource_limits != 'application-commit' or resource_limit_state is None:
            print(f'tool error: --memory-control {args.memory_control} requires '
                  '--resource-limits application-commit (the commit charges this '
                  'process\'s Application budget; without it the charge has no '
                  'backing)', file=sys.stderr)
            return EXIT_TOOL_ERROR
        if (process_state is None or process_state.memory_region
                != kernel_3ds.MEMORY_REGION_APPLICATION):
            print('tool error: --memory-control application-commit requires an '
                  'exheader MISC descriptor naming the APPLICATION memory region '
                  '(this image\'s word is 0xFF000101 at index 9); the supplied '
                  f'process names region {process_state.memory_region if process_state is not None else None}',
                  file=sys.stderr)
            return EXIT_TOOL_ERROR
    if args.event_ops != 'none' and (args.kernel == 'none' or args.apt_init != 'application-first'
            or args.sync_events != 'event-create-oneshot' or args.threading not in threading_3ds.REAL_POLICIES):
        print('tool error: --event-ops requires kernel, application-first APT, OneShot events and ThreadManager', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.wait_n != 'none' and (args.apt_init != 'application-first'
            or args.sync_events != 'event-create-oneshot' or args.threading not in threading_3ds.REAL_POLICIES):
        print('tool error: --wait-n requires application-first APT, OneShot events and ThreadManager', file=sys.stderr)
        return EXIT_TOOL_ERROR
    apt_handles = service_handles_3ds.apt_enabled(args.service_handles)
    if args.wait_n == 'event-any-signaled-or-block':
        # The zero-ready block transaction needs the REAL transfer producer (a real
        # APT service mutex acquired by main and released to exactly one waiter, which
        # publishes the sealed Ready-main context), the APT ApplicationFirst object,
        # three OneShot Application events, the app-notifications process identity and
        # the page8 single-TLS-page ThreadManager. Nothing here is enabled implicitly.
        missing = []
        if args.kernel not in kernel_3ds.Kernel3DS.SRV_MODES:
            missing.append('--kernel minimal-srv-connect (srv service/process identity)')
        if args.process_context != 'ctr-exheader':
            missing.append('--process-context ctr-exheader (real exheader program id)')
        if args.thread_context != 'kernel-tls':
            missing.append('--thread-context kernel-tls')
        if args.fp_context != 'kernel-enabled-vfp':
            missing.append('--fp-context kernel-enabled-vfp')
        if args.threading != 'create-preempt-core0-page8':
            missing.append('--threading create-preempt-core0-page8 (single TLS page)')
        if args.srv_protocol != 'app-notifications':
            missing.append('--srv-protocol app-notifications (process identity + APT)')
        if not apt_handles:
            missing.append('--service-handles apt-a (or apt-a-and-ndm-u)')
        if args.apt_lock != 'get-lock-attr0':
            missing.append('--apt-lock get-lock-attr0')
        if args.mutex_waits not in apt_mutex_3ds.CONTENDED_WAIT_PROFILES:
            missing.append('--mutex-waits apt-unlocked-and-contended')
        if args.apt_init != 'application-first':
            missing.append('--apt-init application-first')
        if args.sync_events != 'event-create-oneshot':
            missing.append('--sync-events event-create-oneshot')
        if args.mutex_release not in ('apt-transfer-and-owner-release',
                                      'apt-transfer-owner-primary-cycle'):
            missing.append('--mutex-release apt-transfer-and-owner-release (Ready-context producer) '
                           'or apt-transfer-owner-primary-cycle (its strict superset)')
        if missing:
            print('tool error: --wait-n event-any-signaled-or-block requires the real transfer '
                  'producer and the APT/ThreadManager prerequisites: ' + '; '.join(missing),
                  file=sys.stderr)
            return EXIT_TOOL_ERROR
    if args.ndm_daemons != 'none' and (
            args.kernel not in kernel_3ds.Kernel3DS.SRV_MODES
            or args.process_context != 'ctr-exheader'
            or args.thread_context != 'kernel-tls'
            or args.srv_protocol != 'app-notifications'
            or not service_handles_3ds.ndm_enabled(args.service_handles)
            or args.threading == 'none'):
        print(f'tool error: --ndm-daemons {args.ndm_daemons} requires the real '
              'typed ndm:u endpoint and the deferred stopped-engine transaction '
              '(--kernel minimal-srv-connect, --process-context ctr-exheader, '
              '--thread-context kernel-tls, --srv-protocol app-notifications, '
              '--service-handles apt-a-and-ndm-u, --threading); nothing is enabled '
              'implicitly', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.apt_screen_capture != 'none' and (
            args.kernel not in kernel_3ds.Kernel3DS.SRV_MODES
            or args.process_context != 'ctr-exheader'
            or args.thread_context != 'kernel-tls'
            or args.srv_protocol != 'app-notifications'
            or not apt_handles or args.threading == 'none'):
        print('tool error: --apt-screen-capture set-zero requires the real APT:A '
              'backend/session and the deferred stopped-engine transaction '
              '(--kernel minimal-srv-connect, --process-context ctr-exheader, '
              '--thread-context kernel-tls, --srv-protocol app-notifications, '
              '--service-handles apt-a, --threading); nothing is enabled implicitly',
              file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.apt_init != 'none' and (args.mutex_waits not in apt_mutex_3ds.FIRST_ACQUIRE_PROFILES or not apt_handles
                                    or process_state is None or not process_state.program_id):
        print('tool error: --apt-init requires APT mutex, service and exheader program id', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.mutex_release != 'none' and (args.threading != 'create-preempt-core0-page8'
            or args.mutex_waits not in apt_mutex_3ds.CONTENDED_WAIT_PROFILES):
        print('tool error: --mutex-release requires page8 threading and apt-unlocked-and-contended mutex waits', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.address_arbitration != 'none' and (
            args.kernel not in kernel_3ds.Kernel3DS.ARBITER_MODES
            or args.threading != 'create-preempt-core0-page8'
            or args.thread_context != 'kernel-tls'):
        print('tool error: --address-arbitration signal-all-empty requires an arbiter --kernel '
              'mode, --threading create-preempt-core0-page8 and --thread-context kernel-tls '
              '(it never configures another profile implicitly)', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.address_arbitration != 'none' and args.srv_protocol == 'none':
        # The typed arbiter carries the process provenance its SVC 0x21 birth
        # seal binds; this host kernel creates that synthetic process identity
        # ONLY for a srv: protocol, so without one every SVC 0x22 Signal would
        # be refused at run time. Reject the configuration up front instead of
        # accepting a profile that can never commit, and never enable the
        # missing profile implicitly.
        print('tool error: --address-arbitration signal-all-empty requires the srv: '
              'process identity created by --srv-protocol (register-client or '
              'app-notifications); without it the typed arbiter has no process '
              'provenance and every SVC 0x22 Signal is refused (nothing is enabled '
              'implicitly)', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.mutex_waits != 'none' and (args.apt_lock != 'get-lock-attr0' or args.threading not in threading_3ds.REAL_POLICIES):
        print('tool error: --mutex-waits requires APT lock and real ThreadManager', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.apt_lock != 'none' and not apt_handles:
        print('tool error: --apt-lock requires --service-handles apt-a or apt-a-and-ndm-u', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.apt_parameters != 'none':
        problem = apt_glance_runner.check_cli(args)
        if problem:
            print(f'tool error: {problem}', file=sys.stderr)
            return EXIT_TOOL_ERROR
    if getattr(args, 'apt_target_platform', 'none') not in kernel_3ds.APT_TARGET_PLATFORM_POLICIES:
        print('tool error: unknown --apt-target-platform '
              f'{args.apt_target_platform!r} (known: '
              + ', '.join(kernel_3ds.APT_TARGET_PLATFORM_POLICIES) + ')', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if getattr(args, 'apt_target_platform', 'none') != 'none':
        missing = []
        if args.kernel not in kernel_3ds.Kernel3DS.SRV_MODES:
            missing.append('--kernel minimal-srv-connect')
        if args.process_context != 'ctr-exheader':
            missing.append('--process-context ctr-exheader')
        if args.thread_context != 'kernel-tls':
            missing.append('--thread-context kernel-tls')
        if args.fp_context != 'kernel-enabled-vfp':
            missing.append('--fp-context kernel-enabled-vfp')
        if args.srv_protocol != 'app-notifications':
            missing.append('--srv-protocol app-notifications')
        if not service_handles_3ds.apt_enabled(args.service_handles):
            missing.append('--service-handles apt-capable profile (apt-a, apt-a-and-ndm-u '
                           'or apt-a-and-ndm-u-and-fs-user)')
        if args.apt_lock == 'none':
            missing.append('--apt-lock get-lock-attr0')
        if args.apt_init != 'application-first':
            missing.append('--apt-init application-first')
        if args.threading == 'none':
            missing.append('--threading <real ThreadManager policy>')
        if missing:
            print('tool error: --apt-target-platform old3ds-effective-target requires '
                  + ', '.join(missing) + '; the tool will not enable another flag implicitly',
                  file=sys.stderr)
            return EXIT_TOOL_ERROR
    if args.fs_user_init != 'none' and (
            args.kernel not in kernel_3ds.Kernel3DS.SRV_MODES
            or args.process_context != 'ctr-exheader'
            or args.thread_context != 'kernel-tls'
            or args.srv_protocol != 'app-notifications'
            or not service_handles_3ds.fs_user_enabled(args.service_handles)
            or args.threading == 'none'
            or process_state is None or not process_state.program_id):
        print('tool error: --fs-user-init sdk-version-current-caller requires the real '
              'typed fs:USER endpoint and the deferred stopped-engine registration '
              '(--kernel minimal-srv-connect, --process-context ctr-exheader, '
              '--thread-context kernel-tls, --srv-protocol app-notifications, '
              '--service-handles apt-a-and-ndm-u-and-fs-user, --threading, an exheader '
              'program id); nothing is enabled implicitly', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.fs_user_priority != 'none' and (
            args.kernel not in kernel_3ds.Kernel3DS.SRV_MODES
            or args.process_context != 'ctr-exheader'
            or args.thread_context != 'kernel-tls'
            or args.srv_protocol != 'app-notifications'
            or not service_handles_3ds.fs_user_enabled(args.service_handles)
            or args.threading == 'none'
            or process_state is None):
        print('tool error: --fs-user-priority set-zero requires the real typed '
              'fs:USER endpoint and the deferred stopped-engine priority transaction '
              '(--kernel minimal-srv-connect, --process-context ctr-exheader, '
              '--thread-context kernel-tls, --srv-protocol app-notifications, '
              '--service-handles apt-a-and-ndm-u-and-fs-user, --threading, an exheader '
              'process); it does NOT require --fs-user-init or a known program id '
              'because the pinned 0x862 handler needs neither, and nothing is enabled '
              'implicitly', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.service_handles != 'none' and args.srv_protocol != 'app-notifications':
        print('tool error: --service-handles apt-a/apt-a-and-ndm-u requires app-notifications ProcessData', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.thread_waits != 'none' and (args.threading not in threading_3ds.REAL_POLICIES or args.srv_protocol != 'app-notifications'):
        print('tool error: --thread-waits requires create-preempt-core0 and app-notifications', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.tls_init != 'none' and (args.threading not in threading_3ds.REAL_POLICIES or args.cpu != 'arm11mpcore'):
        print('tool error: --tls-init requires real --threading and --cpu arm11mpcore', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.threading != 'none' and (args.kernel == 'none' or args.thread_context != 'kernel-tls'
            or args.fp_context != 'kernel-enabled-vfp' or process_state is None or resource_limit_state is None):
        print('tool error: --threading requires exheader, active handles, kernel-tls/VFP and Application backing', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.sync_events != 'none' and (args.kernel == 'none' or args.thread_context != 'kernel-tls'
            or process_state is None or resource_limit_state is None or resource_limit_state.category != 0):
        print('tool error: --sync-events requires active handles, kernel-tls, process and Application backing', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.sync_objects != 'none' and (args.kernel == 'none' or args.thread_context != 'kernel-tls'
            or process_state is None or resource_limit_state is None
            or resource_limit_state.category != resource_3ds.RESOURCE_LIMIT_CATEGORY_APPLICATION):
        print('tool error: --sync-objects requires active handles, kernel-tls, exheader process and Application backing', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.handle_ops != 'none' and (args.kernel == 'none' or args.thread_context != 'kernel-tls'):
        print('tool error: --handle-ops requires an active kernel and --thread-context kernel-tls', file=sys.stderr)
        return EXIT_TOOL_ERROR
    if args.system_clock != 'none' and args.kernel == 'none':
        print('tool error: --system-clock requires an active --kernel', file=sys.stderr)
        return EXIT_TOOL_ERROR
    kernel = kernel_3ds.Kernel3DS(args.kernel, thread_context=args.thread_context,
                                  fp_context=args.fp_context,
                                  process_state=process_state,
                                  srv_protocol=args.srv_protocol,
                                  thread_queries=args.thread_queries,
                                  system_state=system_state,
                                  resource_limits=args.resource_limits,
                                  resource_limit_state=resource_limit_state,
                                  memory_control=args.memory_control,
                                  system_clock=args.system_clock,
                                  handle_ops=args.handle_ops,
                                  sync_objects=args.sync_objects, sync_events=args.sync_events,
                                  threading=args.threading,
                                  thread_waits=args.thread_waits,
                                  service_handles=args.service_handles, apt_lock=args.apt_lock, mutex_waits=args.mutex_waits, apt_init=args.apt_init,
                                  apt_parameters=args.apt_parameters,
                                  apt_screen_capture=args.apt_screen_capture,
                                  apt_target_platform=args.apt_target_platform,
                                  ndm_daemons=args.ndm_daemons,
                                  fs_user_init=args.fs_user_init,
                                  fs_user_priority=args.fs_user_priority) \
        if args.kernel != 'none' else None
    if kernel is not None and args.thread_context == 'kernel-tls':
        used = []
        for name in ('text', 'rodata', 'data'):
            s = layout['segments'][name]
            used.append((s['vaddr'], s['region_end']))
        bss = layout['bss']
        if bss['region_end'] > bss['region_start']:
            used.append((bss['region_start'], bss['region_end']))
        stk = layout['stack']
        used.append((stk['start'], stk['end']))
        try:
            kernel.allocate_main_thread(used)
        except ValueError as e:
            print(f'tool error: {e}', file=sys.stderr)
            return EXIT_TOOL_ERROR
    runner = Runner(layout, code, args.max_instructions, args.trace_ring,
                    args.event_limit, kernel, cpu=args.cpu,
                    fp_context=args.fp_context, tls_init=args.tls_init)
    runner.mutex_release = args.mutex_release
    runner.address_arbitration = args.address_arbitration
    runner.diagnose_wait_n = args.diagnose_wait_n
    runner.event_ops = args.event_ops
    runner.wait_n_policy = args.wait_n
    try:
        run = runner.run()
    except (UcError, OSError) as e:
        print(f'tool error: {e}', file=sys.stderr)
        return EXIT_TOOL_ERROR

    trace = {
        'bounded': True,
        'ring_size': args.trace_ring,
        'event_limit': args.event_limit,
        'events': run['events'],
        'call_candidates_remaining': run['call_candidates_remaining'],
        'ring_last': run['trace_ring_decoded'],
        'stop': {
            'category': run['stop_category'],
            'detail': run['stop_detail'],
            'pc': run['pc_at_stop'],
            'file_off': runner.file_off(run['pc_at_stop']),
            'mode': run['mode_at_stop'],
            'registers': {k: hex(v) for k, v in run['registers_at_stop'].items()},
        },
        'note': ('dynamic observation: call candidates are bl/blx targets; a return '
                 'is labeled inferred when a branch target equals the LR the engine '
                 'holds. Bounded; not a precise symbol backtrace.'),
    }
    trace_path = out / 'trace.json'
    trace_path.write_text(json.dumps(trace, indent=1))
    trace_hash = hashlib.sha256(trace_path.read_bytes()).hexdigest()
    report = build_report(args, layout, run, code_hash, trace_hash, out)
    report_path = out / 'report.json'
    report_path.write_text(json.dumps(report, indent=1))
    report_hash = hashlib.sha256(report_path.read_bytes()).hexdigest()

    stop = run['stop_category']
    d = run['stop_detail']
    print(f'code_boot: input sha256={code_hash}')
    print(f'code_boot: instruction_count={run["instruction_count"]} budget={run["budget"]}')
    print(f'code_boot: stop_category={stop}')
    if 'pc' in d:
        print(f'code_boot: stop pc=0x{d["pc"]:X} file_off={d.get("file_off")} '
              f'insn="{d.get("mnemonic", d.get("kind", "?"))} {d.get("op_str", d.get("addr", ""))}" '
              f'bytes={d.get("bytes", "")}')
    brange = run['bss_write_stats']['exheader_range']
    print(f'code_boot: bss writes={run["bss_write_stats"]["write_count"]} '
          f'range=[0x{run["bss_write_stats"]["min_write_addr"] or 0:X}, '
          f'0x{run["bss_write_stats"]["max_write_end"] or 0:X}] '
          f'covered={run["bss_write_stats"]["covered_bytes"]}/{brange[1] - brange[0]} '
          f'matches_range={run["bss_write_stats"]["coverage_matches_exheader_range"]}')
    print(f'code_boot: mode_transitions={run["mode_transitions"]} '
          f'segment_writes={run["segment_write_bytes"]}')
    ic = run.get('initial_configured', {})
    print(f'code_boot: initial cpsr=0x{ic.get("cpsr", 0):x} mode=0x{ic.get("mode", 0):x} '
          f't={ic.get("t_bit")} sp=0x{ic.get("sp", 0):x} (host-synthesized USER)')
    if run.get('handled_svcs'):
        for hs in run['handled_svcs']:
            if hs['name'] == 'CreateEvent' or hs.get('closed_kind') == 'ApplicationEventRef':
                print(f'code_boot: handled {hs["name"]} svc {hs["svc_number"]} @0x{hs["pc"]:x} handle={hs["handle"]}')
                continue
            if hs['name'] == 'ControlMemory':
                print(f'code_boot: kernel={run["kernel_mode"]} handled svc '
                      f'{hs["svc_number"]} @0x{hs["pc"]:x} '
                      f'result={hs["result"]} heap=0x{hs["target"]:x} '
                      f'size=0x{hs["size"]:x} perms=rw (no handle)')
                continue
            if hs['name'] == 'ArbitrateAddress':
                # SVC 0x22 Signal subset: this is an OPERATION record, not an
                # object creation. It carries the real trap/operation fields
                # (handle of the existing arbiter, arbitration type, signed
                # value, target KEY, woken/ticks/result) and no new object or
                # out pointer exists, so the generic object= line below must not
                # be applied to it and none is fabricated here.
                print(f'code_boot: kernel={run["kernel_mode"]} handled svc '
                      f'{hs["svc_number"]} @0x{hs["pc"]:x} handle={hs["handle"]} '
                      f'type={hs["arbitration_type"]} value={hs["signed_value"]} '
                      f'target=0x{hs["target_address"]:x} woken={hs["woken_threads"]} '
                      f'ticks={hs["ticks_added"]} result={hs["result"]} '
                      f'(host Signal subset: R0/PC staged for the guest POP/BX; the '
                      f'target word is a key only, never read or written; no object '
                      f'and no new handle)')
                continue
            obj = hs['object']
            print(f'code_boot: kernel={run["kernel_mode"]} handled svc {hs["svc_number"]} '
                  f'@0x{hs["pc"]:x} result={hs["result"]} handle={hs["handle"]} '
                  f'object={obj["type"]} outptr=0x{hs["outptr_at_svc"]:x}')
        for obs in run.get('guest_store_observations', []):
            ms = obs.get('matching_store')
            if ms is not None:
                print(f'code_boot: guest store {obs["label"]} @0x{obs["address"]:x} '
                      f'value={ms["value"]} pc=0x{ms["pc"]:x} (original guest store, confirmed)')
            else:
                print(f'code_boot: guest store {obs["label"]} @0x{obs["address"]:x} '
                      f'NOT observed (no store of handle {obs["expected_handle"]}; reported, not fabricated)')
        g = run.get('global_arbiter_handle', {})
        print(f'code_boot: global 0x{g.get("address", 0):x} initial=0x{(g.get("initial_static_value") or 0):x} '
              f'final=0x{(g.get("final_value") or 0):x}')
    wb = run.get('wait_n_block') or {}
    for record in wb.get('transactions') or ():
        members = ', '.join(f'{m["member_index"]}:h{m["handle"]}:{m["backing"]["type"]}'
                            for m in record.get('members', ()))
        ready = record.get('ready_main', {})
        print(f'code_boot: kernel={run["kernel_mode"]} wait-n block {record["kind"]} '
              f'child={record["child"]["thread_id"]} trap=0x{record["child"]["trap_pc"]:x} '
              f'members=[{members}] plural=True ready_origin={ready.get("origin")} '
              f'epoch={ready.get("origin_epoch")} binding_consumed=True '
              f'result_ready={record["result_ready"]} timer={record["timer_scheduled"]} '
              f'wake={record["wake_implemented"]} (host zero-ready block; no Result/out index, '
              f'no wake; main R0=0 is its own SVC14 staged result)')
    rac = run.get('apt_mutex_reacquire') or {}
    for operation in rac.get('operations') or ():
        mutation = operation['mutation']
        reschedule = operation['priority_reschedule']
        observer = (operation.get('observers') or [{}])[0]
        print(f'code_boot: kernel={run["kernel_mode"]} apt-mutex reacquire '
              f'op={operation["operation_index"]} handle={operation["handle"]} '
              f'trap=0x{operation["trap"]["pc"]:x} mutex priority='
              f'{mutation["mutex_priority"][0]}->{mutation["mutex_priority"][1]} '
              f'owner={mutation["owner_thread_id"][1]} recursion='
              f'{mutation["recursion"][0]}->{mutation["recursion"][1]} '
              f'effective={reschedule["effective_before"]}->{reschedule["effective_after"]} '
              f'context_switch={reschedule["context_switch"]} '
              f'native_witness={observer.get("native_execution_witness")} '
              '(real primary re-acquire after the unlocked owner/no-waiter release; no '
              'waiter/wake/TLS/memory write; R0=0/PC=trap+4 then the guest BX/caller)')
    release = run.get('mutex_release') or {}
    for transaction in release.get('transactions') or ():
        if transaction.get('kind') != 'mutex_owner_primary_no_waiter_cycle':
            continue
        history = transaction['history']
        primary_observer = (transaction.get('observers') or [{}])[0]
        print(f'code_boot: kernel={run["kernel_mode"]} apt-mutex primary-cycle release '
              f'profile={transaction["release_profile"]} handle={transaction["handle"]} '
              f'trap=0x{transaction["trap"]["pc"]:x} owner={history["owner_thread_id"]} '
              f'mutex priority={history["mutex_priority_before"]}->'
              f'{history["mutex_priority_after"]} recursion=1->0 '
              f'ready_competitors={history["ready_competitors"]} '
              f'blocked_peers={history["blocked_peer_ids"]} wakeups={history["wakeups"]} '
              f'context_switch={history["context_switch"]} '
              f'native_witness={primary_observer.get("native_execution_witness")} '
              '(explicit PRIMARY/no-waiter Release: mutex.priority keeps the stale 48 stored by '
              'the previous Acquire, no Ready peer, no wake; R0=0/PC=trap+4 then the guest BX/caller)')
    sc = run.get('system_clock')
    if sc is not None:
        first_tick = next((s for s in sc['samples'] if s.get('ok')), None)
        print(f'code_boot: system-clock={sc["policy"]} frequency={sc["frequency_hz"]} '
              f'calls={sc["total_calls"]} epoch_ns={sc["epoch_ns"]} first_sample={first_tick} '
              '(raw u64 R0:R1, no Result/handle/memory write; host compatibility epoch)')
    tc = run.get('thread_context')
    cm = run.get('cpu_model') or {}
    print(f'code_boot: cpu requested={cm.get("requested")} '
          f'actual_id={cm.get("actual_model_id")} name={cm.get("actual_model_name")} '
          f'match={cm.get("matches_request")}')
    fpc = run.get('fp_context') or {}
    if fpc:
        fb = fpc.get('before') or {}
        fa = fpc.get('after') or {}
        print(f'code_boot: fp-context={fpc.get("policy")} applied={fpc.get("applied")} '
              f'cpacr=0x{fb.get("cpacr", 0):x}->0x{fa.get("cpacr", 0):x} '
              f'fpexc=0x{fb.get("fpexc", 0):x}->0x{fa.get("fpexc", 0):x} '
              f'fpscr=0x{fb.get("fpscr", 0):x}->0x{fa.get("fpscr", 0):x} '
              f'fpsid=0x{fa.get("fpsid", 0):x} '
              f'cpacr_full={fpc.get("checks", {}).get("cpacr_cp10_cp11_full_access")} '
              f'other_bits_preserved={fpc.get("checks", {}).get("cpacr_other_bits_preserved")}')
        vmsr = run.get('vmsr_native_execution')
        if vmsr is not None:
            if vmsr.get('executed_natively'):
                print(f'code_boot: original VMSR @0x{vmsr["pc"]:x} executed natively: '
                      f'fpscr 0x{vmsr["fpscr_before_vmsr"]:x}->'
                      f'0x{vmsr["fpscr_after_next_hook"]:x} '
                      f'guest_r0=0x{vmsr["r0_value_from_guest_mov"]:x} '
                      f'produced_by_guest={vmsr["produced_by_original_guest_vmsr"]}')
            else:
                print(f'code_boot: original VMSR @0x{vmsr["pc"]:x} NOT completed '
                      f'(fpscr_before=0x{vmsr["fpscr_before_vmsr"]:x}); '
                      'no FPSCR change claimed')
    if tc is not None:
        cp = tc.get('cpreg_setup_readback') or {}
        me = tc.get('mrc_native_execution')
        print(f'code_boot: thread-context=kernel-tls tls_base=0x{tc["slot_base"]:x} '
              f'page=0x{tc["page_start"]:x} slot={tc["slot_index"]} '
              f'tpidruro_readback=0x{cp.get("readback", 0):x} '
              f'match={cp.get("readback_matches_written")}')
        if me is not None:
            # The whitelisted MRC's destination is whatever Rd the instruction
            # names (this run's last one is r4 at 0x12aca0), so report the
            # DESTINATION value the CPU produced, not R0.
            print(f'code_boot: original MRC @0x{me["mrc_pc"]:x} executed natively: '
                  f'{me["destination_register"]}_after=0x{me["value_after"]:x} '
                  f'matches_tls_base={me["value_matches_tls_base"]} '
                  f'(CPU-produced, not host-filled)')
        else:
            print(f'code_boot: original MRC not reached before the stop; '
                  f'tpidruro_at_setup=0x{cp.get("readback", 0):x}')
        print(f'code_boot: tls initialized_bytes={tc["initialized_bytes"]}/{tc["slot_size"]} '
              f'guest-written_ranges={tc["initialized_range_bytes"]} '
              f'(engine zeros are NOT initialized content)')
        tbg = run.get('tls_base_global') or {}
        if tbg.get('final_value') is not None:
            print(f'code_boot: tls-base global 0x{tbg["address"]:x} final=0x{tbg["final_value"]:x} '
                  f'== tls_base (stored by the original guest code after the CPU MRC)')
    mm = run.get('memory_map')
    if mm is not None:
        print(f'code_boot: vma model window=[0x0,0x{mm["window"]:x}) regions='
              f'{len(mm["registered_regions"])} vmas={mm["vma_count"]} '
              f'free_gaps={mm["free_gap_count"]} (host-kernel model, NOT a 3DS capture)')
    for q in run.get('memory_queries', []):
        vma = q['matched_vma']
        print(f'code_boot: svc 0x02 QueryMemory @0x{q["pc"]:x} addr=0x{q["query_address_r2"]:x} '
              f'-> base=0x{q["meminfo"]["base_address"]:x} size=0x{q["meminfo"]["size"]:x} '
              f'perm={q["meminfo"]["permission"]} state={q["meminfo"]["state"]} '
              f'pageinfo_flags={q["pageinfo"]["flags"]} '
              f'vma={"free gap" if vma["is_free_gap"] else vma["origins"]} '
              f'out=[0x{q["meminfo"]["base_address"]:x},'
              f'0x{q["meminfo"]["base_address"] + q["meminfo"]["size"]:x})')
        observed = sum(1 for s in q['wrapper_stores'] if s['store_observed'])
        pcs = [s['matching_store']['pc'] for s in q['wrapper_stores']
               if s['store_observed']]
        print(f'code_boot: query wrapper stores {observed}/5 observed '
              f'pcs={[hex(p) for p in pcs]} readback_matches={q["readback_matches_returned"]} '
              f'meminfo_readback={(q.get("readback_after_wrapper_stores") or {}).get("meminfo")} '
              f'pageinfo_readback={(q.get("readback_after_wrapper_stores") or {}).get("pageinfo")}')
    proc = run.get('process')
    if proc is not None:
        ps = proc['process_state']
        print(f'code_boot: process-context=ctr-exheader kv={ps["kernel_version"]} '
              f'descriptor@{ps["descriptor_offset"]} raw={ps["raw_descriptor"]} '
              f'index={ps["descriptor_index"]} linear_base={ps["linear_base"]} '
              f'fcram={ps["fcram_paddr"]} offset_u32={ps["offset_u32"]} '
              f'low={ps["offset_low_word"]} high={ps["offset_high_word"]} '
              f'stack=[{ps["stack_start"]},{ps["stack_end"]})')
        for call in proc['service_calls']:
            print(f'code_boot: svc 0x2b GetProcessInfo @0x{call["pc"]:x} '
                  f'process={call["process_handle_r1"]:#010x} type={call["info_type_r2"]} '
                  f'-> result={call["result"]} low={call["low_word"]:#010x} '
                  f'high={call["high_word"]:#010x} outptr={call["outptr_r0_at_svc"]:#x} '
                  f'(R1:R2 only, no guest memory write)')
            for s in call['wrapper_stores']:
                ms = s['matching_store']
                if ms is not None:
                    print(f'code_boot: process-info store {s["buffer"]}[{s["offset"]}] '
                          f'@0x{s["address"]:x} value={s["expected_value"]} '
                          f'pc=0x{ms["pc"]:x} (original guest store, confirmed)')
                else:
                    print(f'code_boot: process-info store {s["buffer"]}[{s["offset"]}] '
                          f'@0x{s["address"]:x} NOT observed (expected '
                          f'{s["expected_value"]}; reported, not fabricated)')
        g = proc['caller_global']
        print(f'code_boot: process-info caller global 0x{g["address"]:x} '
              f'initial={g["initial_static_value"]} final={g["final_value"]} '
              f'expected_low={g["expected_low_word"]} '
              f'matches={g["final_equals_expected_low_word"]}')
    srv = run.get('srv_connect')
    if srv is not None:
        for p in srv['named_ports']:
            be = p['server_backend'] or {}
            print(f'code_boot: named port {p["name"]!r} registered: '
                  f'max_sessions={p["max_sessions"]} active={p["active_sessions"]} '
                  f'pending={p["pending_session_ids"]} '
                  f'handed={be.get("handed_server_session_ids")} '
                  f'server_object={be.get("type")} commands_implemented='
                  f'{be.get("commands_implemented")} '
                  f'capacity_source=emulator(srv.cpp:293 ServiceFramework("srv:",64)) '
                  f'(handoff to the bound service object is NOT an accept-pending '
                  f'session: client_port.cpp:35-39)')
        for call in srv['connect_calls']:
            print(f'code_boot: svc 0x2d ConnectToPort @0x{call["pc"]:x} '
                  f'name={call["port_name"]!r} '
                  f'name_r1=0x{call["name_ptr_r1_at_svc"]:x} '
                  f'-> result={call["result"]} handle={call["handle"]} '
                  f'client_session={call["session_id"]} '
                  f'server_session={call["server_session_id"]} '
                  f'outptr=0x{call["outptr_r0_at_svc"]:x} '
                  f'active={call["active_sessions_at_connect"]}/{call["max_sessions"]} '
                  f'(R0:R1 only, no guest memory write)')
            for s in call['wrapper_stores']:
                ms = s['matching_store']
                if ms is not None:
                    print(f'code_boot: connect store {s["label"]} @0x{s["address"]:x} '
                          f'value={ms["value"]} pc=0x{ms["pc"]:x} '
                          f'(original guest store, confirmed)')
                else:
                    print(f'code_boot: connect store {s["label"]} @0x{s["address"]:x} '
                          f'NOT observed (expected {s["expected_handle"]}; reported, '
                          f'not fabricated)')
        g = srv['caller_global']
        print(f'code_boot: srv caller global {g["address"]} '
              f'initial={g["initial_static_value"]} final={g["final_value"]} '
              f'expected_handle={g["expected_session_handle"]} '
              f'matches={g["final_equals_session_handle"]}')
        ipc = srv.get('ipc_request')
        if ipc is not None:
            hdr = ipc.get('header') or {}
            print(f'code_boot: svc 0x32 SendSyncRequest @0x{ipc["pc"]:x} '
                  f'session_handle_r0={ipc["session_handle_r0"]} '
                  f'cmd={hdr.get("command_id")} header={hdr.get("value")} '
                  f'normal_words={hdr.get("normal_params_words")} '
                  f'translate_words={hdr.get("translate_params_words")} '
                  f'header_init_mask={hdr.get("initialized_mask")}')
            for section in ('normal_params', 'translate_params'):
                ps = ipc.get(section) or {}
                print(f'code_boot: ipc {section} captured '
                      f'{ps.get("captured_words")}/{ps.get("declared_words")} '
                      f'words={[w["value"] for w in ps.get("words", [])]} '
                      f'unknown={ps.get("unknown_words", 0)} '
                      f'stopped_at={ps.get("stopped_at_word")}')
            # Field-presence driven: a service that records no server PID
            # binding is reported as n/a instead of raising KeyError, and an
            # unrecorded reply state stays unknown (never False).
            print(ipc_reply_summary(ipc))
        reads = srv.get('reply_read_observations') or []
        for watch in reads:
            for cap in watch['captures']:
                print(f'code_boot: guest read of the reply '
                      f'pc=0x{cap["pc"]:x} addr={cap["address"]} '
                      f'value=0x{(cap.get("value") or 0):x} '
                      f'insn={cap.get("instruction", {}).get("mnemonic")} '
                      f'{cap.get("instruction", {}).get("op_str")} '
                      f'dest={cap.get("destination_register")} '
                      f'dest_holds_value={cap.get("destination_holds_the_read_value")}')
        ph = srv.get('client_pid_placeholder')
        if ph is not None:
            print(f'code_boot: client PID placeholder {ph["address"]} '
                  f'guest_written={ph["guest_written"]} known={ph["known"]} '
                  f'value={ph["value"]} written_by_host=False')
        prov = srv.get('tls_byte_provenance') or {}
        if prov:
            print(f'code_boot: tls provenance guest_written_bytes='
                  f'{prov["initialized_bytes"]} ranges={prov["initialized_range_bytes"]} '
                  f'kernel_reply_bytes={prov["kernel_written_bytes"]} '
                  f'ranges={prov["kernel_written_range_bytes"]} '
                  f'known_bytes={prov["known_bytes"]}')
        end = srv.get('command_buffer_at_run_end') or {}
        print(f'code_boot: command buffer at run end {end.get("address")} '
              f'captured={end.get("captured_bytes")}/{end.get("requested_bytes")} '
              f'hex={end.get("captured_hex")} '
              f'first_unknown_offset={end.get("first_unknown_offset")}')
        print(f'code_boot: srv connect: port_endpoint_registered='
              f'{srv["port_endpoint_registered"]} '
              f'connected_session={srv["connected_session"]} '
              f'ipc_implemented={srv["ipc_implemented"]} '
              f'implemented_commands={srv["implemented_commands"]} '
              f'reply_sent={srv["ipc_reply_sent"]}')
    sh = run.get('service_handles') or {}
    for service in sh.get('registered_services') or ():
        if service.get('service_name') != 'ndm:u':
            continue
        transport = service.get('transport') or {}
        backend = transport.get('server_backend') or {}
        registration = backend.get('registration') or {}
        daemon = backend.get('daemon_state') or {}
        print(f'code_boot: sm-service ndm:u registered: '
              f'max_sessions={transport.get("max_sessions")} '
              f'active={transport.get("active_sessions")} '
              f'total_connections={transport.get("total_connections")} '
              f'refused_connections={transport.get("refused_connections")} '
              f'backend={backend.get("type")} '
              f'backend_instances={registration.get("backend_instances")} '
              f'server_sessions={len(backend.get("strong_owned_server_peers") or [])} '
              f'requests={backend.get("requests_received")} '
              f'replies={backend.get("replies_sent")} '
              f'refused={backend.get("refused_requests")} '
              f'disconnects={backend.get("disconnects")} '
              f'supported_commands={backend.get("commands_implemented")} '
              f'labels={sorted(backend.get("known_command_labels") or {})} '
              f'source_documented_ids={len(backend.get("source_documented_command_ids") or [])} '
              f'daemon_state_initialized={daemon.get("initialized")} '
              f'guest_register_service={registration.get("guest_srv_register_service_call")} '
              f'hardware_availability_claimed={registration.get("hardware_availability_claimed")} '
              + ('(registration + real session lifecycle + host-state-only OverrideDefaultDaemons '
                 '0x14/0xF; no daemon process, socket/network or hardware state)'
                 if backend.get('commands_implemented') else
                 '(registration + real session lifecycle only; no NDM business RPC, no '
                 'daemon state, no fake Result)'))
    for service in sh.get('registered_services') or ():
        if service.get('service_name') != 'fs:USER':
            continue
        transport = service.get('transport') or {}
        backend = transport.get('server_backend') or {}
        registration = backend.get('registration') or {}
        print(f'code_boot: sm-service fs:USER registered: '
              f'max_sessions={transport.get("max_sessions")} '
              f'active={transport.get("active_sessions")} '
              f'total_connections={transport.get("total_connections")} '
              f'refused_connections={transport.get("refused_connections")} '
              f'backend={backend.get("type")} '
              f'backend_instances={registration.get("backend_instances")} '
              f'handler={backend.get("handler", {}).get("type")} '
              f'server_sessions={len(backend.get("strong_owned_server_peers") or [])} '
              f'typed_session_refs={len(backend.get("typed_session_refs") or [])} '
              f'requests={backend.get("requests_received")} '
              f'replies={backend.get("replies_sent")} '
              f'refused={backend.get("refused_requests")} '
              f'rpc_received={backend.get("rpc_received")} '
              f'disconnects={backend.get("disconnects")} '
              f'supported_commands={backend.get("commands_implemented")} '
              f'labels={sorted(backend.get("known_command_labels") or {})} '
              f'program_id={backend.get("program_id")} '
              f'initialized={backend.get("session_state", {}).get("initialized")} '
              f'guest_register_service={registration.get("guest_srv_register_service_call")} '
              f'hardware_availability_claimed={registration.get("hardware_availability_claimed")} '
              '(registration + real session lifecycle only; no FSInitialize, archive, '
              'RomFS mount, file I/O or fake Result)')
    for call in sh.get('get_service_calls') or ():
        obtained = (call.get('entry_after') or {}).get('service_name')
        if obtained != 'ndm:u':
            continue
        request_name = call.get('request_name') or {}
        authorization = call.get('authorization') or {}
        after = call.get('entry_after') or {}
        after_transport = after.get('transport') or {}
        print(f'code_boot: svc GetServiceHandle cmd5 -> ndm:u '
              f'handle={call.get("new_handle")} reply={call["reply"]["wire_words"]} '
              f'name={request_name.get("name_display")} '
              f'len={request_name.get("name_length")} flags={request_name.get("flags")} '
              f'ignored_tail={request_name.get("ignored_tail_hex")} '
              f'acl_slot={authorization.get("acl_slot")} '
              f'active={after_transport.get("active_sessions")}/'
              f'{after_transport.get("max_sessions")} '
              f'native_reads={call.get("all_native_reads_consumed")} '
              f'native_stores={call.get("all_native_stores_observed")} '
              f'readback={call.get("all_readbacks_match")} '
              '(MOVE descriptor 0x10 of a REAL new ndm:u session; '
              'no dummy handle, no guest outptr write by the host)')
    fs = run.get('fs_user_service') or {}
    for txn in fs.get('transactions') or ():
        observer = (txn.get('observers') or [{}])[0]
        pair = txn.get('pair') or {}
        print(f'code_boot: fs:USER deferred {txn["kind"]} handle={txn["handle"]} '
              f'active={txn["counters"]["active"]} total={txn["counters"]["total"]} '
              f'committed={txn["committed"]} exact_post={txn["boundary"]["exact_expected_post"]} '
              f'cpu_exact={txn["boundary"]["checks"]["cpu_exact"]} '
              f'backend_is_single={pair.get("backend_is_the_single_fs_user_backend")} '
              f'server_pid_bound={pair.get("server_pid_bound")} '
              f'fs_pid_binding={pair.get("fs_user_session_pid_binding_created")} '
              f'roles={[item["role"] for item in (observer.get("instructions") or ())]} '
              f'native_witness={observer.get("native_execution_witness")} '
              f'prologue_ok={(observer.get("helper_prologue") or {}).get("ok")} '
              f'store_readback={observer.get("store_readback_confirmed")} '
              f'real_mem_reads={observer.get("dataloads_are_real_mem_reads")} '
              'initialized=None (deferred stopped-engine transaction: the hook created '
              'nothing, the apply did the real connect/handle/MOVE/CPU and the record '
              'is published only after the post/final readback)')
    fr = run.get('fs_user_registration') or {}
    for txn in fr.get('transactions') or ():
        print(f'code_boot: fs:USER 0x861 registration session='
              f'{txn["session"]["session_id"]} pid={txn["trust"]["pid"]} '
              f'program_id={txn["session"]["program_id_after"]} '
              f'raw_payload={txn["command"]["raw_payload"]} '
              f'applied={txn["reply"]["written_and_readback_verified"]} '
              f'reply={txn["reply"]["payload_hex"]} '
              f'sdk_persisted={txn["sdk_version_persisted"]} '
              f'initialized={txn["fs_state"]["initialized"]} '
              f'server_bound_pid={txn["server_session"]["bound_pid"]} '
              f'post_is_expected={txn["boundary"]["post_is_expected"]} '
              f'cpu_exact={txn["boundary"]["cpu_exact"]} '
              '(only ClientSlot.program_id persisted; no FSInitialize/archive/RomFS/'
              'file I/O, no SDK model field, no PID binding)')
    fp = run.get('fs_user_priority') or {}
    for txn in fp.get('transactions') or ():
        print(f'code_boot: fs:USER 0x862 SetPriority session='
              f'{txn["service_state"]["priority_before"]}->'
              f'{txn["service_state"]["priority_after"]} '
              f'request_equals_reply={txn["reply"]["request_equals_reply_bytes"]} '
              f'reply={txn["reply"]["payload_hex"]} '
              f'newly_marked={txn["reply"]["kernel_write_receipt"]["newly_marked_bytes"]} '
              f'writes={txn["service_state"]["host_writes"]} '
              f'sdk_program_id={txn["unchanged"]["sdk_program_id"]} '
              f'post_is_expected={txn["boundary"]["post_is_expected"]} '
              f'cpu_exact={txn["boundary"]["cpu_exact"]} '
              '(shared FS service object priority only; no thread/scheduler/archive/'
              'program id/initialized/RomFS/IO state, no getter)')
    nd = run.get('ndm_service') or {}
    for txn in nd.get('transactions') or ():
        observer = (txn.get('observers') or [{}])[0]
        print(f'code_boot: ndm:u deferred {txn["kind"]} handle={txn["handle"]} '
              f'active={txn["counters"]["active"]} total={txn["counters"]["total"]} '
              f'committed={txn["committed"]} exact_post={txn["boundary"]["exact_expected_post"]} '
              f'cpu_exact={txn["boundary"]["checks"]["cpu_exact"]} '
              f'backend_is_single={txn["pair"]["backend_is_the_single_ndm_backend"]} '
              f'server_pid_bound={txn["pair"]["server_pid_bound"]} '
              f'ndm_pid_binding={txn["pair"]["ndm_session_pid_binding_created"]} '
              f'roles={[item["role"] for item in (observer.get("instructions") or ())]} '
              f'native_witness={observer.get("native_execution_witness")} '
              f'prologue_ok={(observer.get("helper_prologue") or {}).get("ok")} '
              f'store_readback={observer.get("store_readback_confirmed")} '
              f'real_mem_reads={observer.get("dataloads_are_real_mem_reads")} '
              'daemon_state_initialized=False (deferred stopped-engine transaction: the hook '
              'created nothing, the apply did the real connect/handle/MOVE/CPU and the record '
              'is the actual pre/post boundary)')
    ndd = run.get('ndm_daemons') or {}
    for txn in ndd.get('transactions') or ():
        st = txn['state']
        observer = (txn.get('observers') or [{}])[0]
        print(f'code_boot: ndm:u {txn["command"]["label"]} '
              f'cmd={txn["command"]["id"]} header={txn["command"]["header"]} '
              f'mask={txn["command"]["param_mask"]} host_state_only=True '
              f'real_daemon_process=False network_io=False '
              f'default_mask={st["default_daemon_mask"]} '
              f'daemon_mask={st["daemon_mask"]} status={st["daemon_status"]} '
              f'suspend_counters={st.get("suspend_counters")} '
              f'idle={st["status_idle_value"]} counter={st["applied_counter"]} '
              f'unknown_after={st["unknown_fields_after"]} '
              f'reply={txn["reply"]["wire_words"]} r0={txn["transport"]["r0_after"]} '
              f'pc={txn["transport"]["pc_after"]} committed={txn["committed"]} '
              f'exact_post={txn["boundary"]["exact_expected_post"]} '
              f'daemon_exact={txn["boundary"]["daemon_exact"]} '
              f'roles={[item["role"] for item in (observer.get("instructions") or ())]} '
              f'native_witness={observer.get("native_execution_witness")} '
              f'real_mem_read={observer.get("dataloads_are_real_mem_reads")}')
    binding = ndd.get('session_binding') or {}
    if binding:
        print(f'code_boot: ndm session binding srv_session_pid_bound='
              f'{binding.get("srv_session_pid_bound")} '
              f'new_ndm_server_bound={binding.get("new_ndm_server_bound")} '
              f'new_pid_binding_created={binding.get("new_pid_binding_created")} '
              '(the srv: RegisterClient PID is NOT an NDM binding; the ndm:u server '
              'session stays unbound)')
    controller = ndd.get('controller') or {}
    if controller:
        print(f'code_boot: ndm daemon controller policy={controller.get("policy")} '
              f'host_state_only={controller.get("host_state_only")} '
              f'birth_policy={controller.get("birth_policy")} '
              f'applied={controller.get("commands_applied")} '
              f'known={controller.get("known_fields")} '
              f'unknown={controller.get("unknown_fields")} '
              '(host compatibility state only; no daemon process, socket or network)')
    if stop == 'srv_ipc_failclosed' and (run.get('stop_detail') or {}).get('service_name') == 'ndm:u':
        ndm_detail = run.get('stop_detail') or {}
        ndm_ipc = ndm_detail.get('ipc_request') or {}
        ndm_failure = ndm_ipc.get('service_failure') or {}
        ndm_header = ndm_ipc.get('header') or {}
        ndm_service = next((e for e in (sh.get('registered_services') or ())
                            if e.get('service_name') == 'ndm:u'), {}).get('transport') or {}
        ndm_backend = ndm_service.get('server_backend') or {}
        print(f'code_boot: ndm:u business RPC refused: cmd={ndm_header.get("command_id")} '
              f'header={ndm_header.get("value")} reason={ndm_detail.get("reason")} '
              f'reply_sent={ndm_detail.get("reply_sent")} '
              f'no_error_reply_fabricated={ndm_failure.get("no_error_reply_fabricated")} '
              f'supported_commands={ndm_failure.get("implemented_commands")} '
              f'label={ndm_failure.get("known_command_label")} '
              f'requests={ndm_backend.get("requests_received")} '
              f'refused={ndm_backend.get("refused_requests")} '
              f'replies={ndm_backend.get("replies_sent")} '
              f'disconnects={ndm_backend.get("disconnects")} '
              'daemon_state_initialized=False (true fail-closed boundary: no reply, no '
              'Result 0, no daemon state/counter completion and no PC advance)')
    if stop == 'srv_ipc_failclosed' and (run.get('stop_detail') or {}).get('service_name') == 'fs:USER':
        fs_detail = run.get('stop_detail') or {}
        fs_ipc = fs_detail.get('ipc_request') or {}
        fs_failure = fs_ipc.get('service_failure') or {}
        fs_header = fs_ipc.get('header') or {}
        fs_service = next((e for e in (sh.get('registered_services') or ())
                           if e.get('service_name') == 'fs:USER'), {}).get('transport') or {}
        fs_backend = fs_service.get('server_backend') or {}
        print(f'code_boot: fs:USER business RPC refused: cmd={fs_header.get("command_id")} '
              f'header={fs_header.get("value")} reason={fs_detail.get("reason")} '
              f'reply_sent={fs_detail.get("reply_sent")} '
              f'no_error_reply_fabricated={fs_failure.get("no_error_reply_fabricated")} '
              f'supported_commands={fs_failure.get("implemented_commands")} '
              f'label={fs_failure.get("known_command_label")} '
              f'rpc_received={fs_backend.get("rpc_received")} '
              f'refused={fs_backend.get("refused_requests")} '
              f'replies={fs_backend.get("replies_sent")} '
              f'disconnects={fs_backend.get("disconnects")} '
              'initialized=None (true fail-closed boundary: no reply, no Result, no '
              'FSInitialize/archive/RomFS/file I/O and no PC advance)')
    tid = run.get('thread_id')
    if tid is not None:
        tstate = tid.get('thread_state') or {}
        alloc = tid.get('identity_allocator') or {}
        print(f'code_boot: thread-queries={tid["policy"]} pseudo_handle='
              f'{tid["pseudo_handle"]} -> resolved object=ThreadState '
              f'thread_id={tstate.get("thread_id")} '
              f'slot_index={tstate.get("slot_index")} '
              f'tls_base={tstate.get("slot_base")} '
              f'allocated_once issued={alloc.get("issued")} '
              f'queries={tid["query_count"]} '
              f'distinct_ids={tid["distinct_thread_ids_answered"]}')
        for call in tid['queries']:
            print(f'code_boot: svc 0x37 GetThreadId @0x{call["pc"]:x} '
                  f'handle_r1={call["thread_handle_r1_at_svc"]:#010x} '
                  f'-> result={call["result"]} thread_id={call["thread_id"]} '
                  f'outptr={call["outptr_r0_at_svc"]:#x} '
                  f'caller_field={call["caller_field_address"]:#x} '
                  f'(R0:R1 only, no guest memory write)')
            for s in call['writer_stores']:
                ms = s['matching_store']
                if ms is not None:
                    print(f'code_boot: thread-id store {s["buffer"]}[{s["offset"]}] '
                          f'@0x{s["address"]:x} value={s["expected_value"]} '
                          f'pc=0x{ms["pc"]:x} (original guest store, confirmed)')
                else:
                    print(f'code_boot: thread-id store {s["buffer"]}[{s["offset"]}] '
                          f'@0x{s["address"]:x} NOT observed (expected '
                          f'{s["expected_value"]}; reported, not fabricated)')
            print(f'code_boot: thread-id caller field 0x{call["caller_field_address"]:x} '
                  f'before={call["caller_field_before_at_svc"]} '
                  f'final={call["caller_field_final"]} '
                  f'holds_thread_id={call["caller_field_holds_thread_id"]}')
    sp = run.get('system_profile')
    if sp is not None:
        caps = sp['caps_parse']
        fields = {f['name']: f['value'] for f in sp['fields']}
        unit = sp['unit_info']
        unit_text = ('none (0x14 UNKNOWN)' if not unit['applied'] else
                     f'azahar-retail (0x14=0x{fields["UNITINFO"]:02x}, '
                     'declared emulator birth policy, not hardware)')
        print(f'code_boot: system-profile={sp["profile"]} '
              f'flags0@0x20E={caps["flags0_raw_hex"]} '
              f'system_mode={sp["old_mode"]} ({sp["mode_name"]}) '
              f'app=0x{fields["APPMEMALLOC"]:x} '
              f'sys=0x{fields["SYSMEMALLOC"]:x} '
              f'base=0x{fields["BASEMEMALLOC"]:x} '
              f'known={sp["bytes_known"]}/0x1000 '
              f'unknown={sp["bytes_unknown"]} '
              f'page=[0x{system_3ds.CONFIG_MEMORY_VADDR:x},'
              f'0x{system_3ds.CONFIG_MEMORY_VADDR_END:x}) Read '
              f'unit-info={unit_text} '
              f'(selection: explicit host profile + exheader caps; '
              'NOT a real-hardware capture)')
        if unit['applied']:
            rb = unit['mapped_page_readback']
            print(f'code_boot: config birth byte @{rb["address"]} '
                  f'readback={rb["byte_hex"]} '
                  f'equals_declared={rb["equals_declared_birth_value"]} '
                  f'neighbours={rb["neighbours_hex"]} '
                  f'neighbours_known={rb["neighbours_known"]} '
                  '(birth initialization -> map -> kernel write -> engine '
                  'readback; the guest LDRB below is a separate native event)')
        am = sp.get('actual_mapping') or {}
        print(f'code_boot: config page registered in guest VMA model: '
              f'{am.get("registered_in_guest_vma_model")} '
              f'perm={am.get("perm")} state={am.get("state")} '
              f'({am.get("state_name")}) engine-crosschecked')
        for obs in sp.get('read_observations', []):
            for cap in obs['captures']:
                print(f'code_boot: original guest read of {obs["field"]} '
                      f'@{cap["address"]} value=0x{(cap.get("value") or 0):x} '
                      f'insn={cap.get("instruction", {}).get("mnemonic")} '
                      f'{cap.get("instruction", {}).get("op_str")} '
                      f'dest={cap.get("destination_register")} '
                      f'dest_holds_value={cap.get("destination_holds_the_read_value")} '
                      f'(CPU-native LDR, not host-filled)')
        if sp['read_observation_count'] == 0:
            print('code_boot: no original guest read of a known config field '
                  'was observed before the stop')
    asc = run.get('apt_screen_capture') or {}
    for call in asc.get('calls') or ():
        observer = (call.get('observers') or [{}])[0]
        reads = observer.get('reads') or []
        witness = observer.get('native_execution_witness')
        print(f'code_boot: kernel={run["kernel_mode"]} apt-screen-capture command=0x55 '
              f'reply=8B header={call["reply"]["header"]} result={call["reply"]["service_result"]} '
              f'module_field={call["module_field"]["before"]}->{call["module_field"]["after"]} '
              f'known={call["module_field"]["after_known"]} '
              f'transport_result={call["transport_result"]} '
              f'service_result_word_read={all(r.get("destination_holds_the_read_value") is True for r in reads)} '
              f'blt={observer.get("blt") is not None} '
              f'native_witness={witness} '
              f'bound_pid={call["bound_pid_after"]} (zero input only; no UI/screenshot)')
    print('code_boot: claims game_booted=False menu_running=False resource_read=False')
    print(f'code_boot: report={report_path} ({report_path.stat().st_size}B) sha256={report_hash}')
    print(f'code_boot: trace={trace_path} ({trace_path.stat().st_size}B) sha256={trace_hash}')
    if stop_is_expected_platform_stop(stop, d):
        if stop in PLATFORM_STOPS:
            print(f'code_boot: exit={EXIT_EXPECTED_STOP} (expected platform stop)')
        else:
            print(f'code_boot: exit={EXIT_EXPECTED_STOP} (expected platform stop: '
                  f'{stop}/{d.get("reason")} refused before any commit; the game is '
                  'NOT finished)')
        return EXIT_EXPECTED_STOP
    if stop == 'stopped_budget':
        print(f'code_boot: exit={EXIT_STOPPED_BUDGET} (stopped_budget)')
        return EXIT_STOPPED_BUDGET
    print(f'code_boot: exit={EXIT_TOOL_ERROR} (tool error: {stop})')
    return EXIT_TOOL_ERROR


if __name__ == '__main__':
    raise SystemExit(main(sys.argv[1:]))
