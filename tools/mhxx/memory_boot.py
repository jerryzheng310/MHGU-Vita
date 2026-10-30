"""Runner-side transactional execution of the opt-in ControlMemory COMMIT.

The Runner stays thin: the dispatch glue in ``code_boot.py`` reads the guest
R0..R4 at the ``svc``, calls the pure kernel decision
(``Kernel3DS.control_memory``) and then hands the verified plan to
:func:`execute_memory_control_commit` below.

Under application-linear, the loader also seeds Application guest-physical
ownership from actual successful maps; ordinary and automatic LINEAR commits
copy-plan that shared pool. LINEAR is Continuous7, ordinary is Private5.
Physical candidates are published only after the successful transaction;
VA bindings refer to the same live UC storage, not a shadow FCRAM buffer.
No physical alias, host physical contiguity or DMA is claimed.

Transaction semantics (the mapping, the model and the charge move together):

  1. ``uc.mem_map(target, size, UC_PROT_READ | UC_PROT_WRITE)`` -- an engine
     failure leaves the ledger and the VMA model untouched (they have not
     been touched yet) and stops the run fail-closed. An UNMAPPED fault the
     CPU raises on its own is never auto-mapped: only this verified SVC
     request may allocate (the ``on_mem_invalid`` handler keeps its
     fail-closed behaviour).
  2. the kernel-semantics zero fill of the fresh heap
     (``Process::HeapAllocate`` zero-fills the newly allocated FCRAM backing
     before mapping it, process.cpp:329-333): the host writes the zeros and
     then reads the whole range back -- the allocation-time snapshot. After
     the guest writes the heap, the run-end bytes are NOT claimed to be all
     zero; the snapshot is the allocation moment only.
  3. the VMA-model rebuild: ``GuestMemoryMap.finalize()`` is a one-shot
     initial state, so the finished model is rebuilt with every original
     region re-registered plus the new Private/Continuous RW region, then finalized
     and cross-checked against ``uc.mem_regions()`` (the engine's own list).
     A rebuild or cross-check failure UNMAPs the fresh region, restores the
     previous model and stops -- no phantom committed pages, no fake
     ``R0 = 0``.
  4. the ledger charge (``ResourceLimit.charge``): an over-capacity or
     overlapping charge unmapps the region, restores the model and stops
     (the reference kernel's ``Reserve`` logs-and-succeeds on overflow is a
     defect deliberately not copied).

Only after all four steps succeed does the HLE write ``R0 = 0`` and
``R1 = target`` and advance the PC past the ``svc``. The ORIGINAL wrapper at
0x127f5c then performs ``str r1,[r2]`` through the caller's out pointer, and
the ORIGINAL caller performs its heap-size cache store (``str r4,[r5,#8]``
at 0x127cb8); both addresses and expected values are derived from the guest
register/stack state at the SVC (saved [SP] = out pointer, R3 = new
size, R5 = cache pointer) and registered as watches -- counted only when the engine's mem
hook observes the ORIGINAL guest instruction, never by a host write.

This module imports ``unicorn`` directly (never ``code_boot``) so the Runner
can import it without an import cycle; the runner object is passed in.
"""
from __future__ import annotations

import struct

from unicorn import UC_PROT_READ, UC_PROT_WRITE
from unicorn.arm_const import (
    UC_ARM_REG_CPSR,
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
)
from unicorn.unicorn import UcError

import kernel_3ds
import memory_3ds
import physical_3ds
import resource_3ds
import watch_boot

# The register file the same way code_boot.py names it (r0..r12, sp, lr, pc).
# Rebuilt here from the engine's own constants so this module never imports
# code_boot (the runner object is passed in; a top-level code_boot import
# would be a cycle).
_REG_IDS = [
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3,
    UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
    UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
    UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR,
]
_REG_NAMES = [f'r{i}' for i in range(13)] + ['sp', 'lr', 'pc', 'cpsr']

