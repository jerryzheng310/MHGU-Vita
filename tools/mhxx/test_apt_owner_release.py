"""Real three-thread Kernel/Runner/Unicorn tests for the owner no-waiter ReleaseMutex.

Fixture chain (generated guest bytes, no original game and no mocked result dict):

  1. main thread 1 executes ARM ``svc #0x14`` (ReleaseMutex) while child 3 is the
     single real waiter -> the pre-existing transfer transaction runs, child 3
     becomes the actual APT_U:Lock owner and the current Running thread;
  2. child 3 continues natively: ARM ``bx lr`` -> Thumb caller, which loads the
     DYNAMIC handle, writes the 0x66 sentinel into its own TLS, ``blx`` into an ARM
     wrapper that executes ``svc #0x14`` with an EMPTY waiter list;
  3. the new owner/no-waiter transaction must keep the current owner Running
     (main stays Ready 48, child 2 stays blocked on its SM semaphore), stage
     R0=0 / PC=trap+4, and the guest's own ``bx lr`` returns to the Thumb caller,
     whose native ``str r0,[r4]`` writes the real 0 result over the sentinel.

Everything is host Unicorn and generated guest code: not 3DS hardware, not PSV.
"""
import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import apt_lock_3ds
import apt_owner_release_boot
import apt_release_boot
import code_boot
import kernel_3ds
import thread_boot
from test_apt_contended_runner import ContendedRunnerTests
from test_apt_lock import lock_backing
from test_wait_n_runner import fixture_files
from unicorn import arm_const as arm
from unicorn.unicorn import UcError

KIND = 'mutex_owner_release_no_waiter'
TRAP_PC = 0x1002E0
RETURN_PC = 0x1002E4
THUMB_STORE_PC = 0x1002D0

FIXTURE_WORDS = (
    (0x6C, 0xE59F01CC),   # ldr r0,[pc,#0x1cc] -> 0x240 (dynamic handle)
    (0x70, 0xEF000014),   # main thread 1 ReleaseMutex (real single-waiter transfer)
    (0x284, 0xE28FE039),  # add lr,pc,#0x39 -> 0x2C5 (native BX LR -> Thumb 0x2C4)
    (0x29C, 0xE12FFF1E),  # transfer resumes here: bx lr
    (0x2C4, 0x4B03),      # thumb ldr r3,[pc,#12] -> 0x2D4
    (0x2C6, 0x6818),      # thumb ldr r0,[r3] (DYNAMIC handle from 0x240)
    (0x2C8, 0x2166),      # thumb movs r1,#0x66
    (0x2CA, 0x6021),      # thumb str r1,[r4]  (sentinel 0x66 in own TLS)
    (0x2CC, 0x4B02),      # thumb ldr r3,[pc,#8] -> 0x2D8
    (0x2CE, 0x4798),      # thumb blx r3 -> ARM wrapper (Thumb LR)
    (0x2D0, 0x6020),      # thumb str r0,[r4]  (native 0 result overwrites sentinel)
    (0x2D2, 0xDF7F),      # thumb svc #0x7f (bounded stop after the store)
    (0x2D4, 0x100240),    # literal handle slot
    (0x2D8, 0x1002E0),    # literal ARM wrapper address (bit0 = 0 -> ARM state)
    (0x2E0, 0xEF000014),  # ARM svc #0x14 (owner no-waiter release trap)
    (0x2E4, 0xE12FFF1E),  # ARM bx lr -> Thumb caller 0x2D0
)


def fixture(profile='apt-transfer-and-owner-release', budget=None, before_release=None,
            after_release=None, checkpoint_fault=None, checkpoint_hook=None, register_hook=None):
    captured = {'requests': 0, 'patchers': []}
    base_runner = code_boot.Runner

    class SyntheticRunner(base_runner):
        def __init__(self, layout, code, *args, **kwargs):
            body = bytearray(code)
            for offset, word in FIXTURE_WORDS:
                struct.pack_into('<I', body, offset, word)
            super().__init__(layout, bytes(body), *args, **kwargs)
            self.mutex_release = profile

    old_request = apt_release_boot.request

    def request(runner, uc, pc, raw, mode, size):
        captured['requests'] += 1
        count = captured['requests']
        if count == 2:
            manager = runner.kernel.thread_manager
            owner = manager.threads[3]
            captured['release_handle'] = uc.reg_read(arm.UC_ARM_REG_R0)
            captured['release_trap_pc'] = pc
            captured['trap_architecture'] = apt_owner_release_boot.architecture_snapshot(uc)
            captured['pre_release_tls'] = bytes(uc.mem_read(owner.slot_base, 4))
            captured['held_container'] = owner.held_mutexes
            captured['exclusive_generation'] = manager.exclusive_generation
            captured['exclusive'] = dict(manager.exclusive)
            captured['containers'] = {
                'priorities': manager.priorities, 'nominal_priorities': manager.nominal_priorities,
                'status': manager.status, 'waits': manager.waits,
                'backing_waiters': manager.backing_waiters, 'contexts': manager.contexts,
                'threads': manager.threads, 'exclusive': manager.exclusive,
                'wait_transitions': manager.wait_transitions,
                'release_transactions': runner.release_transactions,
                'held': owner.held_mutexes}
            captured['transfer_record'] = runner.release_transactions[0]
            if before_release is not None:
                before_release(runner, uc)
        outcome = old_request(runner, uc, pc, raw, mode, size)
        if count == 2 and outcome.get('ok') and after_release is not None:
            after_release(runner, uc)
        return outcome

    def checkpoint(stage):
        if checkpoint_hook is not None:
            checkpoint_hook(stage)
        if checkpoint_fault is not None:
            if callable(checkpoint_fault):
                checkpoint_fault(stage)
            elif stage == checkpoint_fault:
                raise RuntimeError('injected ' + stage + ' failure')

    old_register = apt_owner_release_boot._register_observer

    def register(runner, record, plan, uc):
        if register_hook is not None:
            register_hook(runner, uc, plan)
        return old_register(runner, record, plan, uc)

    try:
        with contextlib.ExitStack() as stack:
            stack.enter_context(mock.patch.object(code_boot, 'Runner', SyntheticRunner))
            stack.enter_context(mock.patch.object(apt_release_boot, 'request', side_effect=request))
            if checkpoint_fault is not None or checkpoint_hook is not None:
                stack.enter_context(mock.patch.object(apt_owner_release_boot, '_checkpoint',
                                                      side_effect=checkpoint))
            if register_hook is not None:
                stack.enter_context(mock.patch.object(apt_owner_release_boot, '_register_observer',
                                                      side_effect=register))
            result = ContendedRunnerTests()._contended_fixture(captured, budget=budget)
    finally:
        for patcher in captured['patchers']:
            patcher.stop()
    return (*result, captured)


