"""Real Kernel/ThreadManager/Unicorn three-thread tests for the SVC 0x22 Signal subset.

Fixture chain (generated guest bytes; no original game file, no mocked result dict):

  1. the accepted single-waiter transfer leaves the real state of this round: main
     Ready 48, child 2 blocked on its SM notification semaphore, child 3 the
     Running current thread at priority 47 (its own TLS base already in R4).
  2. child 3's ARM ``bx lr`` returns to a real Thumb caller which executes the
     libctru ``svcCreateAddressArbiter`` wrapper (``push {r0}; svc #0x21;
     pop {r2}; str r1,[r2]; bx lr``) -- the arbiter is created by an ACTUAL SVC
     0x21 at run time, so its typed wait registry and host provenance come from
     this execution, not from the test;
  3. the caller then executes the libctru ``svcArbitrateAddress`` wrapper
     (``push {r4,r5}; ldr r4,[sp,#8]; ldr r5,[sp,#12]; svc #0x22; pop {r4,r5};
     bx lr``) with R0 = the DYNAMIC handle, R1 = a target address, R2 = 0 (type
     Signal) and R3 = -1 (the timeout in R4:R5 is recorded, never used);
  4. the deferred transaction keeps the current thread Running, stages
     R0 = 0 / PC = trap + 4, and the guest's own POP -> BX -> caller store writes
     the real 0 Result over the 0x66 sentinel in its own TLS.

The target word lives in the image's BSS: it is seeded to a NONZERO opaque value
by this fixture and is never read or written by the transaction (UC read/write
hooks around the whole run prove that), so nothing about it is known or trusted.

Everything is host Unicorn: not 3DS hardware, not PSV, not a game boot.
"""
import contextlib
import copy
import io
import json
import struct
import tempfile
import unittest
from copy import deepcopy
from pathlib import Path
from unittest import mock

from unicorn import UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE
from unicorn import arm_const as arm

import apt_release_boot  # noqa: F401 - imported BEFORE any patch: apt_release_context

# does `from kernel_3ds import Kernel3DS` at import time, so importing it lazily
# inside a patched fixture run would capture the fixture's subclass instead of
# the real class (the existing owner-release tests rely on the same ordering).
import arbiter_signal_boot
import code_boot
import kernel_3ds
from test_apt_contended_runner import ContendedRunnerTests
from test_wait_n_runner import fixture_files

KIND = 'address_arbiter_signal_all_empty'
TRAP_PC = 0x10047C
POP_PC = 0x100480
BX_PC = 0x100484
CALLER_PC = 0x1002D8
CALLER2_PC = 0x1002DE
TARGET_SEED = 0xA5A5C3C3

# Main thread 1 releases the APT mutex to the single waiter (the accepted
# transfer), child 3 resumes with ``bx lr`` into the Thumb caller below, and the
# two ARM wrappers are the ORIGINAL libctru instructions.
FIXTURE_WORDS = (
    (0x6C, 0xE59F01CC),   # ldr r0,[pc,#0x1cc]  -> 0x100240 (dynamic mutex handle)
    (0x70, 0xEF000014),   # svc #0x14           single-waiter transfer to child 3
    (0x284, 0xE28FE039),  # add lr,pc,#0x39     -> LR = 0x1002C5 (Thumb caller 0x2C4)
    (0x29C, 0xE12FFF1E),  # bx lr               (transfer resumes here)
    (0x2C4, 0x1C20),      # adds r0,r4,#0       outptr = own TLS base (writable)
    (0x2C6, 0x4B0E),      # ldr r3,[pc,#0x38]   -> 0x100440 CreateAddressArbiter wrapper
    (0x2C8, 0x4798),      # blx r3
    (0x2CA, 0x1C0E),      # adds r6,r1,#0       DYNAMIC handle kept for a later call
    (0x2CC, 0x1C08),      # adds r0,r1,#0       R0 = DYNAMIC handle from SVC 0x21
    (0x2CE, 0x490F),      # ldr r1,[pc,#0x3c]   -> 0x10030C target address KEY
    (0x2D0, 0x2200),      # movs r2,#0          arbitration type Signal
    (0x2D2, 0x4B0D),      # ldr r3,[pc,#0x34]   -> 0x100308 literal 0xFFFFFFFF (value -1)
    (0x2D4, 0x4D0B),      # ldr r5,[pc,#0x2c]   -> 0x100304 svcArbitrateAddress wrapper
    (0x2D6, 0x47A8),      # blx r5
    (0x2D8, 0x6020),      # str r0,[r4]         real 0 Result over the 0x66 sentinel
    (0x2DA, 0xDF7F),      # svc #0x7f           bounded stop after the store
    (0x300, 0x100440), (0x304, 0x100470), (0x308, 0xFFFFFFFF), (0x30C, 0x102100),
    # libctru svcCreateAddressArbiter, svc.s:235-241
    (0x440, 0xE92D0001), (0x444, 0xEF000021), (0x448, 0xE8BD0004),
    (0x44C, 0xE5821000), (0x450, 0xE12FFF1E),
    # libctru svcArbitrateAddress, svc.s:243-247
    (0x470, 0xE92D0030), (0x474, 0xE59D4008), (0x478, 0xE59D500C),
    (0x47C, 0xEF000022), (0x480, 0xE8BD0030), (0x484, 0xE12FFF1E),
)
# The SAME SVC 0x22 wrapper PC (0x10047C) is trapped a second time: the caller
# reloads the dynamic handle into R0 and calls the identical wrapper again.
SECOND_SIGNAL_WORDS = (
    (0x2DA, 0x1C30),      # adds r0,r6,#0       handle again
    (0x2DC, 0x47A8),      # blx r5              SAME wrapper / SAME trap PC
    (0x2DE, 0x6020),      # str r0,[r4]         real 0 Result again
    (0x2E0, 0xDF7F),      # svc #0x7f           bounded stop
)