# The verbatim original wrapper bytes at 0x127f48 of this .code (recorded in
# the report for the observer; the guest executes them, the host never does):
#   0x127f48 push {r0, r4}
#   0x127f4c ldr r0,[sp,#8]      (op)
#   0x127f50 ldr r4,[sp,#0xc]    (permissions)
#   0x127f54 svc #1
#   0x127f58 ldr r2,[sp]         (r2 = the out pointer the wrapper saved)
#   0x127f5c str r1,[r2]         (the GUEST stores the allocated address)
#   0x127f60 add sp,#4
#   0x127f64 pop {r4}
#   0x127f68 bx lr
WRAPPER_PC = 0x127F48
WRAPPER_STORE_PC = 0x127F5C
WRAPPER_BYTES = bytes.fromhex(
    '11002de9' '08009de5' '0c409de5' '010000ef'
    '00209de5' '001082e5' '04d08de2' '04409de4' '1eff2fe1')


def _read_u32s(runner, uc, base: int, count: int) -> list[int] | None:
    """Read ``count`` guest u32 words (host read, no engine hook)."""
    out: list[int] = []
    for i in range(count):
        try:
            out.append(struct.unpack('<I', bytes(uc.mem_read(base + 4 * i, 4)))[0])
        except (UcError, struct.error):
            return None
    return out


def _engine_check(uc, model) -> dict:
    """Cross-check actual engine regions, including on a failed rollback."""
    engine = sorted((begin, end + 1, perm)
                    for begin, end, perm in uc.mem_regions())
    expected = sorted((r['base'], r['base'] + r['size'], r['perm'])
                      for r in model.regions)
    return {
        'engine_regions': [{'begin': hex(b), 'end': hex(e), 'perms': p}
                           for b, e, p in engine],
        'registered_regions': [{'base': hex(b), 'end': hex(e), 'perm': p}
                               for b, e, p in expected],
        'match': engine == expected,
        'note': ('mid-run ControlMemory cross-check of the VMA model against '
                 'Uc.mem_regions(); an unsuccessful rollback is reported as '
                 'a mismatch, never as committed pages or successful Result'),
    }


def seed_physical_pool(runner, mapped: list[dict]) -> None:
    """New profile only: replay the successful loader maps before any CPU step."""
    kernel = runner.kernel
    if kernel is None or kernel.memory_control != 'application-linear':
        return
    if kernel.application_physical_pool is not None:
        raise physical_3ds.PhysicalError('physical pool cannot be reseeded')
    if kernel.memory_map is None or not _engine_check(runner.uc, kernel.memory_map)['match']:
        raise physical_3ds.PhysicalError('loader model does not match actual engine storage')
    pool = physical_3ds.seed_application_pool(mapped, kernel.resource_limit_state)
    kernel.application_physical_pool = pool
    kernel.application_physical_seed = {
        **pool.as_record(), 'actual_storage_check': pool.check_bindings(runner.uc)}