def owner_state(k):
    manager = k.thread_manager
    assert manager is not None
    return manager, lock_backing(k), manager.threads[3]


class OwnerReleaseRunnerTests(unittest.TestCase):
    def test_transfer_then_owner_no_waiter_release_native_chain(self):
        k, runner, report, captured = fixture()
        assert k.thread_state is not None
        manager, backing, owner = owner_state(k)
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(report['pc_at_stop'], 0x1002D2)
        # Mutex really unlocked; no wake, no new wait, no new handle, no new thread.
        self.assertIsNone(backing.holding_owner)
        self.assertEqual((backing.recursion, backing.priority, backing.waiters), (0, 63, ()))
        self.assertEqual(owner.held_mutexes, set())
        self.assertNotIn(backing, manager.backing_waiters)
        self.assertEqual(sorted(manager.waits), [2])
        self.assertEqual(manager.waits[2].backing.count, 0)
        self.assertEqual(bytes(manager.contexts[2]), captured['old_context'])
        self.assertEqual(bytes(runner.uc.mem_read(manager.threads[2].slot_base, 512)),
                         captured['old_tls'])
        # Scheduler: the actual owner is still the current Running thread; main Ready 48.
        self.assertEqual(manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertEqual((manager.current_id, k.thread_state.thread_id), (3, 3))
        self.assertIs(k.thread_state, owner)
        self.assertEqual((manager.priorities[1], manager.priorities[3]), (48, 47))
        self.assertEqual(manager.nominal_priorities[3], manager.priorities[3])
        self.assertEqual(len(runner.release_transactions), 2)
        transfer, record = runner.release_transactions
        self.assertEqual(record['kind'], KIND)
        self.assertEqual(transfer['history']['kind'], 'mutex_release_transaction')
        self.assertEqual(record['handle'], captured['release_handle'])
        self.assertEqual(record['trap'], {'pc': TRAP_PC, 'raw_hex': '140000ef', 'mode': 'arm',
                                          'size': 4, 'thread_id': 3,
                                          'r0_handle': captured['release_handle'],
                                          'tpidruro': owner.slot_base})
        history = record['history']
        self.assertEqual((history['owner_effective_before'], history['owner_effective_after'],
                          history['mutex_priority_before'], history['mutex_priority_after'],
                          history['recursion_before'], history['recursion_after'],
                          history['guest_refs_before']), (47, 47, 63, 63, 1, 0, 1))
        self.assertEqual((history['wakeups'], history['waiters_woken'], history['threads_created'],
                          history['handles_allocated'], history['guest_memory_written'],
                          history['context_switch']), (0, 0, 0, 0, False, False))
        checks = history['boundary_checks']
        self.assertTrue(all(value for key, value in checks.items() if key != 'stable_components'))
        self.assertTrue(all(checks['stable_components'].values()))
        self.assertTrue(checks['no_context_switch'])
        self.assertTrue(checks['mutex_owner_released'])
        self.assertFalse(record['context_switched'])
        self.assertFalse(record['guest_resumed_at_commit'])
        self.assertEqual(record['selected_thread_id'], 3)
        # Pre-release sentinel was really stored by the guest, release wrote the real 0.
        self.assertEqual(captured['pre_release_tls'], struct.pack('<I', 0x66))
        self.assertEqual(int.from_bytes(runner.uc.mem_read(owner.slot_base, 4), 'little'), 0)
        # Native chain: SVC14 -> ARM bx lr -> real Thumb caller store.
        observer, = record['observers']
        self.assertEqual((observer['thread_id'], observer['expected_initial_pc']),
                         (3, RETURN_PC))
        bx, store = observer['instructions']
        self.assertEqual((bx['pc'], bx['raw_hex'], bx['thread_id']),
                         (RETURN_PC, '1eff2fe1', 3))
        self.assertEqual(bx['before']['gpr']['r0'], 0)
        self.assertEqual(bx['before']['tpidruro'], owner.slot_base)
        self.assertEqual(bx['next_pc'], THUMB_STORE_PC)
        self.assertTrue(bx['next_readback']['gpr']['cpsr'] & 0x20)
        self.assertEqual((store['pc'], store['raw_hex'], store['thread_id']),
                         (THUMB_STORE_PC, '2060', 3))
        self.assertEqual(store['before']['gpr']['r0'], 0)
        # Strong live-object binding, not a numeric tid: real mode/rawsize/PC at
        # both hooks, fresh readbacks, and no object reference inside the JSON.
        self.assertEqual((bx['mode'], bx['size']), ('arm', 4))
        self.assertEqual((bx['next_mode'], bx['next_size']), ('thumb', 2))
        self.assertEqual((store['mode'], store['size']), ('thumb', 2))
        self.assertIs(observer['same_owner_verified'], True)
        self.assertIs(observer['live_tpidruro_matches'], True)
        self.assertIs(observer['native_guest_executed_by_owner'], True)
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertIn('next_readback', bx)
        # The flag is derived from the captured second readback, not from a
        # retired-instruction counter and not from the record merely existing.
        self.assertIs(observer['native_guest_executed_by_owner'],
                      'next_readback' in observer['instructions'][0])
        self.assertIs(observer['instruction_1_owner_verified'], True)
        self.assertIs(observer['instruction_2_owner_verified'], True)
        self.assertIn('strong live owner ThreadState', observer['binding'])
        self.assertEqual(apt_owner_release_boot.binding_count(runner), 0)
        # CPU return was exactly R0=0 / PC=trap+4 over a fresh full snapshot.
        restored = dict(history['owner_live_trap'])
        expected = dict(history['expected_cpu_after_return'])
        staged = {key: (dict(value) if isinstance(value, dict) else value)
                  for key, value in restored.items()}
        staged['gpr'] = dict(restored['gpr'])
        staged['gpr']['r0'], staged['gpr']['pc'] = 0, RETURN_PC
        self.assertEqual(expected, staged)
        self.assertEqual(history['expected_cpu_after_return']['gpr']['cpsr'], 16)
        self.assertEqual(expected['gpr']['r0'], 0)
        self.assertEqual(expected['gpr']['pc'], RETURN_PC)
        self.assertEqual(expected['gpr']['cpsr'], restored['gpr']['cpsr'])
        self.assertEqual(expected['spsr'], restored['spsr'])
        self.assertEqual(expected['tpidruro'], restored['tpidruro'])
        self.assertEqual(expected['tpidrurw'], restored['tpidrurw'])
        json.dumps(report)

    def test_budget_truncated_first_return_hook_claims_no_execution(self):
        # Real Runner + Unicorn instruction budget: the run stops right after the
        # FIRST return hook (0x1002E4) and before the ARM `bx lr` retires, so no
        # second same-owner hook exists. The metadata must stay not_witnessed --
        # the first trap-side hook is not evidence that the guest executed.
        k, runner, report, _captured = fixture(budget=71)
        assert k.thread_state is not None
        manager, backing, owner = owner_state(k)
        self.assertEqual(report['stop_category'], 'stopped_budget')
        self.assertEqual(report['instruction_count'], 71)
        # The engine stopped ON the Thumb caller's store (0x1002D0): no hook was
        # delivered for it, so the host holds no second readback at all.
        self.assertEqual(report['pc_at_stop'], THUMB_STORE_PC)
        self.assertEqual(len(runner.release_transactions), 2)
        record = runner.release_transactions[-1]
        self.assertEqual(record['kind'], KIND)
        self.assertIs(record['result_staged'], True)
        observer, = record['observers']
        first, = observer['instructions']
        self.assertEqual((first['pc'], first['raw_hex'], first['mode'], first['size']), 
                         (RETURN_PC, '1eff2fe1', 'arm', 4))
        self.assertEqual(first['before']['gpr']['pc'], RETURN_PC)
        self.assertEqual(first['before']['gpr']['r0'], 0)
        self.assertEqual(first['tpidruro'], owner.slot_base)
        self.assertNotIn('next_readback', first)
        self.assertNotIn('next_pc', first)
        self.assertIs(first['owner_verified'], True)
        self.assertIs(observer['instruction_1_owner_verified'], True)
        self.assertNotIn('instruction_2_owner_verified', observer)
        self.assertIs(observer['native_guest_executed_by_owner'], False)
        self.assertEqual(observer['native_execution_witness'], 'not_witnessed')
        self.assertIs(observer['native_guest_executed_by_owner'],
                      'next_readback' in observer['instructions'][0])
        # No second hook exists, so no readback proves the `bx lr` retired. The
        # engine stopped on the Thumb store before delivering its hook, and the
        # Thumb caller's store never ran (sentinel untouched): the host claims
        # neither the retirement nor guest consumption of the staged value.
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), THUMB_STORE_PC)
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R0), 0)
        self.assertEqual(int.from_bytes(runner.uc.mem_read(owner.slot_base, 4), 'little'), 0x66)
        # Honest bookkeeping: the strong binding stays OPEN (not closed as done).
        self.assertEqual(apt_owner_release_boot.binding_count(runner), 1)
        # The lock itself is really released and the owner is still Running.
        self.assertIsNone(backing.holding_owner)
        self.assertEqual((backing.recursion, backing.priority, backing.waiters), (0, 63, ()))
        self.assertEqual(manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertEqual((manager.current_id, k.thread_state.thread_id), (3, 3))
        json.dumps(report)

    def test_budget_truncated_after_second_hook_claims_execution(self):
        # Exactly one more instruction of budget: the second real same-owner hook
        # fires at the Thumb caller and the metadata flips, which is the ONLY new
        # evidence -- the run is still budget-stopped, not a boot or menu stop.
        k, runner, report, _captured = fixture(budget=72)
        assert k.thread_state is not None
        _manager, _backing, owner = owner_state(k)
        self.assertEqual(report['stop_category'], 'stopped_budget')
        self.assertEqual(report['instruction_count'], 72)
        self.assertEqual(report['pc_at_stop'], THUMB_STORE_PC + 2)
        record = runner.release_transactions[-1]
        observer, = record['observers']
        bx, store = observer['instructions']
        self.assertIn('next_readback', bx)
        self.assertEqual((bx['next_pc'], bx['next_mode'], bx['next_size']),
                         (THUMB_STORE_PC, 'thumb', 2))
        self.assertEqual((store['pc'], store['raw_hex'], store['mode'], store['size']),
                         (THUMB_STORE_PC, '2060', 'thumb', 2))
        self.assertIs(observer['instruction_2_owner_verified'], True)
        self.assertIs(observer['native_guest_executed_by_owner'], True)
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertIs(observer['native_guest_executed_by_owner'],
                      'next_readback' in observer['instructions'][0])
        # The guest's own `str r0,[r4]` retired, so the sentinel now holds the real
        # staged 0 -- guest consumption is claimed only here, with this evidence.
        self.assertEqual(int.from_bytes(runner.uc.mem_read(owner.slot_base, 4), 'little'), 0)
        self.assertEqual(apt_owner_release_boot.binding_count(runner), 0)
        json.dumps(report)

    def test_old_profile_refuses_the_owner_release_subset(self):
        k, runner, report, captured = fixture(profile='apt-single-waiter')
        assert k.thread_state is not None
        manager, backing, owner = owner_state(k)
        self.assertEqual(report['stop_category'], 'release_request_refused')
        self.assertEqual(report['stop_detail']['reason'], 'invalid_release_plan')
        self.assertEqual(report['stop_detail']['pc'], TRAP_PC)
        self.assertEqual(len(runner.release_transactions), 1)
        # After the transfer the graph is exactly the transfer commit and nothing moved.
        self.assertIs(backing.holding_owner, owner)
        self.assertEqual((backing.recursion, backing.priority, backing.waiters), (1, 63, ()))
        self.assertIn(backing, owner.held_mutexes)
        self.assertEqual(manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertEqual((manager.current_id, k.thread_state.thread_id), (3, 3))
        self.assertEqual((manager.priorities[1], manager.priorities[3]), (48, 47))
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R0), captured['release_handle'])
        self.assertEqual(int.from_bytes(runner.uc.mem_read(owner.slot_base, 4), 'little'), 0x66)

    def test_default_profile_leaves_svc14_unhandled(self):
        k, runner, report, _ = fixture(profile='none')
        manager, backing, _owner = owner_state(k)
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(report['pc_at_stop'], 0x100070)
        self.assertEqual(manager.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
        self.assertIs(backing.holding_owner, manager.primary)
        self.assertEqual(runner.release_transactions, [])

    def test_refusal_matrix(self):
        cases = ('wrongref', 'closedref', 'foreignref', 'rec0', 'rec2', 'has_waiter',
                 'backing_waiters', 'multipleheld', 'owner_pending', 'higher_ready',
                 'equal_ready', 'second_ready', 'unknown_status', 'malformed')

        def mutate(runner, uc, variant):
            assert captured_ref is not None
            manager, backing, owner = owner_state(runner.kernel)
            if variant == 'wrongref':
                uc.reg_write(arm.UC_ARM_REG_R0, 0)
            elif variant == 'closedref':
                captured_ref.closed = True
            elif variant == 'foreignref':
                captured_ref.owner_pid = 0xDEAD
            elif variant == 'rec0':
                backing.recursion = 0
            elif variant == 'rec2':
                backing.recursion = 2
            elif variant == 'has_waiter':
                backing.waiters = (manager.primary,)
            elif variant == 'backing_waiters':
                manager.backing_waiters[backing] = {2: manager.waits[2]}
            elif variant == 'multipleheld':
                owner.held_mutexes.add(apt_lock_3ds.ServiceMutexBacking())
            elif variant == 'owner_pending':
                owner.pending_mutexes.add(backing)
            elif variant == 'higher_ready':
                manager.priorities[1] = 40
            elif variant == 'equal_ready':
                manager.priorities[1] = 47
            elif variant == 'second_ready':
                manager.status[2] = 'Ready'
            elif variant == 'unknown_status':
                manager.status[2] = 'Parked'
            elif variant == 'malformed':
                manager.priorities[2] = 'not-a-priority'

        for variant in cases:
            with self.subTest(variant=variant):
                captured_ref = None
                state = {}

                def grab(runner, uc, v=variant, store=state):
                    nonlocal captured_ref
                    _, backing, owner = owner_state(runner.kernel)
                    captured_ref = next(obj for obj in runner.kernel.handles.objects.values()
                                        if isinstance(obj, apt_lock_3ds.ServiceMutexRef)
                                        and not obj.closed)
                    mutate(runner, uc, v)
                    store['backing'] = backing
                    store['owner'] = owner

                k, runner, report, _captured = fixture(before_release=grab)
                assert k.thread_state is not None
                manager, backing, owner = owner_state(k)
                self.assertEqual(report['stop_category'], 'release_request_refused', variant)
                self.assertEqual(report['stop_detail']['reason'], 'invalid_release_plan')
                self.assertIsNotNone(report['stop_detail']['owner_release_reason'])
                self.assertEqual(len(runner.release_transactions), 1)
                self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
                self.assertEqual((manager.current_id, k.thread_state.thread_id), (3, 3))
                self.assertIs(state['owner'], owner)
                self.assertIs(state['backing'], backing)

    def test_stale_plan_after_accepted_request_is_refused_before_any_write(self):
        def stale(runner, uc):
            owner_state(runner.kernel)[1].recursion = 2

        k, runner, report, captured = fixture(after_release=stale)
        assert k.thread_state is not None
        manager, backing, owner = owner_state(k)
        self.assertEqual(report['stop_category'], 'stale_plan')
        self.assertIs(report['stop_detail']['transaction_committed'], False)
        self.assertEqual(len(runner.release_transactions), 1)
        self.assertEqual(backing.recursion, 2)  # only the injected mutation
        self.assertIs(backing.holding_owner, owner)
        self.assertEqual((manager.current_id, k.thread_state.thread_id), (3, 3))
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R0), captured['release_handle'])

    def test_fault_rollback_matrix(self):
        for stage, reported, cpu_touched in (('model_clear_holding_owner', 'model', False),
                                             ('cpu_return_write', 'cpu_return', True),
                                             ('cpu_readback', 'cpu_return', True),
                                             ('post_observe', 'post_observe', True),
                                             ('record', 'record', True)):
            with self.subTest(stage=stage):
                k, runner, report, captured = fixture(checkpoint_fault=stage)
                manager, backing, owner = owner_state(k)
                detail = report['stop_detail']
                self.assertEqual(report['stop_category'], 'owner_release_transaction_rolled_back')
                self.assertIs(detail['restoration_confirmed'], True)
                self.assertIs(detail['transaction_committed'], False)
                self.assertIs(detail['terminal'], True)
                self.assertEqual(detail['stage'], reported)
                self.assertEqual(detail['context_restore_attempted'], cpu_touched)
                # Original owner object, held container identity and mutex values restored.
                self.assertIs(captured['held_container'], owner.held_mutexes)
                self.assertEqual(owner.held_mutexes, {backing})
                self.assertIs(backing.holding_owner, owner)
                self.assertEqual((backing.recursion, backing.priority, backing.waiters), (1, 63, ()))
                self.assertEqual(backing.guest_refs, 1)
                self.assertEqual(manager.priorities[3], 47)
                self.assertEqual(manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
                self.assertEqual(sorted(manager.waits), [2])
                self.assertEqual(len(runner.release_transactions), 1)
                self.assertEqual(apt_owner_release_boot.architecture_snapshot(runner.uc),
                                 captured['trap_architecture'])
                if cpu_touched:
                    # Conservative exclusive-monitor distrust is the ONLY allowed delta
                    # after an opaque context restore; clear is never claimed.
                    self.assertGreater(manager.exclusive_generation,
                                       captured['exclusive_generation'])
                    self.assertFalse(manager.exclusive['trusted'])
                    self.assertFalse(manager.exclusive['backend_monitor_clear_verified'])
                else:
                    self.assertEqual(manager.exclusive, captured['exclusive'])

    def test_evidence_capacity_rolls_back_instead_of_publishing(self):
        def fill(runner, uc):
            runner.release_transactions.extend([{'pre_existing': True}] * 7)

        k, runner, report, captured = fixture(before_release=fill)
        _, backing, owner = owner_state(k)
        self.assertEqual(report['stop_category'], 'owner_release_transaction_rolled_back')
        self.assertIs(report['stop_detail']['transaction_committed'], False)
        self.assertEqual(len(runner.release_transactions), 8)
        self.assertIn('owner release evidence capacity exceeded', report['stop_detail']['error'])
        self.assertIs(backing.holding_owner, owner)
        self.assertEqual((backing.recursion, backing.priority), (1, 63))
        self.assertEqual(apt_owner_release_boot.architecture_snapshot(runner.uc),
                         captured['trap_architecture'])

    def test_unconfirmable_rollback_is_terminal_unknown(self):
        patchers = []

        def fail_restore(runner, uc):
            patcher = mock.patch.object(uc, 'context_restore', side_effect=UcError(7))
            patcher.start()
            patchers.append(patcher)

        try:
            k, runner, report, _captured = fixture(checkpoint_fault='post_observe',
                                                   after_release=fail_restore)
        finally:
            for patcher in patchers:
                patcher.stop()
        manager, backing, owner = owner_state(k)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'], 'owner_release_transaction_rollback_failed')
        self.assertIs(detail['transaction_committed'], None)
        self.assertIs(detail['restoration_confirmed'], False)
        self.assertIs(detail['terminal'], True)
        self.assertIs(detail['model_restored'], True)
        self.assertIs(detail['cpu_restored'], False)
        # No fake Result and no guest resume: the CPU is still at the staged return.
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R0), 0)
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), RETURN_PC)
        self.assertEqual(len(runner.release_transactions), 1)
        self.assertIs(backing.holding_owner, owner)
        self.assertEqual((backing.recursion, backing.priority), (1, 63))
        self.assertEqual(manager.current_id, 3)

    def test_cp15_restore_failure_is_unconfirmed(self):
        patchers = []

        def fail_cpr(runner, uc):
            patcher = mock.patch.object(uc, 'cpr_write', side_effect=UcError(7))
            patcher.start()
            patchers.append(patcher)

        try:
            _k, _runner, report, _captured = fixture(checkpoint_fault='cpu_readback',
                                                     after_release=fail_cpr)
        finally:
            for patcher in patchers:
                patcher.stop()
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'], 'owner_release_transaction_rollback_failed')
        self.assertIs(detail['transaction_committed'], None)
        self.assertIs(detail['restoration_confirmed'], False)
        self.assertIs(detail['model_restored'], True)
        self.assertIs(detail['cpu_restored'], False)

    def test_source_owned_context_only(self):
        _k, runner, _report, _captured = fixture()
        pending = {'kind': KIND, 'plan': {}, 'uc': runner.uc, 'pc': TRAP_PC}
        foreign = apt_owner_release_boot.apply_transition(runner, object(), pending)
        self.assertFalse(foreign['ok'])
        self.assertEqual(foreign['reason'], 'invalid_owner_release_plan')
        missing = apt_owner_release_boot.apply_transition(runner, runner.uc, {'kind': KIND})
        self.assertFalse(missing['ok'])
        self.assertIs(missing['transaction_committed'], False)
        # The pending receipt carries no caller-supplied CPU context at all.
        code = apt_owner_release_boot.apply_transition.__code__
        self.assertEqual((code.co_argcount, code.co_varnames[:3]), (3, ('runner', 'uc', 'pending')))

    def test_budget_is_shared_and_not_reset(self):
        k, runner, report, _captured = fixture(budget=62)
        manager, backing, owner = owner_state(k)
        self.assertEqual(report['instruction_count'], 62)
        self.assertEqual(report['budget'], 62)
        self.assertEqual(report['stop_category'], 'stopped_budget')
        self.assertEqual(manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertIs(backing.holding_owner, owner)
        self.assertEqual(len(runner.release_transactions), 1)
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), 0x10029C)

    def test_source_order_matches_mutex_release(self):
        stages = []
        k, runner, report, _captured = fixture(checkpoint_hook=stages.append)
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(stages, [
            'model_clear_recursion', 'model_release_owner_hold', 'model_priority_unchanged',
            'model_clear_holding_owner', 'model_empty_wakeup_noop',
            'cpu_return_write', 'cpu_readback', 'post_observe', 'record',
            'post_record_linearization'])
        record = runner.release_transactions[-1]
        self.assertEqual(record['history']['source_order'][0],
                         'decrement lock_count to 0 (recursion 1 -> 0)')
        self.assertEqual(record['history']['source_order'][1],
                         'erase the held mutex shared reference')
        self.assertTrue(record['history']['source_order'][2].startswith(
            'UpdatePriority effect: effective priority stays nominal'))
        self.assertEqual(record['history']['source_order'][3], 'clear the holding thread')
        self.assertIn('zero candidates', record['history']['source_order'][4])
        self.assertIn('no context switch', record['history']['source_order'][5])
        self.assertEqual(record['history']['wakeup_iterations'], 0)
        manager, backing, owner = owner_state(k)
        self.assertIsNone(backing.holding_owner)
        self.assertEqual((backing.recursion, backing.priority), (0, 63))
        self.assertEqual(manager.priorities[3], 47)
        self.assertIs(k.thread_state, owner)
        self.assertEqual(record['history']['linearization'], {
            'post_record_boundary_verified': True,
            'post_record_cpu_verified': True,
            'container_identities_verified': True,
            'record_appended_before_verification_withdrawable': True})

    def test_model_stage_cpu_damage_is_really_restored(self):
        state = {}

        def capture_uc(runner, uc):
            state['uc'] = uc

        def damage(stage):
            if stage == 'model_clear_recursion':
                uc = state['uc']
                uc.reg_write(arm.UC_ARM_REG_R6, 0x0BADF00D)
                uc.reg_write(arm.UC_ARM_REG_SPSR, 0x12345678)
                uc.cpr_write(15, 0, 13, 0, 3, 0, False, 0xBADC0DE)
                uc.cpr_write(15, 0, 1, 0, 2, 0, False, 0xBADC0DE)
                raise RuntimeError('injected model-stage CPU damage')

        k, runner, report, captured = fixture(after_release=capture_uc, checkpoint_fault=damage)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'], 'owner_release_transaction_rolled_back')
        self.assertIs(detail['transaction_committed'], False)
        self.assertIs(detail['restoration_confirmed'], True)
        self.assertIs(detail['model_restored'], True)
        self.assertIs(detail['records_restored'], True)
        self.assertIs(detail['containers_restored'], True)
        self.assertIs(detail['cpu_restored'], True)
        self.assertIs(detail['recovery_confirmed'], True)
        self.assertIs(detail['context_restore_attempted'], True)
        self.assertIn(detail['cpu_state'], ('verified_restored', 'verified_unchanged'))
        self.assertEqual(apt_owner_release_boot.architecture_snapshot(runner.uc),
                         captured['trap_architecture'])
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R6),
                         captured['trap_architecture']['gpr']['r6'])
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_SPSR),
                         captured['trap_architecture']['spsr'])
        self.assertEqual(runner.uc.cpr_read(15, 0, 13, 0, 3, 0, False),
                         captured['trap_architecture']['tpidruro'])
        self.assertEqual(runner.uc.cpr_read(15, 0, 1, 0, 2, 0, False),
                         captured['trap_architecture']['cpacr'])
        manager, backing, owner = owner_state(k)
        self.assertIs(backing.holding_owner, owner)
        self.assertEqual((backing.recursion, backing.priority), (1, 63))
        self.assertIs(captured['held_container'], owner.held_mutexes)
        self.assertEqual(owner.held_mutexes, {backing})
        self.assertIs(runner.release_transactions, captured['containers']['release_transactions'])
        self.assertEqual(len(runner.release_transactions), 1)
        self.assertGreater(manager.exclusive_generation, captured['exclusive_generation'])
        self.assertFalse(manager.exclusive['trusted'])
        self.assertFalse(manager.exclusive['backend_monitor_clear_verified'])

    def test_cpu_snapshot_unavailable_makes_rollback_unknown(self):
        state = {'faulted': False}
        real = apt_owner_release_boot.architecture_snapshot

        def flaky(uc):
            if state['faulted']:
                raise RuntimeError('injected CPU snapshot unavailable')
            return real(uc)

        def damage(stage):
            if stage == 'model_clear_recursion':
                state['faulted'] = True
                raise RuntimeError('injected model fault')

        with mock.patch.object(apt_owner_release_boot, 'architecture_snapshot', side_effect=flaky):
            k, runner, report, _captured = fixture(checkpoint_fault=damage)
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'], 'owner_release_transaction_rollback_failed')
        self.assertIs(detail['transaction_committed'], None)
        self.assertIs(detail['restoration_confirmed'], False)
        self.assertIs(detail['terminal'], True)
        self.assertIs(detail['model_restored'], True)
        self.assertIs(detail['records_restored'], True)
        self.assertIs(detail['cpu_restored'], False)
        self.assertEqual(detail['cpu_state'], 'snapshot_unavailable')
        self.assertIs(detail['recovery_confirmed'], False)
        self.assertIsNotNone(detail['recovery_error'])
        self.assertEqual(len(runner.release_transactions), 1)
        manager, backing, owner = owner_state(k)
        self.assertIs(backing.holding_owner, owner)
        self.assertEqual((backing.recursion, backing.priority), (1, 63))
        self.assertEqual(manager.current_id, 3)
        self.assertIs(k.thread_state, owner)

    def test_silent_record_corruption_never_commits(self):
        variants = ('recursion', 'current', 'manager_dict', 'container_replaced',
                    'recordlist_replaced', 'cpu_r6')

        def make(variant, live):
            def corrupt(stage):
                if stage != 'record':
                    return
                manager = live['runner'].kernel.thread_manager
                if variant == 'recursion':
                    live['backing'].recursion = 2
                elif variant == 'current':
                    manager.current_id = 1
                elif variant == 'manager_dict':
                    manager.priorities[3] = 1
                elif variant == 'container_replaced':
                    manager.priorities = dict(manager.priorities)
                elif variant == 'recordlist_replaced':
                    live['runner'].release_transactions = list(live['runner'].release_transactions)
                elif variant == 'cpu_r6':
                    live['uc'].reg_write(arm.UC_ARM_REG_R6, 0xBAD)
            return corrupt

        for variant in variants:
            with self.subTest(variant=variant):
                live = {}

                def capture(runner, uc, store=live):
                    store['runner'] = runner
                    store['uc'] = uc
                    store['backing'] = lock_backing(runner.kernel)

                k, runner, report, captured = fixture(after_release=capture,
                                                      checkpoint_hook=make(variant, live))
                detail = report['stop_detail']
                self.assertEqual(report['stop_category'],
                                 'owner_release_transaction_rolled_back', variant)
                self.assertIs(detail['transaction_committed'], False)
                self.assertIs(detail['restoration_confirmed'], True)
                self.assertIs(detail['records_restored'], True)
                self.assertIs(detail['recovery_confirmed'], True)
                self.assertEqual(len(runner.release_transactions), 1)
                self.assertIs(runner.release_transactions,
                              captured['containers']['release_transactions'])
                self.assertIs(runner.release_transactions[0], captured['transfer_record'])
                self.assertEqual(apt_owner_release_boot.binding_count(runner), 0)
                manager, backing, owner = owner_state(k)
                self.assertIs(manager.priorities, captured['containers']['priorities'])
                self.assertIs(manager.status, captured['containers']['status'])
                self.assertIs(manager.waits, captured['containers']['waits'])
                self.assertIs(manager.backing_waiters, captured['containers']['backing_waiters'])
                self.assertIs(manager.contexts, captured['containers']['contexts'])
                self.assertIs(manager.wait_transitions,
                              captured['containers']['wait_transitions'])
                self.assertEqual(manager.priorities[3], 47)
                self.assertEqual(manager.current_id, 3)
                self.assertEqual(backing.recursion, 1)
                self.assertIs(backing.holding_owner, owner)
                self.assertEqual(apt_owner_release_boot.architecture_snapshot(runner.uc),
                                 captured['trap_architecture'])

    def test_post_append_fault_withdraws_record(self):
        k, runner, report, captured = fixture(checkpoint_fault='post_record_linearization')
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'], 'owner_release_transaction_rolled_back')
        self.assertEqual(detail['stage'], 'linearization')
        self.assertIs(detail['transaction_committed'], False)
        self.assertIs(detail['restoration_confirmed'], True)
        self.assertEqual(len(runner.release_transactions), 1)
        self.assertIs(runner.release_transactions, captured['containers']['release_transactions'])
        self.assertIs(runner.release_transactions[0], captured['transfer_record'])
        self.assertEqual(apt_owner_release_boot.binding_count(runner), 0)
        _, backing, owner = owner_state(k)
        self.assertIs(backing.holding_owner, owner)
        self.assertEqual(len([item for item in runner.release_transactions
                              if item.get('kind') == KIND]), 0)

    def test_observer_identity_mismatch_is_terminal_after_commit(self):
        def run_variant(variant):
            def mutate(runner, uc, plan):
                manager = runner.kernel.thread_manager
                owner = plan['owner']
                if variant == 'same_id_replaced':
                    manager.threads[owner.thread_id] = kernel_3ds.ThreadState(
                        owner.slot_base, owner.thread_id, owner.slot_index)
                elif variant == 'other_legal_owner':
                    manager.current_id = manager.primary.thread_id
                    runner.kernel.thread_state = manager.primary
                    manager.status[manager.primary.thread_id] = 'Running'
                    manager.status[owner.thread_id] = 'Ready'
                elif variant == 'tpidruro':
                    uc.cpr_write(15, 0, 13, 0, 3, 0, False, 0x0BAD0000)
            return fixture(register_hook=mutate)

        for variant in ('same_id_replaced', 'other_legal_owner', 'tpidruro'):
            with self.subTest(variant=variant):
                _k, runner, report, captured = run_variant(variant)
                detail = report['stop_detail']
                self.assertEqual(report['stop_category'],
                                 'owner_release_observer_identity_mismatch', variant)
                self.assertIs(detail['transaction_committed'], True)
                self.assertIs(detail['terminal'], True)
                self.assertIs(detail['guest_continued'], False)
                self.assertEqual(detail['native_hooks_observed'], 0)
                record = runner.release_transactions[-1]
                self.assertEqual(record['kind'], KIND)
                observer = record['observers'][0]
                self.assertEqual(observer['instructions'], [])
                self.assertIs(observer['same_owner_verified'], False)
                self.assertIs(observer['native_guest_executed_by_owner'], False)
                self.assertIn(observer['identity_failure'],
                              ('owner_not_current_or_replaced', 'live_tpidruro_mismatch'))
                # No native guest instruction of this chain ran: sentinel still 0x66.
                self.assertEqual(int.from_bytes(runner.uc.mem_read(
                    captured['trap_architecture']['tpidruro'], 4), 'little'), 0x66)
                self.assertNotEqual(detail['reason'], 'next_hook_pc_mismatch')

    def test_containers_and_record_list_restored_in_place(self):
        k, runner, report, captured = fixture(checkpoint_fault='model_clear_holding_owner')
        manager, backing, owner = owner_state(k)
        self.assertIs(detail := report['stop_detail'], report['stop_detail'])
        self.assertIs(detail['containers_restored'], True)
        for name, container in captured['containers'].items():
            if name == 'held':
                self.assertIs(owner.held_mutexes, container)
            elif name == 'release_transactions':
                self.assertIs(runner.release_transactions, container)
            else:
                self.assertIs(getattr(manager, name), container)
        self.assertIs(captured['transfer_record'], runner.release_transactions[0])
        self.assertIs(backing.waiters, ())

    def test_cli_new_profile_dependencies_and_record(self):
        code, exh, crs = fixture_files()
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', code), ('exheader', exh), ('crs', crs)):
                (root / name).write_bytes(data)
            args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out'),
                    '--mutex-release', 'apt-transfer-and-owner-release']
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                rc = code_boot.main(args)
            self.assertEqual(rc, code_boot.EXIT_TOOL_ERROR)
            self.assertIn('--mutex-release requires', stderr.getvalue())
            full = ['--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
                    '--fp-context', 'kernel-enabled-vfp', '--threading', 'create-preempt-core0-page8',
                    '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a',
                    '--apt-lock', 'get-lock-attr0', '--mutex-waits', 'apt-unlocked-and-contended',
                    '--max-instructions', '30']
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                rc = code_boot.main(args + full)
            self.assertEqual(rc, code_boot.EXIT_EXPECTED_STOP)
            report = json.loads((root / 'out/report.json').read_text())
            self.assertEqual(report['mutex_release']['profile'], 'apt-transfer-and-owner-release')
            self.assertEqual(report['mutex_release']['transactions'], [])


class OwnerReleaseCommitStatusTests(unittest.TestCase):
    """Pure metadata mapping only; no Runner executes in this class."""

    def test_explicit_status_is_preserved(self):
        for value in (True, False, None):
            outcome = {'ok': False, 'reason': 'owner_release_transaction_rolled_back',
                       'transaction_committed': value}
            self.assertIs(thread_boot.release_commit_status(outcome), value)


if __name__ == '__main__':
    unittest.main()