def fixture(profile='signal-all-empty', budget=None, before_signal=None,
            checkpoint_fault=None, register_hook=None, snapshot_fault=None,
            two_signals=False, observe_hook=None):
    captured: dict = {'requests': 0}
    base_runner = code_boot.Runner

    class SyntheticRunner(base_runner):
        def __init__(self, layout, code, *args, **kwargs):
            body = bytearray(code)
            for offset, word in FIXTURE_WORDS:
                struct.pack_into('<I', body, offset, word)
            if two_signals:
                for offset, word in SECOND_SIGNAL_WORDS:
                    struct.pack_into('<I', body, offset, word)
            super().__init__(layout, bytes(body), *args, **kwargs)
            # The transfer that puts child 3 in the real Running/current state is
            # the EXISTING opt-in profile, enabled explicitly by this fixture; the
            # new profile only ever handles SVC 0x22.
            self.mutex_release = 'apt-single-waiter'
            self.address_arbitration = profile

    old_request = arbiter_signal_boot.request

    def request(runner, uc, pc, raw, mode, size):
        captured['requests'] += 1
        if captured['requests'] == 1:
            k = runner.kernel
            current = k.thread_state
            target = runner.layout['bss']['start']
            captured.update(target=target, tls_base=current.slot_base,
                            thread_id=current.thread_id, trap_pc=pc, uc=uc)
            captured['arbiter_before'] = [obj for obj in handles(k).objects.values()
                                          if isinstance(obj, kernel_3ds.AddressArbiter)]
            captured['handle'] = uc.reg_read(arm.UC_ARM_REG_R0)
            captured['target_word_before'] = struct.pack('<I', TARGET_SEED)
            uc.mem_write(target, captured['target_word_before'])
            uc.mem_write(current.slot_base, struct.pack('<I', 0x66))
            captured['pre_tls'] = bytes(uc.mem_read(current.slot_base, 4))
            # Independent observation of every guest access to the target word.
            captured['target_reads'] = []
            captured['target_writes'] = []

            def on_read(uc_, access, address, size_, value, ud):
                if address < target + 4 and target < address + size_:
                    captured['target_reads'].append((address, size_))

            def on_write(uc_, access, address, size_, value, ud):
                if address < target + 4 and target < address + size_:
                    captured['target_writes'].append((address, size_, value))

            uc.hook_add(UC_HOOK_MEM_READ, on_read)
            uc.hook_add(UC_HOOK_MEM_WRITE, on_write)
        if before_signal is not None:
            before_signal(runner, uc)
        return old_request(runner, uc, pc, raw, mode, size)

    def checkpoint(stage):
        if checkpoint_fault is None:
            return
        if callable(checkpoint_fault):
            checkpoint_fault(stage)
        elif stage == checkpoint_fault:
            raise RuntimeError('injected ' + stage + ' failure')

    old_register = arbiter_signal_boot._register_observer

    def register(runner, record, plan, uc):
        old_register(runner, record, plan, uc)
        if register_hook is not None:
            register_hook(runner, uc, plan)

    old_observe = arbiter_signal_boot.observe
    observe_calls = {'n': 0}

    def observe(runner, uc, pc, size):
        observe_calls['n'] += 1
        if observe_hook is not None:
            observe_hook(runner, uc, pc, size, observe_calls['n'], old_observe)
        else:
            old_observe(runner, uc, pc, size)

    old_snapshot = arbiter_signal_boot.architecture_snapshot

    def snapshot(uc):
        if snapshot_fault is not None and snapshot_fault():
            raise RuntimeError('injected CPU snapshot failure')
        return old_snapshot(uc)

    patches = [mock.patch.object(code_boot, 'Runner', SyntheticRunner),
               mock.patch.object(arbiter_signal_boot, 'request', side_effect=request)]
    if checkpoint_fault is not None:
        patches.append(mock.patch.object(arbiter_signal_boot, '_checkpoint',
                                         side_effect=checkpoint))
    if register_hook is not None:
        patches.append(mock.patch.object(arbiter_signal_boot, '_register_observer',
                                         side_effect=register))
    if snapshot_fault is not None:
        patches.append(mock.patch.object(arbiter_signal_boot, 'architecture_snapshot',
                                        side_effect=snapshot))
    if observe_hook is not None:
        patches.append(mock.patch.object(arbiter_signal_boot, 'observe',
                                        side_effect=observe))
    with contextlib.ExitStack() as stack:
        for patcher in patches:
            stack.enter_context(patcher)
        result = ContendedRunnerTests()._contended_fixture(captured, budget=budget)
    return (*result, captured)