def execute_memory_control_commit(runner, uc, addr: int, op_str: str, num: int,
                                  result: dict, mode: str, raw: bytes,
                                  insn_size: int) -> None:
    """Execute one ordinary or opt-in automatic LINEAR transaction, or stop.

    ``result`` is the kernel's ``ok: True`` plan: every input has already
    been checked (op/addr1/perms/alignment/heap range/overflow/free extent/
    budget/owner region). This function performs the transaction and the
    register outputs, and registers the two original-guest-store watches.
    """
    kernel = runner.kernel
    backing = kernel.resource_limit_state
    assert backing is not None  # dispatch only plans on a seeded backing
    target = result['target']
    size = result['size']
    perms = result['perms']
    linear = result['op']['linear']
    physical_before = result.get('_physical_before')
    physical_after = result.get('_physical_after')
    for previous in runner.memory_control_calls:
        if 'outptr_value_before_next_commit' not in previous:
            ptr = previous['outptr_saved_on_stack']
            previous['outptr_value_before_next_commit'] = (
                _read_u32s(runner, uc, ptr, 1) if ptr is not None else None)
    # Observation only: R0 is op, never the C outptr. Recognize the
    # original wrapper and read its saved R0 from [SP]; unknown wrappers
    # may still allocate, but do not receive an invented store watch.
    outptr = None
    try:
        if bytes(uc.mem_read(addr - 12, len(WRAPPER_BYTES))) == WRAPPER_BYTES:
            saved = _read_u32s(runner, uc, uc.reg_read(UC_ARM_REG_SP), 1)
            outptr = saved[0] if saved is not None else None
    except UcError:
        pass
    r4_at_svc = uc.reg_read(UC_ARM_REG_R4)
    r5_at_svc = uc.reg_read(UC_ARM_REG_R5)
    regs_before = dict(zip(_REG_NAMES, (uc.reg_read(rid) for rid in _REG_IDS), strict=True))
    # Input re-verification against the dispatch plan (defense in depth; the
    # dispatch already read these same registers).
    if (result['op']['op_word'] != regs_before['r0']
            or result.get('requested_addr0', target) != regs_before['r1']
            or result['addr1'] != regs_before['r2']
            or size != regs_before['r3']
            or perms != regs_before['r4']
            or (kernel.memory_control == 'application-linear'
                and (physical_before is None or physical_after is None
                     or kernel.application_physical_pool is not physical_before
                     or physical_before.used != backing.commit_value()
                     or physical_after.used != backing.commit_value() + size))):
        runner.stop('memory_control_failclosed',
                    {'pc': addr, 'file_off': runner.file_off(addr),
                     'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op_str,
                     'insn_id': None, 'mode': mode, 'svc_immediate': num,
                     'reason': 'input_mismatch', 'op_r0': regs_before['r0'],
                     'addr0_r1': regs_before['r1'],
                     'addr1_r2': regs_before['r2'], 'size_r3': regs_before['r3'],
                     'perms_r4': regs_before['r4'],
                     'detail': ('the verified plan does not match the guest '
                                'registers at the svc; the transaction is '
                                'not performed and no Result is written')})
        return

    old_map = kernel.memory_map
    assert old_map is not None  # the plan came from a finalized model
    mapped = False

    def _rollback(reason: str, detail: str) -> None:
        """Only unmap pages owned by this transaction; preserve prior state."""
        if mapped:
            try:
                uc.mem_unmap(target, size)
            except UcError as e:
                reason = 'rollback_unmap_failed'
                detail += f'; backend rollback failed: {e}; run must not resume'
        kernel.attach_memory_map(old_map)
        runner.memory_map_engine_check = _engine_check(uc, old_map)
        runner.stop('memory_control_failclosed',
                    {'pc': addr, 'file_off': runner.file_off(addr),
                     'bytes': raw.hex(), 'mnemonic': 'svc', 'op_str': op_str,
                     'insn_id': None, 'mode': mode, 'svc_immediate': num,
                     'reason': reason, 'detail': detail})

    # -- step 1: the engine mapping (RW, the reference kernel's perms) ------
    try:
        uc.mem_map(target, size, UC_PROT_READ | UC_PROT_WRITE)
        mapped = True
    except UcError as e:
        _rollback('engine_map_failed',
                  f'the engine refused to map [{target:#x},{target + size:#x}): '
                  f'{e}; the ledger and the VMA model are unchanged')
        return

    # -- step 2: the kernel-semantics zero fill of the fresh heap -----------
    try:
        zero_verified = True
        for offset in range(0, size, 0x100000):
            count = min(0x100000, size - offset)
            zeros = bytes(count)
            uc.mem_write(target + offset, zeros)
            if bytes(uc.mem_read(target + offset, count)) != zeros:
                zero_verified = False
                break
    except UcError as e:
        _rollback('zero_fill_failed',
                  f'the zero fill or its verification read failed: {e}')
        return
    if not zero_verified:
        _rollback('zero_init_verify_failed',
                  'the mapped range read back non-zero right after the '
                  'allocation-time zero fill: the backend did not retain '
                  'the kernel initialization, and no guest write has '
                  'happened yet -- refusing to hand the guest dirty pages')
        return

    # -- step 3: rebuild the VMA model and cross-check against the engine ---
    try:
        new_map = memory_3ds.rebuild_map_with_heap(
            old_map, target, size, perms, result['state'],
            origin=(f'{"linear" if linear else "heap"}-commit: SVC 0x01 at {addr:#x} mapped '
                    f'[{target:#x},{target + size:#x}) RW {result["state_name"]}'),
            state_source=('Azahar process.cpp HeapAllocate/LinearAllocate; '
                          'guest-physical ownership binds to actual Unicorn '
                          'storage only under application-linear; NOT host physical/DMA'))
    except kernel_3ds.MemoryMapError as e:
        _rollback('memory_model_update_failed',
                  f'the rebuilt VMA model is inconsistent: {e}; the fresh '
                  'mapping is unmapped and the previous model restored')
        return
    check = _engine_check(uc, new_map)
    if not check['match']:
        _rollback('engine_crosscheck_mismatch',
                  f'engine={check["engine_regions"]} '
                  f'model={check["registered_regions"]}: '
                  'the engine region list does not match the rebuilt model')
        return
    kernel.attach_memory_map(new_map)
    runner.memory_map_engine_check = check

    # -- step 4: charge the Application ledger ------------------------------
    try:
        backing.charge('linear_commit' if linear else 'heap_commit', target, size, perms,
                       source=(f'SVC 0x01 {"LINEAR" if linear else "ordinary"} COMMIT at '
                               f'{addr:#x}: actual UC mapping '
                               f'[{target:#x},{target + size:#x}) RW {result["state_name"]}; '
                               'Azahar Process HeapAllocate/LinearAllocate Reserve(Commit,size)'))
    except resource_3ds.ResourceLimitError as e:  # over-capacity / duplicate / overlap / unseeded
        _rollback('budget_charge_failed',
                  f'the ledger refused the charge: {e}; the fresh mapping '
                  'is unmapped, the previous VMA model is restored and no '
                  'commit is claimed')
        return

    # The immutable physical candidate is published ONLY after the real map,
    # zero verification, model cross-check and ledger charge all succeeded.
    if physical_after is not None:
        kernel.application_physical_pool = physical_after

    # -- success: the ONLY register writes of this HLE -----------------------
    uc.reg_write(UC_ARM_REG_R0, result['result'] & 0xFFFFFFFF)
    uc.reg_write(UC_ARM_REG_R1, target & 0xFFFFFFFF)
    next_pc = addr + insn_size
    uc.reg_write(UC_ARM_REG_PC, next_pc)
    # Count only completed transactions, never pure dispatch plans.
    kernel.memory_control_commits += 1
    regs_after = dict(zip(_REG_NAMES, (uc.reg_read(rid) for rid in _REG_IDS), strict=True))
    regs_after['pc'] = next_pc

    # -- the two ORIGINAL guest stores, observed not performed ---------------
    store_watches = []
    out_watch = {
        'address': outptr,
        'buffer': 'wrapper_outptr',
        'field': 'allocated_address',
        'offset': 0,
        'label': 'original_controlmemory_wrapper_store',
        'expected_value': target,
        'writer': (f'the original wrapper `str r1,[r2]` at {WRAPPER_STORE_PC:#x} '
                   '(r2 = the out pointer the caller passed in R0 and the '
                   'wrapper saved on its stack); r1 = the allocated address '
                   'the kernel returned'),
        'captures': [],
    }
    if outptr is not None:
        store_watches.append(out_watch)
    # The caller's heap-size cache store: the original caller (this run: the
    # heap-resize function at 0x127c68) stores the NEW SIZE it requested into
    # its cache structure (guest R5 at the svc, [r5,#8]; this run: 0xd3f570).
    # The wrapper preserves R3 (the size), so the value the caller stores is
    # the size the guest asked for at the svc -- the expected word is that
    # size, never a host constant. The address and value are derived from the
    # guest register state at the svc; if the caller does not use that shape
    # the watch simply goes unobserved and is reported, not fabricated.
    cache_watch_registered = False
    cache_addr = None
    if r5_at_svc and not linear:
        cache_addr = (r5_at_svc + 8) & 0xFFFFFFFF
        if runner.segment_of(cache_addr) in ('data', 'bss'):
            store_watches.append({
                'address': cache_addr,
                'buffer': 'caller_heap_size_cache',
                'field': 'heap_size',
                'offset': 8,
                'label': 'original_heap_resize_cache_store',
                'expected_value': size,
                'writer': ('the original caller\'s heap-size cache store '
                           '(this run: `str r4,[r5,#8]` at 0x127cb8 with '
                           'r5 = 0xd3f568, the cache pointer the caller '
                           'loaded from its image literal): the guest stores '
                           'the new size it requested (R3 at the svc, which '
                           'the wrapper preserves) into its cache'),
                'captures': [],
            })
            cache_watch_registered = True

    caller_before = None
    if linear and runner.segment_of(r5_at_svc) in ('data', 'bss'):
        caller_before = _read_u32s(runner, uc, r5_at_svc, 3)
        saved_r4 = _read_u32s(runner, uc, regs_before['sp'] + 4, 1)
        for offset, field, expected in ((0, 'linear_pool_address', target),
                                        (4, 'linear_pool_size', saved_r4[0] if saved_r4 else None)):
            if expected is not None:
                store_watches.append({
                    'address': r5_at_svc + offset, 'buffer': 'linear_pool',
                    'field': field, 'offset': offset, 'expected_value': expected,
                    'label': 'original_linear_pool_store', 'captures': [],
                    'writer': ('original caller streq [r5] / str [r5,#4]; '
                               'expected size is the wrapper-saved caller R4, not SVC RW3')})
    # Scratch outptr is reused by later calls. Retire previous watches so
    # captures belong to this invocation, not every call sharing the address.
    watch_boot.prepare(runner, uc, 'ControlMemory', addr, store_watches)
    runner.memory_control_store_watches = list(store_watches)
    rec = {
        'svc_number': hex(num),
        'name': 'ControlMemory',
        'contract': ('libctru svc.s:43-50 `svcControlMemory(volatile VAddr* '
                     'outAddr, VAddr addr0, VAddr addr1, u32 size, u32 op, '
                     'u32 permissions)`: guest R0 = the operation word (NOT '
                     'an output pointer), R1 = addr0, R2 = addr1, R3 = size, '
                     'R4 = permissions; the kernel returns R0=Result, '
                     'R1=allocated address. azahar svc.cpp:2242 SVC_Table row '
                     '0x01 "ControlMemory", svc.cpp:517-571: plain op3 -> '
                     'HeapAllocate; exact op10003 + automatic target -> '
                     'LinearAllocate only under application-linear; wrapper at '
                     f'{WRAPPER_PC:#x} stores the allocated address through '
                     'the caller\'s out pointer'),
        'mode': mode,
        'pc': addr,
        'file_off': runner.file_off(addr),
        'opcode': raw.hex(),
        'op_str': op_str,
        'insn_size': insn_size,
        'sp_at_svc': uc.reg_read(UC_ARM_REG_SP),
        'registers_before': regs_before,
        'registers_after': regs_after,
        'result': result['result'],
        'allocated_addr': target,
        'size': size,
        'requested_addr0': regs_before['r1'],
        'physical_allocation': result.get('physical_allocation'),
        'physical_pool_before': physical_before.as_record() if physical_before is not None else None,
        'physical_pool_after': physical_after.as_record() if physical_after is not None else None,
        'linear_pool_fields_before': caller_before,
        'linear_pool_fields_address': r5_at_svc if linear and caller_before is not None else None,
        'op': result['op'],
        'addr1_r2_at_svc': result['addr1'],
        'size_r3_at_svc': size,
        'perms_r4_at_svc': perms,
        'outptr_saved_on_stack': outptr,
        'r4_at_svc': r4_at_svc,
        'r5_at_svc': r5_at_svc,
        'region_descriptor': result['region_descriptor'],
        'free_extent_at_plan_time': result['free_extent'],
        'commit_before': result['commit_before'],
        'commit_after': result['commit_after'],
        'capacity': result['capacity'],
        'headroom_after': result['headroom_after'],
        'engine_map': {
            'range': f'[{target:#x},{target + size:#x})',
            'perm': UC_PROT_READ | UC_PROT_WRITE,
            'perm_name': 'rw',
            'source': ('uc.mem_map with the reference kernel\'s RW '
                       'permissions; a real engine mapping, verified against '
                       'Uc.mem_regions() below'),
        },
        'zero_init': {
            'filled_bytes': size,
            'verified_all_zero_at_allocation': True,
            'snapshot_moment': ('allocation time before guest resume: Azahar '
                                'process.cpp HeapAllocate/LinearAllocate zero fills '
                                'fresh FCRAM. This host initializes and verifies '
                                'the actual UC VA storage before handing it to the CPU. '
                                'Kernel initialization, not a guest write; run-end '
                                'guest-modified bytes are NOT claimed all zero'),
        },
        'vma_after': (new_map.resolve(target).get('vma')
                      if new_map.finalized else None),
        'store_watches': store_watches,
        'cache_watch_registered': cache_watch_registered,
        'cache_watch_address': cache_addr if cache_watch_registered else None,
        'expected_cache_value': size,
        'note': ('HLE wrote R0=Result and R1=allocated address only (no '
                 'guest memory write of its own beyond the kernel '
                 'initialization zeros); the store through the runtime out '
                 'pointer and the caller\'s heap-size cache store are '
                 'performed by the ORIGINAL guest code'),
    }
    runner.memory_control_calls.append(rec)
    runner.handled_svcs.append({
        'svc_number': hex(num), 'name': 'ControlMemory', 'pc': addr,
        'result': result['result'], 'target': target, 'size': size,
        'outptr_at_svc': outptr,
        'object': {'type': 'heap commit (no handle is minted by a COMMIT)'}})
    runner.events.append({'pc': addr, 'file_off': runner.file_off(addr),
                          'kind': 'svc_handled', 'insn': 'svc', 'op_str': op_str,
                          'svc': num, 'op_word': result['op']['op_word'],
                          'target': target, 'size': size, 'mode': mode,
                          'inferred': False})