def handles(k):
    table = k.handles
    assert table is not None
    return table


def scheduler(k):
    manager = k.thread_manager
    assert manager is not None
    return manager


def current_thread_id(k):
    state = k.thread_state
    assert state is not None
    return state.thread_id


def sole_arbiter(runner):
    objs = [obj for obj in handles(runner.kernel).objects.values()
            if isinstance(obj, kernel_3ds.AddressArbiter)]
    assert len(objs) == 1
    return objs[0]


class ArbiterSignalRunnerTests(unittest.TestCase):
    def test_real_svc21_then_signal_empty_native_chain(self):
        k, runner, report, captured = fixture()
        manager = scheduler(k)
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(report['pc_at_stop'], 0x1002DA)
        self.assertEqual(report['address_arbitration']['profile'], 'signal-all-empty')
        record, = report['address_arbitration']['transactions']
        self.assertEqual(record['kind'], KIND)
        # The arbiter is the object an ACTUAL SVC 0x21 created in this run.
        names = [call['name'] for call in report['handled_svcs']]
        self.assertEqual(names, ['CreateAddressArbiter', 'ArbitrateAddress'])
        create = report['handled_svcs'][0]
        arbiter = captured['arbiter_before'][0]
        self.assertEqual((create['handle'], create['result']), (arbiter.handle, 0))
        self.assertEqual(record['handle'], create['handle'])
        self.assertIs(handles(k).lookup(create['handle']), arbiter)
        # Typed wait registry: born empty at creation, unchanged by the signal.
        registry = arbiter.wait_registry
        self.assertIsInstance(registry, kernel_3ds.ArbiterWaitRegistry)
        self.assertEqual((registry.entries, registry.mutations, registry.is_empty()),
                         ((), 0, True))
        provenance = registry.provenance
        self.assertIs(provenance['kernel'](), k)
        self.assertIs(provenance['handles'](), k.handles)
        self.assertIs(provenance['process'], k.process_identity)
        self.assertEqual(arbiter.registered_ranges, 0)  # legacy diagnostic only
        # Scheduler: current thread 3 stays Running, main Ready 48, child 2 blocked.
        self.assertEqual(manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertEqual((manager.current_id, current_thread_id(k)), (3, 3))
        self.assertEqual((manager.priorities[1], manager.priorities[2],
                          manager.priorities[3]), (48, 24, 47))
        self.assertEqual(sorted(manager.waits), [2])
        self.assertEqual(manager.waits[2].backing.count, 0)
        history = record['history']
        self.assertEqual((history['signed_value'], history['arbitration_type'],
                          history['timeout_ignored']), (-1, 0, True))
        self.assertEqual((history['woken_threads'], history['ticks_added'],
                          history['context_switch'], history['guest_memory_written'],
                          history['guest_word_read'], history['target_word_known'],
                          history['target_word_trusted']),
                         (0, 0, False, False, False, False, False))
        self.assertEqual(history['priority_tick_compensation_threshold'], 49)
        self.assertEqual(history['registry_provenance']['created_by_this_kernel'], True)
        self.assertEqual(history['registry_provenance']['created_by_this_handle_table'], True)
        self.assertEqual(history['registry_provenance']['created_by_this_process'], True)
        self.assertEqual(history['registry_provenance']['create_pc'], create['pc'])
        self.assertEqual(history['arbiter_object']['registry']['entries'], [])
        self.assertEqual(history['arbiter_object']['registry']['mutations'], 0)
        # Boundary checks: everything but R0/PC identical, no new wait, no switch.
        checks = history['boundary_checks']
        self.assertTrue(all(checks['stable_components'].values()))
        self.assertTrue(all(value for key, value in checks.items() if key != 'stable_components'))
        pre = history['boundary_pre']['cpu_architecture']
        post = history['boundary_post']['cpu_architecture']
        expected = deepcopy(pre)
        expected['gpr']['r0'] = 0
        expected['gpr']['pc'] = TRAP_PC + 4
        self.assertEqual(post, expected)
        self.assertEqual(record['trap']['r3_signed_value'], -1)
        self.assertEqual(record['trap']['r2_arbitration_type'], 0)
        self.assertEqual(record['trap']['r1_target_address'], captured['target'])
        self.assertEqual(record['prepared_return']['r0'], 0)
        self.assertFalse(record['prepared_return']['native_svc'])
        self.assertEqual(record['svc_counts'], {'ArbitrateAddress': 1})
        # The target word is opaque input: unchanged, never read, never written.
        self.assertEqual(bytes(runner.uc.mem_read(captured['target'], 4)),
                         captured['target_word_before'])
        self.assertEqual(int.from_bytes(captured['target_word_before'], 'little'), TARGET_SEED)
        self.assertEqual((captured['target_reads'], captured['target_writes']), ([], []))
        # The real 0 Result reaches the guest only through its own native store.
        self.assertEqual(captured['pre_tls'], struct.pack('<I', 0x66))
        self.assertEqual(int.from_bytes(runner.uc.mem_read(captured['tls_base'], 4), 'little'), 0)
        # Native three-hook chain: POP is proven by the BX hook, BX by the caller hook.
        observer, = record['observers']
        instructions = observer['instructions']
        self.assertEqual([(item['pc'], item['role'], item['raw_hex'], item['mode'], item['size'])
                          for item in instructions],
                         [(POP_PC, 'wrapper_pop_r4_r5', '3000bde8', 'arm', 4),
                          (BX_PC, 'wrapper_bx_lr', '1eff2fe1', 'arm', 4),
                          (CALLER_PC, "caller_after_bx_lr", "2060", "thumb", 2)])
        self.assertEqual(instructions[0]['next_pc'], BX_PC)
        self.assertEqual(instructions[1]['next_pc'], CALLER_PC)
        self.assertTrue(observer['pop_executed_by_bx_hook'])
        self.assertTrue(observer['bx_executed_by_caller_hook'])
        self.assertTrue(observer['native_guest_executed_by_thread'])
        self.assertEqual(observer['native_execution_witness'], 'caller_hook_confirmed')
        self.assertTrue(observer['same_thread_verified'])
        self.assertTrue(observer['live_tpidruro_matches'])
        self.assertEqual(arbiter_signal_boot.binding_count(runner), 0)
        # No raw UC/thread/cycle/token identity leaks into the NEW record surface
        # (the pre-existing blocked wait record schema is untouched and is not
        # produced by this transaction).
        self.assertNotIn('uc', record)
        for part in ('trap', 'prepared_return', 'observers'):
            self.assertNotIn('unicorn_context', json.dumps(record[part]))
        for part in ('arbiter_object', 'registry_provenance', 'linearization'):
            self.assertNotIn('unicorn_context', json.dumps(history[part]))
        self.assertNotIn('token', json.dumps(history['registry_provenance']))
        json.dumps(report)

    def test_target_is_the_image_bss(self):
        _k, runner, _report, captured = fixture()
        self.assertEqual(runner.layout['bss']['start'], 0x102100)
        self.assertEqual(captured['target'], 0x102100)

    def test_default_profile_leaves_svc22_unhandled(self):
        k, runner, report, _captured = fixture(profile='none')
        self.assertEqual(report['address_arbitration'],
                         {'profile': 'none', 'transactions': []})
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(report['pc_at_stop'], TRAP_PC)
        self.assertEqual(report['stop_detail']['svc_immediate'], 0x22)
        self.assertEqual(report['stop_detail']['bytes'], '220000ef')
        arbiter = sole_arbiter(runner)
        self.assertIsNotNone(arbiter)
        self.assertEqual(handles(k).lookup(arbiter.handle), arbiter)
        self.assertEqual((arbiter.wait_registry.entries, arbiter.closed), ((), False))
        self.assertEqual(scheduler(k).status[3], 'Running')
        self.assertEqual([c['name'] for c in report['handled_svcs']],
                         ['CreateAddressArbiter'])
        self.assertEqual(runner.arbiter_signal_records, [])

    def test_refusal_matrix_has_no_side_effects(self):
        def mutate_arbiter(change):
            def apply(runner, uc):
                change(sole_arbiter(runner), runner, uc)
            return apply

        def legacy_swap(backfill):
            def apply(runner, uc):
                k = runner.kernel
                real = sole_arbiter(runner)
                legacy = kernel_3ds.AddressArbiter(real.handle, real.create_pc,
                                                   real.create_insn_count)
                if backfill:
                    object.__setattr__(legacy.wait_registry, '_provenance',
                                       {'kernel': real.birth_seal._kernel,
                                        'handles': real.birth_seal._handles,
                                        'process': real.birth_seal.process})
                handles(k).objects[real.handle] = legacy
            return apply

        cases = {
            'invalid_arbiter_identity': (
                lambda runner, uc: uc.reg_write(arm.UC_ARM_REG_R0, 0xFFFF8000),
                'invalid_arbiter_identity'),
            'closed_arbiter': (mutate_arbiter(lambda a, r, u: a.close()),
                               'invalid_arbiter_identity'),
            # The born-identity seal: only the EXACT registry instance that the
            # real SVC 0x21 allocation bound to this object can pass.
            'swapped_registry_with_legal_provenance': (
                mutate_arbiter(lambda a, r, u: object.__setattr__(
                    a, '_wait_registry',
                    kernel_3ds.ArbiterWaitRegistry(
                        dict(a.birth_seal.provenance)))),
                'registry_not_born_with_object'),
            'borrowed_registry_from_same_domain_arbiter': (
                mutate_arbiter(lambda a, r, u: object.__setattr__(
                    a, '_wait_registry',
                    kernel_3ds.AddressArbiter(90, a.create_pc, a.create_insn_count,
                                              {'kernel': a.birth_seal._kernel,
                                               'handles': a.birth_seal._handles,
                                               'process': a.birth_seal.process}).wait_registry)),
                'registry_not_born_with_object'),
            'replaced_provenance_dict': (
                mutate_arbiter(lambda a, r, u: object.__setattr__(
                    a.wait_registry, '_provenance',
                    dict(a.wait_registry.provenance))),
                'altered_registry_provenance'),
            'foreign_registry_provenance': (
                mutate_arbiter(lambda a, r, u: object.__setattr__(
                    a.birth_seal, '_process', object())),
                'foreign_registry_provenance'),
            'foreign_kernel_seal': (
                mutate_arbiter(lambda a, r, u: object.__setattr__(
                    a.birth_seal, '_kernel', lambda: object())),
                'foreign_registry_provenance'),
            # A LEGACY object is born without an owner; filling a correct
            # same-domain provenance later can never authorize it.
            'legacy_object_born_without_owner': (legacy_swap(False),
                                                 'missing_registry_provenance'),
            'legacy_then_provenance_backfilled': (legacy_swap(True),
                                                 'missing_registry_provenance'),
            'nonempty_waiters': (
                mutate_arbiter(lambda a, r, u: setattr(
                    a.wait_registry, 'entries', ({'thread_id': 2},))),
                'unsupported_wait_registry'),
            'mutated_registry_counter': (
                mutate_arbiter(lambda a, r, u: setattr(a.wait_registry, 'mutations', 1)),
                'unsupported_wait_registry'),
            'type_one': (lambda runner, uc: uc.reg_write(arm.UC_ARM_REG_R2, 1),
                         'unsupported_arbitration_type'),
            'count_zero': (lambda runner, uc: uc.reg_write(arm.UC_ARM_REG_R3, 0),
                           'unsupported_signal_value'),
            'count_minus_two': (lambda runner, uc: uc.reg_write(arm.UC_ARM_REG_R3, 0xFFFFFFFE),
                                'unsupported_signal_value'),
            'priority_49': (mutate_arbiter(
                lambda a, r, u: r.kernel.thread_manager.priorities.__setitem__(3, 49)
                or r.kernel.thread_manager.nominal_priorities.__setitem__(3, 49)),
                'unsupported_priority_tick_compensation'),
            'ready_equal_priority': (mutate_arbiter(
                lambda a, r, u: r.kernel.thread_manager.priorities.__setitem__(1, 47)),
                'unsupported_ready_competition'),
            'unaligned_target': (
                lambda runner, uc: uc.reg_write(arm.UC_ARM_REG_R1,
                                                uc.reg_read(arm.UC_ARM_REG_R1) + 2),
                'unsupported_target_address'),
            'running_peer': (mutate_arbiter(
                lambda a, r, u: r.kernel.thread_manager.status.__setitem__(1, 'Running')),
                'unsupported_competing_thread'),
            'arbiter_wait': (mutate_arbiter(
                lambda a, r, u: r.kernel.thread_manager.backing_waiters.__setitem__(a, {})),
                'arbiter_has_waiters'),
        }
        for name, (mutation, reason) in cases.items():
            with self.subTest(case=name):
                _k, runner, report, captured = fixture(before_signal=mutation)
                self.assertEqual(report['stop_category'], 'arbiter_signal_request_refused')
                detail = report['stop_detail']
                self.assertEqual(detail['reason'], 'invalid_arbiter_signal_plan')
                self.assertEqual(detail['prepare_reason'], reason)
                self.assertEqual(report['address_arbitration']['transactions'], [])
                self.assertEqual(report['pc_at_stop'], TRAP_PC)
                self.assertEqual((captured['target_reads'], captured['target_writes']), ([], []))
                self.assertEqual(bytes(runner.uc.mem_read(captured['target'], 4)),
                                 captured['target_word_before'])
                self.assertEqual([call['name'] for call in report['handled_svcs']],
                                 ['CreateAddressArbiter'])
                self.assertEqual(runner.arbiter_signal_records, [])

    def test_checkpoint_fault_matrix_rolls_back(self):
        for stage in ('model_empty_resume_all', 'model_no_tick_compensation',
                      'cpu_return_write', 'cpu_readback', 'record', 'post_append',
                      'post_observe', 'post_record_linearization'):
            with self.subTest(stage=stage):
                k, runner, report, captured = fixture(checkpoint_fault=stage)
                manager = scheduler(k)
                detail = report['stop_detail']
                self.assertEqual(report['stop_category'],
                                 'arbiter_signal_transaction_rolled_back')
                self.assertTrue(detail['restoration_confirmed'])
                self.assertIs(detail['transaction_committed'], False)
                self.assertTrue(detail['cpu_restored'])
                self.assertTrue(detail['recovery_confirmed'])
                self.assertEqual(report['address_arbitration']['transactions'], [])
                self.assertEqual([call['name'] for call in report['handled_svcs']],
                                 ['CreateAddressArbiter'])
                self.assertEqual(runner.arbiter_signal_records, [])
                self.assertEqual(arbiter_signal_boot.architecture_snapshot(runner.uc),
                                 detail['boundary_pre']['cpu_architecture'])
                self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
                self.assertEqual(manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
                self.assertEqual((manager.current_id, current_thread_id(k)), (3, 3))
                self.assertEqual((manager.priorities[1], manager.priorities[3]), (48, 47))
                arbiter = sole_arbiter(runner)
                self.assertEqual((arbiter.wait_registry.entries, arbiter.closed), ((), False))
                self.assertEqual((captured['target_reads'], captured['target_writes']), ([], []))
                # Nothing ran past the trap: the sentinel is still in the TLS.
                self.assertEqual(int.from_bytes(runner.uc.mem_read(captured['tls_base'], 4),
                                                'little'), 0x66)

    def test_model_stage_cpu_damage_is_really_restored(self):
        def damage_then_fail(stage):
            if stage != 'model_empty_resume_all':
                return
            uc = last['uc']
            uc.reg_write(arm.UC_ARM_REG_R12, 0xDEADBEEF)
            uc.reg_write(arm.UC_ARM_REG_D3, 0x1122334455667788)
            uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xAABBCCDD)
            uc.reg_write(arm.UC_ARM_REG_SPSR, 0x60000010)
            uc.reg_write(arm.UC_ARM_REG_PC, 0x100100)
            raise RuntimeError('injected model-stage failure after real CPU damage')

        last = {}

        def before(runner, uc):
            last['uc'] = uc

        _k, runner, report, _captured = fixture(before_signal=before,
                                               checkpoint_fault=damage_then_fail)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'], 'arbiter_signal_transaction_rolled_back')
        self.assertTrue(detail['restoration_confirmed'])
        self.assertEqual(detail['cpu_state'], 'verified_restored')
        self.assertTrue(detail['context_restore_attempted'])
        self.assertEqual(arbiter_signal_boot.architecture_snapshot(runner.uc),
                         detail['boundary_pre']['cpu_architecture'])
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R12), 
                         detail['boundary_pre']['cpu_architecture']['gpr']['r12'])
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
        self.assertEqual(runner.uc.cpr_read(15, 0, 13, 0, 2, 0, False),
                         detail['boundary_pre']['cpu_architecture']['tpidrurw'])

    def test_evidence_capacity_rolls_back_instead_of_publishing(self):
        def fill(runner, uc):
            runner.arbiter_signal_records.extend({'kind': 'placeholder', 'n': index}
                                                 for index in range(8))

        _k, runner, report, _captured = fixture(before_signal=fill)
        self.assertEqual(report['stop_category'], 'arbiter_signal_transaction_rolled_back')
        self.assertTrue(report['stop_detail']['restoration_confirmed'])
        self.assertEqual(len(runner.arbiter_signal_records), 8)
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)

    def test_cpu_snapshot_unavailable_makes_rollback_unknown(self):
        state = {'fail': False}

        def checkpoint(stage):
            if stage == 'record':
                state['fail'] = True
                raise RuntimeError('injected record failure')

        _k, _runner, report, _captured = fixture(checkpoint_fault=checkpoint,
                                                snapshot_fault=lambda: state['fail'])
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'],
                         'arbiter_signal_transaction_rollback_failed')
        self.assertFalse(detail['restoration_confirmed'])
        self.assertIsNone(detail['transaction_committed'])
        self.assertEqual(detail['cpu_state'], 'snapshot_unavailable')
        self.assertFalse(detail['recovery_confirmed'])
        self.assertEqual(report['address_arbitration']['transactions'], [])

    def test_observer_identity_mismatch_is_terminal_after_commit(self):
        def break_current(runner, uc, plan):
            runner.kernel.thread_manager.current_id = 1

        _k, runner, report, captured = fixture(register_hook=break_current)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'],
                         'arbiter_signal_observer_identity_mismatch')
        self.assertTrue(detail['transaction_committed'])
        self.assertEqual(detail['reason'], 'thread_not_current_or_replaced')
        record, = report['address_arbitration']['transactions']
        observer, = record['observers']
        self.assertEqual(observer['instructions'], [])
        self.assertFalse(observer['native_guest_executed_by_thread'])
        self.assertEqual(observer['native_execution_witness'], 'identity_failure')
        # The committed R0/PC return is real; no native chain of this subset ran.
        self.assertEqual(int.from_bytes(runner.uc.mem_read(captured['tls_base'], 4), 'little'),
                         0x66)

    def test_budget_exhaustion_before_the_caller_is_incomplete_not_executed(self):
        # The shared budget is exhausted at the signal boundary exactly like a
        # real run: `before_signal` runs inside the SVC hook, so `runner.count`
        # is the trap count and capping the budget leaves 0 or 1 guest
        # instruction for the native chain.
        for delta, expected, length in ((0, 'not_witnessed', 0),
                                        (1, 'incomplete_next_hook_missing', 1)):
            with self.subTest(delta=delta):
                def cap(runner, uc, limit=delta):
                    runner.max_instructions = runner.count + limit

                k, _runner, report, _captured = fixture(before_signal=cap)
                self.assertEqual(report['stop_category'], 'stopped_budget')
                record, = report['address_arbitration']['transactions']
                observer, = record['observers']
                self.assertEqual(observer['native_execution_witness'], expected)
                self.assertFalse(observer['native_guest_executed_by_thread'])
                self.assertFalse(observer['pop_executed_by_bx_hook'])
                self.assertFalse(observer['bx_executed_by_caller_hook'])
                self.assertEqual(len(observer['instructions']), length)
                if length:
                    self.assertNotIn('next_readback', observer['instructions'][0])
                self.assertEqual(len([o for o in handles(k).objects.values()
                                       if isinstance(o, kernel_3ds.AddressArbiter)]), 1)

    # -- gap 2: the same SVC 0x22 PC commits, then fails, and nothing of the ----
    # successful history may be withdrawn by the failed second transaction.
    def _two_signal_failure(self, fail_stage, cap_fill=False):
        state: dict = {'n': 0, 'armed': False}

        def before(runner, uc):
            state['n'] += 1
            state['uc'] = uc
            if state['n'] == 2:
                state['armed'] = True
                state['first_record'] = runner.arbiter_signal_records[0]
                state['handled_before'] = list(runner.handled_svcs)
                state['records_before'] = list(runner.arbiter_signal_records)
                state['entries_before'] = len(runner.handled_svcs)
                state['records_len_before'] = len(runner.arbiter_signal_records)
                if cap_fill:
                    runner.arbiter_signal_records.extend({'kind': 'placeholder', 'n': i}
                                                         for i in range(7))
                    state['records_len_before'] = len(runner.arbiter_signal_records)

        def checkpoint(stage):
            if not state['armed']:
                return
            if stage == 'cpu_readback' and fail_stage == 'cpu_readback':
                state['uc'].reg_write(arm.UC_ARM_REG_R12, 0xBADF00D)
                state['uc'].reg_write(arm.UC_ARM_REG_PC, 0x100100)
                raise RuntimeError('injected second-signal CPU damage')
            if stage == fail_stage:
                raise RuntimeError('injected second-signal ' + stage + ' failure')

        return fixture(two_signals=True, before_signal=before,
                       checkpoint_fault=checkpoint), state

    def test_same_svc22_pc_twice_then_late_failure_preserves_the_first_success(self):
        for stage, cap_fill in (('post_append', False), ('post_observe', False),
                                ('record', True), ('cpu_readback', False)):
            with self.subTest(stage=stage, cap_fill=cap_fill):
                (_k, runner, report, captured), state = self._two_signal_failure(
                    stage, cap_fill)
                detail = report['stop_detail']
                self.assertEqual(report['stop_category'],
                                 'arbiter_signal_transaction_rolled_back')
                self.assertTrue(detail['restoration_confirmed'])
                self.assertIs(detail['transaction_committed'], False)
                self.assertTrue(detail['records_restored'])
                self.assertTrue(detail['handled_svcs_restored'])
                # The FIRST success survives by object identity, the second record
                # and its handled-service entry are gone, total counts are back.
                self.assertIs(runner.arbiter_signal_records[0], state['first_record'])
                self.assertEqual(len(runner.arbiter_signal_records),
                                 state['records_len_before'])
                self.assertEqual(len(runner.handled_svcs), state['entries_before'])
                names = [call['name'] for call in runner.handled_svcs]
                self.assertEqual(names, ['CreateAddressArbiter', 'ArbitrateAddress'])
                self.assertIs(runner.handled_svcs[1], state['handled_before'][1])
                self.assertEqual(runner.handled_svcs, state['handled_before'])
                first_observer, = state['first_record']['observers']
                self.assertEqual(len(first_observer['instructions']), 3)
                self.assertEqual(first_observer['native_execution_witness'],
                                 'caller_hook_confirmed')
                # The CPU really returned to the SECOND trap, not to the first.
                self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
                self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R0), captured['handle'])
                self.assertEqual(arbiter_signal_boot.binding_count(runner), 0)
                self.assertEqual((captured['target_reads'], captured['target_writes']),
                                 ([], []))

    def test_two_same_pc_signals_both_commit_with_their_own_chain(self):
        k, _runner, report, _captured = fixture(two_signals=True)
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(report['pc_at_stop'], 0x1002E0)
        first, second = report['address_arbitration']['transactions']
        self.assertEqual((first['trap']['pc'], second['trap']['pc']), (TRAP_PC, TRAP_PC))
        self.assertIsNot(first, second)
        for record, caller in ((first, CALLER_PC), (second, CALLER2_PC)):
            observer, = record['observers']
            self.assertEqual(observer['instructions'][2]['pc'], caller)
            self.assertEqual(observer['native_execution_witness'], 'caller_hook_confirmed')
            self.assertTrue(observer['pop_executed_by_bx_hook'])
            self.assertTrue(observer['bx_executed_by_caller_hook'])
        self.assertEqual([c['name'] for c in report['handled_svcs']],
                         ['CreateAddressArbiter', 'ArbitrateAddress', 'ArbitrateAddress'])
        self.assertEqual(len(handles(k).objects), len(report["object_table"]["objects"]))
        self.assertEqual(scheduler(k).status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertEqual(scheduler(k).current_id, 3)

    # -- gap 3: the frozen observer binding ------------------------------------
    def test_observer_slot_metadata_change_with_synced_cp15_is_terminal(self):
        def change_slot(runner, uc, plan):
            current = plan['current']
            new_base = current.slot_base + 0x200
            current.slot_base = new_base
            uc.cpr_write(15, 0, 13, 0, 3, 0, False, new_base)

        _k, _runner, report, _captured = fixture(register_hook=change_slot)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'],
                         'arbiter_signal_observer_identity_mismatch')
        self.assertEqual(detail['reason'], 'slot_metadata_changed')
        self.assertTrue(detail['transaction_committed'])
        self.assertFalse(detail['guest_continued'])
        record, = report['address_arbitration']['transactions']
        observer, = record['observers']
        self.assertEqual(observer['instructions'], [])
        self.assertEqual(observer['native_execution_witness'], 'identity_failure')
        self.assertEqual(observer['bound_identity']['slot_base'], detail['frozen_slot_base'])

    def test_observer_foreign_kernel_is_terminal(self):
        def swap_kernel(runner, uc, plan):
            runner.kernel = copy.copy(runner.kernel)

        _k, _runner, report, _captured = fixture(register_hook=swap_kernel)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'],
                         'arbiter_signal_observer_identity_mismatch')
        self.assertEqual(detail['reason'], 'kernel_replaced')
        self.assertTrue(detail['transaction_committed'])

    def test_observer_wrong_mode_at_the_caller_pc_is_terminal(self):
        def wrong_mode(runner, uc, pc, size, call, real):
            if call != 3:
                return real(runner, uc, pc, size)
            cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
            uc.reg_write(arm.UC_ARM_REG_CPSR, cpsr & ~0x20)  # ARM at a Thumb PC
            try:
                real(runner, uc, pc, size)
            finally:
                uc.reg_write(arm.UC_ARM_REG_CPSR, cpsr)

        _k, _runner, report, _captured = fixture(observe_hook=wrong_mode)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'],
                         'arbiter_signal_observer_identity_mismatch')
        self.assertEqual(detail['reason'], 'caller_hook_mode_mismatch')
        self.assertEqual((detail['hook_mode'], detail['expected_mode']), ('arm', 'thumb'))
        record, = report['address_arbitration']['transactions']
        observer, = record['observers']
        # POP and BX were still proven by real hooks; the caller is NOT claimed.
        self.assertTrue(observer['pop_executed_by_bx_hook'])
        self.assertFalse(observer['bx_executed_by_caller_hook'])
        self.assertFalse(observer['native_guest_executed_by_thread'])

    def test_observer_non_increasing_hook_counter_is_terminal(self):
        def rewind_counter(runner, uc, pc, size, call, real):
            if call == 2:
                runner.count = 0
            return real(runner, uc, pc, size)

        _k, _runner, report, _captured = fixture(observe_hook=rewind_counter)
        self.assertEqual(report['stop_detail']['reason'], 'hook_counter_not_increasing')
        self.assertEqual(report['stop_category'],
                         'arbiter_signal_observer_identity_mismatch')

    def test_observer_context_lost_is_terminal_not_silent(self):
        def lose_kernel(runner, uc, pc, size, call, real):
            kernel = runner.kernel
            if call == 1:
                runner.kernel = None
            try:
                real(runner, uc, pc, size)
            finally:
                if runner.kernel is None:
                    runner.kernel = kernel

        _k, _runner, report, _captured = fixture(observe_hook=lose_kernel)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'],
                         'arbiter_signal_observer_context_lost')
        self.assertTrue(detail['transaction_committed'])
        self.assertFalse(detail['kernel_present'])
        self.assertFalse(detail['guest_continued'])
        record, = report['address_arbitration']['transactions']
        observer, = record['observers']
        self.assertEqual(observer['native_execution_witness'], 'observer_context_lost')
        self.assertFalse(observer['native_guest_executed_by_thread'])

    def test_cli_rejects_wrong_combination(self):
        code, exh, crs = fixture_files()
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', code), ('exheader', exh), ('crs', crs)):
                (root / name).write_bytes(data)
            base = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out')]
            for extra in ([], ['--kernel', 'minimal-arbiter']):
                stderr = io.StringIO()
                with contextlib.redirect_stdout(io.StringIO()), \
                        contextlib.redirect_stderr(stderr):
                    rc = code_boot.main(base + ['--address-arbitration', 'signal-all-empty']
                                        + extra)
                self.assertEqual(rc, code_boot.EXIT_TOOL_ERROR)
                self.assertIn('--address-arbitration signal-all-empty requires',
                              stderr.getvalue())
            # A valid combination is accepted by the CLI gate and the report
            # carries the new profile with no transaction in this prefix.
            full = ['--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
                    '--fp-context', 'kernel-enabled-vfp',
                    '--threading', 'create-preempt-core0-page8',
                    '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a',
                    '--apt-lock', 'get-lock-attr0', '--mutex-waits', 'apt-unlocked-and-contended',
                    '--address-arbitration', 'signal-all-empty', '--max-instructions', '30']
            with contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(io.StringIO()):
                rc = code_boot.main(base + full)
            self.assertEqual(rc, code_boot.EXIT_EXPECTED_STOP)
            report = json.loads((root / 'out/report.json').read_text())
            self.assertEqual(report['address_arbitration'],
                             {'profile': 'signal-all-empty', 'transactions': []})
            # The old none default is unchanged: SVC 0x22 stays unhandled.
            with contextlib.redirect_stdout(io.StringIO()), \
                    contextlib.redirect_stderr(io.StringIO()):
                rc = code_boot.main(base + ['--kernel', 'minimal-arbiter'])
            self.assertEqual(rc, code_boot.EXIT_EXPECTED_STOP)


if __name__ == '__main__':
    unittest.main()