def memory_control_record(runner) -> dict | None:
    """The end-of-run memory-control record (None = the feature is off)."""
    kernel = runner.kernel
    if kernel is None or kernel.memory_control == 'none':
        return None
    backing = kernel.resource_limit_state
    ps = kernel.process_state
    for rec in runner.memory_control_calls:
        rec['writer_stores'] = runner._summarize_store_watches(rec['store_watches'])
        rec['all_stores_observed'] = bool(rec['writer_stores']) and all(
            s['store_observed'] for s in rec['writer_stores'])
        outptr = rec['outptr_saved_on_stack']
        rec['wrapper_outptr_final'] = (
            _read_u32s(runner, runner.uc, outptr, 1) if outptr is not None else None)
        if rec.get('linear_pool_fields_address') is not None:
            rec['linear_pool_fields_final'] = _read_u32s(
                runner, runner.uc, rec['linear_pool_fields_address'], 3)
        rec['outptr_final_semantics'] = 'run-end scratch value; may be overwritten by a LATER call'
        if rec.get('cache_watch_address') is not None:
            rec['cache_final'] = _read_u32s(runner, runner.uc,
                                            rec['cache_watch_address'], 1)
            rec['cache_holds_new_size'] = (
                rec['cache_final'] is not None
                and rec['cache_final'][0] == rec['expected_cache_value'])
    mm = kernel.memory_map
    vma_now = None
    if mm is not None and mm.finalized and runner.memory_control_calls:
        last = runner.memory_control_calls[-1]
        vma_now = mm.resolve(last['allocated_addr']).get('vma')
    seeded = backing.seeded if backing is not None else False
    commit = backing.commit_value() if (backing is not None and seeded) else None
    return {
        'policy': kernel.memory_control,
        'region_descriptor': (ps.misc_descriptor if ps is not None else None),
        'region_name': (ps.misc_descriptor['memory_region_name']
                        if (ps is not None and ps.misc_descriptor is not None)
                        else None),
        'commits': runner.memory_control_calls,
        'commit_count': kernel.memory_control_commits,
        'commit_value': commit,
        'commit_value_hex': f'0x{commit:08x}' if commit is not None else None,
        'capacity': backing.capacity if backing is not None else None,
        'within_capacity': (commit is not None and backing is not None
                             and commit <= backing.capacity),
        'ledger': (backing.as_record() if backing is not None else None),
        'heap_vma_at_run_end': vma_now,
        'physical_pool_seed': kernel.application_physical_seed,
        'physical_pool': ({**kernel.application_physical_pool.as_record(),
                           'used_matches_commit': kernel.application_physical_pool.used == commit,
                           'actual_storage_check': kernel.application_physical_pool.check_bindings(runner.uc)}
                          if kernel.application_physical_pool is not None else None),
        'note': ('a completed COMMIT maps a real Unicorn guest heap, '
                 'zero-initialized at allocation, Private or Continuous/RW and charged '
                 'to Application Commit. The original CPU then resumes '
                 'until the next unsupported boundary; this does not imply '
                 'game/menu/resource boot or a hardware allocation capture'),
    }
