"""Real zero-ready WaitN block transaction on the accepted three-thread fixture.

Chain: main thread 1 runs the real single-waiter ReleaseMutex transfer (the staged
SVC14 return context becomes the sealed Ready-main binding), child 3 becomes the
current Running thread and releases the mutex to no waiter, child 2 stays blocked on
its SM semaphore.  The test then drives child 3 to a real ARM SVC 0x25 boundary,
requests the deferred block, applies it outside emu_start, lets main resume at its
own SVC14 return (ARM BX -> caller -> sentinel store into main's TLS) and checks that
the child's WaitN trap never completed.  Host Unicorn only; no original game.
"""
from __future__ import annotations

import json
import struct
import unittest
from typing import Any, cast
from unittest import mock

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc

import clear_event_3ds
import kernel_3ds
import ready_context_binding
import thread_boot
import wait_n_block_3ds
import wait_n_block_boot
import wait_n_runner
from test_wait_n_block import SENTINEL, TRAP_PC
from test_wait_n_block import fixture as block_fixture

BINDING_PC = 0x100074
RETURN_BRANCH_PC = 0x10006C
CALLER_PC = 0x100078
STORE_PC = 0x10007C
STOP_PC = 0x100080
LITERAL_PC = 0x100094
MAIN_SENTINEL = 0x66


def prepare_resume_code(k, runner):
    """Patch main's own SVC14-return path: BX LR -> caller -> native STR r0,[r5]."""
    uc = runner.uc
    main = k.thread_manager.primary
    words = ((0x100070, 0xE1A00000),        # mov r0,r0 (the SVC14 already ran)
             (BINDING_PC, 0xE12FFF1E),      # bx lr
             (RETURN_BRANCH_PC, 0xEA000001),  # b 0x100078 (pc is 0x100074)
             (CALLER_PC, 0xE59F5014),         # ldr r5, [pc, #0x14] -> 0x100094
             (STORE_PC, 0xE5850000),          # str r0, [r5]   (main TLS word 0)
             (STOP_PC, 0xEF00007F),           # svc #0x7f (never executed here)
             (LITERAL_PC, main.slot_base))
    for address, word in words:
        uc.mem_write(address, struct.pack('<I', word))
    uc.mem_write(main.slot_base, struct.pack('<I', MAIN_SENTINEL))
    uc.ctl_remove_cache(0x100060, 0x1000A0)  # these words were executed before the transfer


def fixture():
    k, runner, refs, events, _report = block_fixture()
    uc = runner.uc
    assert runner.stopped
    runner.stopped = False
    prepare_resume_code(k, runner)
    return k, runner, refs, events, uc


def state(k, runner):
    m = k.thread_manager
    uc = runner.uc
    assert m is not None
    store = ready_context_binding._debug_store(m)
    return {
        'architecture': wait_n_block_boot.architecture_snapshot(uc),
        'status': dict(m.status), 'priorities': dict(m.priorities),
        'current': m.current_id, 'kernel_thread': k.thread_state.thread_id,
        'contexts': {tid: (id(ctx), bytes(ctx)) for tid, ctx in m.contexts.items()},
        'waits': {tid: id(wait) for tid, wait in m.waits.items()},
        'memberships': {f'{id(b)}:{tid}': threading_member(wait, b)
                        for b, waiters in m.backing_waiters.items()
                        for tid, wait in waiters.items()},
        'binding': None if store is None else (
            id(store), {tid: (id(binding), binding.epoch) for tid, binding in store.bindings.items()},
            dict(store.epochs), store.generation),
        'retentions': [event_retention(b) for b in (b for b in m.waits.get(3).backings
                                                   if m.waits.get(3) is not None)] if 3 in m.waits else [],
        'records': len(getattr(runner, 'wait_n_block_transactions', ())),
        'watch_owner': runner.watch_scope.owner_thread_id,
        'watch_active': len(runner.watch_scope.active),
        'call_candidates': list(runner.call_candidates),
        'events': [b.signaled for b in (m.waits[3].backings if 3 in m.waits else [])],
        'handles': (k.handles.open_count, k.handles.created, k.handles.closed),
        'clock': (k.clock_state.total_calls if k.clock_state is not None else None),
        'exclusive': (m.exclusive_generation, dict(m.exclusive)),
        'transitions': len(m.wait_transitions),
        'memory': bytes(uc.mem_read(TRAP_PC, 4)) + bytes(uc.mem_read(
            uc.reg_read(arm.UC_ARM_REG_SP), 4)),
    }


def threading_member(wait, backing):
    return wait.member_index(backing) if hasattr(wait, 'member_index') else (
        0 if getattr(wait, 'backing', None) is backing else None)


def event_retention(backing):
    import event_wait_retention
    return event_wait_retention.count(backing)


class _RestoreChecks(unittest.TestCase):
    def assert_restored(self, k, runner, before):
        now = state(k, runner)
        self.assertEqual(now['architecture'], before['architecture'])
        for key in now:
            if key in ('exclusive', 'architecture'):
                continue
            self.assertEqual(now[key], before[key], key)
        generation, guard = now['exclusive']
        old_generation, old_guard = before['exclusive']
        self.assertIn(generation, (old_generation, old_generation + 1))
        self.assertFalse(guard['trusted'])
        manager = k.thread_manager
        assert manager is not None
        self.assertIn(guard['thread_id'], (old_guard['thread_id'], manager.primary.thread_id))
        if generation == old_generation + 1:
            self.assertIn('restore attempted', guard['reason'])


class WaitNBlockTransactionTests(_RestoreChecks):
    def test_real_block_restores_main_and_child_stays_incomplete(self):
        k, runner, _refs, events, uc = fixture()
        m = k.thread_manager
        assert m is not None
        binding = ready_context_binding.lookup(k, uc, m, m.primary)['binding']
        binding_record = binding.as_record()
        before = state(k, runner)
        requested = wait_n_block_boot.request(runner, uc, TRAP_PC, bytes.fromhex('250000ef'), 'arm', 4)
        self.assertTrue(requested['ok'], requested)
        self.assertEqual(state(k, runner), before)  # request is read-only
        result = wait_n_block_boot.apply_transition(runner, uc)
        self.assertTrue(result['ok'], result)
        self.assertFalse(result['guest_resumed'])
        record = result['record']
        json.dumps(record)
        self.assertIs(cast(Any, runner).wait_n_block_transactions[-1], record)
        # The one plural wait state is published once per real backing.
        group = m.waits[3]
        self.assertIsInstance(group, wait_n_block_3ds.GroupEventWaitState)
        self.assertTrue(group.published)
        self.assertEqual(group.backings, tuple(events))
        for index, backing in enumerate(events):
            self.assertIs(m.backing_waiters[backing][3], group)
            self.assertEqual(group.member_index(backing), index)
            self.assertEqual(record['members'][index]['member_index'], index)
        self.assertFalse(hasattr(group, 'backing'))
        self.assertEqual(group.as_record()['published_to_manager_waits'], True)
        self.assertEqual(group.as_record()['retained_backing_counts'], [1, 1, 1])
        self.assertFalse(any(backing.signaled for backing in events))
        self.assertEqual((m.status[3], m.status[1], m.current_id), ('WaitSynchAny', 'Running', 1))
        self.assertIs(k.thread_state, m.primary)
        # The published blocked context is the one this transaction saved from the trap.
        self.assertIs(m.contexts[3], group.context)
        self.assertEqual(m.contexts[3].reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
        self.assertEqual(m.contexts[3].reg_read(arm.UC_ARM_REG_R0), 0xFFFFFFFF)
        self.assertEqual(m.contexts[3].reg_read(arm.UC_ARM_REG_R4), 0xFFFFFFFF)
        self.assertEqual(group.context_record if hasattr(group, 'context_record') else None, None)
        # Main is the actual staged SVC14-return context; its binding is consumed.
        self.assertEqual(wait_n_block_boot.architecture_snapshot(uc),
                         ready_context_binding._plain(binding.architecture))
        self.assertEqual(ready_context_binding.lookup(k, uc, m, m.primary)['reason'],
                         'missing_ready_context_binding')
        self.assertEqual(record['ready_main']['origin'], 'apt_mutex_release_transfer')
        self.assertEqual(record['ready_main']['origin_epoch'], binding.epoch)
        self.assertEqual(record['ready_main']['origin_record'], binding_record)
        self.assertEqual(record['ready_main']['restored_architecture_is_binding'], True)
        self.assertTrue(record['boundary_checks']['scheduler_exact_block_delta'])
        self.assertTrue(record['boundary_checks']['observations_exact_delta'])
        self.assertTrue(record['boundary_checks']['main_ready_binding_consumed'])
        self.assertEqual(record['child']['saved_pc'], TRAP_PC)
        self.assertEqual(record['child']['saved_r0'], 0xFFFFFFFF)
        self.assertFalse(record['result_ready'] or record['svc_complete'])
        self.assertFalse(record['timer_scheduled'] or record['wake_implemented'])
        # Unchanged conserved objects.
        handles = k.handles
        assert handles is not None
        self.assertEqual(before['handles'], (handles.open_count, handles.created, handles.closed))
        self.assertEqual(before['clock'], state(k, runner)['clock'])
        backend = k.service_registry['APT:A'].transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService) and backend.application is not None
        self.assertIsNotNone(backend.application.pending)
        # Native continuation of the actual main SVC14 return, witnessed by identity.
        executed = []
        def hook(active, address, size, data):
            executed.append((address, bytes(active.mem_read(address, size))))
            wait_n_block_boot.observe(runner, active, address, size)
        handle = uc.hook_add(UC_HOOK_CODE, hook, begin=RETURN_BRANCH_PC, end=LITERAL_PC)
        try:
            uc.emu_start(BINDING_PC, 0, count=4)
        finally:
            uc.hook_del(handle)
        self.assertEqual([pc for pc, _ in executed], [BINDING_PC, RETURN_BRANCH_PC, CALLER_PC, STORE_PC])
        self.assertEqual(executed[0][1], bytes.fromhex('1eff2fe1'))
        self.assertEqual(int.from_bytes(uc.mem_read(m.primary.slot_base, 4), 'little'), 0)
        observer = record['observers'][0]
        self.assertEqual(len(observer['instructions']), 2)
        self.assertTrue(observer['same_owner_verified'])
        self.assertTrue(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertEqual(observer['instructions'][0]['pc'], BINDING_PC)
        self.assertEqual(observer['instructions'][0]['frozen_lr'], RETURN_BRANCH_PC)
        self.assertEqual(observer['instructions'][0]['frozen_next_pc'], RETURN_BRANCH_PC)
        self.assertEqual(observer['instructions'][0]['frozen_next_mode'], 'arm')
        self.assertEqual(observer['instructions'][1]['pc'], RETURN_BRANCH_PC)
        # Child's own trap+4 never executed and its out-index word is untouched.
        self.assertEqual(m.contexts[3].reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
        self.assertEqual(bytes(uc.mem_read(
            m.contexts[3].reg_read(arm.UC_ARM_REG_SP), 4)), struct.pack('<I', SENTINEL))
        self.assertEqual(record['child']['blocked_context_sha256'],
                         __import__('hashlib').sha256(bytes(group.context)).hexdigest())

    def test_close_and_signal_fail_closed_while_the_group_wait_is_active(self):
        k, runner, refs, events, _uc = fixture()
        requested = wait_n_block_boot.request(runner, runner.uc, TRAP_PC, bytes.fromhex('250000ef'), 'arm', 4)
        self.assertTrue(requested['ok'], requested)
        self.assertTrue(wait_n_block_boot.apply_transition(runner, runner.uc)['ok'])
        m = k.thread_manager
        assert m is not None
        handles = k.handles
        registry = k.event_registry
        assert handles is not None and registry is not None
        for backing in events:
            before = backing.as_record()
            ref = next(r for r in refs if r.backing is backing)
            with self.assertRaises(ValueError):
                ref.close()
            self.assertEqual(backing.as_record(), before)
            self.assertFalse(backing.destroyed)
            closed = k.close_handle(ref.handle, 0x100500, 0)
            self.assertFalse(closed['ok'])
            self.assertEqual(closed['reason'], 'active_group_wait_retains_backing')
            self.assertIs(handles.objects[ref.handle], ref)
            self.assertFalse(ref.closed)
            self.assertEqual(backing.as_record(), before)
        # Registry still owns the application event; handles/quota unchanged.
        app = events[2]
        self.assertIs(registry.live[app.object_id], app)
        self.assertEqual(handles.open_count, 10)
        runner.uc.reg_write(arm.UC_ARM_REG_R0, refs[2].handle)
        prepared = clear_event_3ds.prepare(runner, runner.uc)
        self.assertEqual(prepared['reason'], 'active_group_wait_retains_backing')
        backend = k.service_registry['APT:A'].transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService) and backend.application is not None
        with self.assertRaises(ValueError):
            backend.application.initialize(0x300, 0, 0x4000000000001)
        # The plural wait is visible to reports/serialization without a fake single backing.
        manager_record = m.as_record(k)
        self.assertEqual(len(manager_record['waiter_relations']), 4)
        for backing in events:
            relation = next(rel for rel in manager_record['waiter_relations']
                            if rel['backing'] == backing.as_record())
            self.assertEqual(relation['member_indices'], {3: events.index(backing)})
            self.assertIn('wait_n_multi_event', relation['wait_kinds'])
            self.assertTrue(relation['same_backing_by_identity'])
        json.dumps(manager_record)
        objects = wait_n_runner.objects_snapshot(k)
        self.assertEqual(objects['blocked_waits'][3]['wait_kind'], 'wait_n_multi_event')
        self.assertEqual(objects['blocked_waits'][3]['member_count'], 3)
        self.assertEqual(len(manager_record['waiter_relations']), 4)
        report = thread_boot.record(runner)
        assert report is not None
        json.dumps(report)
        multi = [item for item in report['blocked_wait_evidence']
                 if item.get('wait_kind') == 'wait_n_multi_event']
        self.assertTrue(multi)
        self.assertTrue(multi[-1]['unsupported_in_single_wait_report'])

    def test_fault_matrix_rolls_back_every_stage(self):
        points = ('save_context', 'retain', 'member_0', 'member_1', 'member_2', 'members',
                  'ready_restore', 'cpr', 'ready_readback', 'scheduler', 'consume',
                  'post_observe', 'record', 'linearization')
        for point in points:
            with self.subTest(point=point):
                k, runner, _refs, _events, uc = fixture()
                m = k.thread_manager
                assert m is not None
                self.assertTrue(wait_n_block_boot.request(runner, uc, TRAP_PC,
                                                          bytes.fromhex('250000ef'), 'arm', 4)['ok'])
                before = state(k, runner)

                def fault(name, expected=point):
                    if name == expected:
                        raise RuntimeError('injected ' + expected)

                with mock.patch.object(wait_n_block_boot, '_checkpoint', side_effect=fault):
                    result = wait_n_block_boot.apply_transition(runner, uc)
                self.assertEqual(result['reason'], 'wait_n_block_transaction_rolled_back', result)
                self.assertTrue(result['restoration_confirmed'])
                self.assertIs(result['transaction_committed'], False)
                self.assertTrue(result['terminal'])
                self.assertFalse(result['guest_resumed'])
                self.assert_restored(k, runner, before)
                self.assertEqual(ready_context_binding.lookup(k, uc, m, m.primary)['ok'], True)
                self.assertEqual(len(getattr(runner, 'wait_n_block_transactions', ())), 0)
                self.assertEqual(wait_n_block_boot.binding_count(runner), 0)
                self.assertFalse(any(backing.signaled for backing in m.backing_waiters
                                     if hasattr(backing, 'signaled')))

    def test_secret_cpu_change_and_capacity_still_roll_back(self):
        k, runner, _refs, _events, uc = fixture()
        self.assertTrue(wait_n_block_boot.request(runner, uc, TRAP_PC,
                                                  bytes.fromhex('250000ef'), 'arm', 4)['ok'])
        before = state(k, runner)
        def sneaky(name):
            if name == 'member_1':
                uc.reg_write(arm.UC_ARM_REG_R7, 0xBAD)
                raise RuntimeError('model stage secretly changed the CPU')
        with mock.patch.object(wait_n_block_boot, '_checkpoint', side_effect=sneaky):
            result = wait_n_block_boot.apply_transition(runner, uc)
        self.assertEqual(result['reason'], 'wait_n_block_transaction_rolled_back', result)
        self.assert_restored(k, runner, before)
        # Capacity: the caller-provided bounded list is already full.
        k, runner, _refs, _events, uc = fixture()
        cast(Any, runner).wait_n_block_transactions = [{} for _ in range(wait_n_block_boot.HISTORY_CAPACITY)]
        self.assertTrue(wait_n_block_boot.request(runner, uc, TRAP_PC,
                                                  bytes.fromhex('250000ef'), 'arm', 4)['ok'])
        before = state(k, runner)
        result = wait_n_block_boot.apply_transition(runner, uc)
        self.assertEqual(result['reason'], 'wait_n_block_transaction_rolled_back', result)
        self.assertEqual(len(getattr(runner, 'wait_n_block_transactions', ())), wait_n_block_boot.HISTORY_CAPACITY)
        self.assert_restored(k, runner, before)
        # Observer registration failure is inside the same rollback boundary.
        k, runner, _refs, _events, uc = fixture()
        self.assertTrue(wait_n_block_boot.request(runner, uc, TRAP_PC,
                                                  bytes.fromhex('250000ef'), 'arm', 4)['ok'])
        before = state(k, runner)
        with mock.patch.object(wait_n_block_boot, '_register_observer',
                               side_effect=RuntimeError('observer metadata failure')):
            result = wait_n_block_boot.apply_transition(runner, uc)
        self.assertEqual(result['reason'], 'wait_n_block_transaction_rolled_back', result)
        self.assert_restored(k, runner, before)

    def test_unconfirmed_rollback_is_terminal_and_never_continues(self):
        _k, runner, _refs, _events, uc = fixture()
        self.assertTrue(wait_n_block_boot.request(runner, uc, TRAP_PC,
                                                  bytes.fromhex('250000ef'), 'arm', 4)['ok'])
        def fault(name):
            if name == 'member_0':
                raise RuntimeError('injected model failure')
        with (mock.patch.object(wait_n_block_boot, '_checkpoint', side_effect=fault),
              mock.patch.object(wait_n_block_boot, '_restore_cpu',
                                return_value=(False, 'restore_failed', True, 'injected cpu failure'))):
            result = wait_n_block_boot.apply_transition(runner, uc)
        self.assertEqual(result['reason'], 'wait_n_block_transaction_rollback_failed')
        self.assertIs(result['transaction_committed'], None)
        self.assertTrue(result['terminal'])
        self.assertTrue(result['model_restored'])
        self.assertFalse(result['cpu_restored'])
        self.assertFalse(result['guest_resumed'])
        self.assertEqual(len(getattr(runner, 'wait_n_block_transactions', ())), 0)

    def test_stale_and_foreign_plans_are_refused(self):
        variants = ('status', 'archive', 'epoch', 'foreign_uc', 'missing_pending')
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, _refs, _events, uc = fixture()
                m = k.thread_manager
                assert m is not None
                self.assertTrue(wait_n_block_boot.request(runner, uc, TRAP_PC,
                                                          bytes.fromhex('250000ef'), 'arm', 4)['ok'])
                if variant == 'status':
                    m.status[m.primary.thread_id] = 'Running'
                elif variant == 'archive':
                    m.contexts[m.primary.thread_id] = m.creation_context_archives_by_child[3]
                elif variant == 'epoch':
                    store = ready_context_binding._debug_store(m)
                    assert store is not None
                    store.epochs[m.primary.thread_id] += 1
                elif variant == 'foreign_uc':
                    other = Uc(UC_ARCH_ARM, UC_MODE_ARM)
                elif variant == 'missing_pending':
                    cast(Any, runner)._pending_wait_n_block = None
                before = state(k, runner) if variant != 'missing_pending' else None
                other = None
                target = other if variant == 'foreign_uc' else uc
                result = wait_n_block_boot.apply_transition(runner, target)
                self.assertFalse(result['ok'], result)
                self.assertIn(result['reason'], ('stale_plan', 'invalid_wait_n_block_plan'))
                if before is not None:
                    self.assertEqual(state(k, runner), before)

    def test_report_and_primitives_stay_json_safe_and_plural(self):
        _k, runner, _refs, _events, uc = fixture()
        self.assertTrue(wait_n_block_boot.request(runner, uc, TRAP_PC,
                                                  bytes.fromhex('250000ef'), 'arm', 4)['ok'])
        self.assertTrue(wait_n_block_boot.apply_transition(runner, uc)['ok'])
        record = cast(Any, runner).wait_n_block_transactions[-1]
        self.assertEqual(record['handles'], [8, 9, 10])
        self.assertEqual([m['member_index'] for m in record['members']], [0, 1, 2])
        self.assertEqual({m['member_index']: m['retained'] for m in record['members']},
                         {0: 1, 1: 1, 2: 1})
        self.assertTrue(all(m['backing']['type'] in ('ServiceEventBacking', 'ApplicationEventBacking')
                            for m in record['members']))
        self.assertNotIn('backing', record)
        self.assertEqual(record['linearization']['binding_consumed_verified'], True)
        json.dumps(record)
        # No UC/context/token objects are serialized.
        def walk(value):
            if isinstance(value, dict):
                return all(walk(item) for item in value.values())
            if isinstance(value, (list, tuple)):
                return all(walk(item) for item in value)
            return value is None or type(value) in (bool, int, str, float)
        self.assertTrue(walk(record))


if __name__ == '__main__':
    unittest.main()


class GuardAndObserverTests(_RestoreChecks):
    def _blocked(self):
        k, runner, _refs, events, uc = fixture()
        self.assertTrue(wait_n_block_boot.request(runner, uc, TRAP_PC,
                                                  bytes.fromhex('250000ef'), 'arm', 4)['ok'])
        return k, runner, events, uc

    def test_ready_restore_attempt_always_leaves_guard_untrusted(self):
        from unicorn.unicorn import UcError
        for variant in ('raise_same_values', 'partial_change', 'pretrusted_scheduler_fault'):
            with self.subTest(variant=variant):
                k, runner, _events, uc = self._blocked()
                m = k.thread_manager
                assert m is not None
                binding = ready_context_binding.lookup(k, uc, m, m.primary)['binding']
                if variant == 'pretrusted_scheduler_fault':
                    guard = m.exclusive
                    guard.clear()
                    guard.update({'thread_id': m.current_id, 'generation': m.exclusive_generation,
                                  'trusted': True, 'reason': 'injected_pretrusted',
                                  'backend_monitor_clear_verified': False})
                    before = state(k, runner)
                    with mock.patch.object(wait_n_block_boot, '_checkpoint',
                                           side_effect=lambda name: (_ for _ in ()).throw(
                                               RuntimeError('injected scheduler'))
                                           if name == 'scheduler' else None):
                        result = wait_n_block_boot.apply_transition(runner, uc)
                    self.assertEqual(result['reason'], 'wait_n_block_transaction_rolled_back', result)
                else:
                    before = state(k, runner)
                    real_restore = uc.context_restore
                    def faulty(ctx, real=real_restore, mode=variant,
                               bound=binding.context, active=uc):
                        if ctx is bound:
                            if mode == 'partial_change':
                                active.reg_write(arm.UC_ARM_REG_R7, 0xBAD)
                            raise UcError(7)
                        return real(ctx)
                    with mock.patch.object(uc, 'context_restore', side_effect=faulty):
                        result = wait_n_block_boot.apply_transition(runner, uc)
                    self.assertFalse(result['ok'], result)
                    self.assertEqual(result['reason'],
                                     'wait_n_block_transaction_rolled_back', result)
                    self.assertTrue(result['ready_load_attempted'])
                    self.assertTrue(result['context_restore_attempted'])
                self.assertIs(result['transaction_committed'], False)
                self.assertTrue(result['restoration_confirmed'])
                self.assert_restored(k, runner, before)
                generation, guard = state(k, runner)['exclusive']
                self.assertFalse(guard['trusted'])
                self.assertEqual(generation, before['exclusive'][0] + 1)
                self.assertEqual(state(k, runner)['architecture'], before['architecture'])
                self.assertTrue(ready_context_binding.lookup(k, uc, m, m.primary)['ok'])
                self.assertFalse(any(backing.signaled for backing in _events))
                self.assertEqual(len(getattr(runner, 'wait_n_block_transactions', ())), 0)
                self.assertFalse(runner.stopped)
                self.assertIs(k.thread_state, m.threads[3])
                self.assertEqual(m.current_id, m.threads[3].thread_id)
                # No guest instruction was executed by the transaction.

    def test_observer_identity_loss_is_postcommit_true_stop(self):
        variants = ('slot_and_cp15', 'foreign_uc', 'child_current', 'kernel_none')
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, _events, uc = self._blocked()
                self.assertTrue(wait_n_block_boot.apply_transition(runner, uc)['ok'])
                m = k.thread_manager
                assert m is not None
                record = cast(Any, runner).wait_n_block_transactions[-1]
                expected_pc = record['ready_main']['restored_architecture']['gpr']['pc']
                target = uc
                if variant == 'slot_and_cp15':
                    m.primary.slot_base += 0x200
                    uc.cpr_write(15, 0, 13, 0, 3, 0, False, m.primary.slot_base)
                elif variant == 'foreign_uc':
                    target = Uc(UC_ARCH_ARM, UC_MODE_ARM)
                elif variant == 'child_current':
                    m.current_id = m.threads[3].thread_id
                    k.thread_state = m.threads[3]
                elif variant == 'kernel_none':
                    runner.kernel = None
                wait_n_block_boot.observe(runner, target, expected_pc, 4)
                self.assertTrue(runner.stopped)
                self.assertEqual(runner.stop_category, 'wait_n_block_observer_identity_mismatch')
                self.assertIs(runner.stop_detail['transaction_committed'], True)
                self.assertFalse(runner.stop_detail['guest_continued'])
                observer = record['observers'][0]
                self.assertFalse(observer['native_guest_executed_by_owner'])
                self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
                self.assertIn('identity_failure', observer)
                self.assertFalse(record['result_ready'] or record['svc_complete'])
                self.assertIs(m.waits[3], m.waits[3])
                self.assertFalse(any(getattr(backing, 'signaled', False)
                                     for backing in m.waits[3].backings))

    def test_observer_single_hook_stays_incomplete_and_lr_mismatch_stops(self):
        _k, runner, _events, uc = self._blocked()
        self.assertTrue(wait_n_block_boot.apply_transition(runner, uc)['ok'])
        record = cast(Any, runner).wait_n_block_transactions[-1]
        expected_pc = record['ready_main']['restored_architecture']['gpr']['pc']
        wait_n_block_boot.observe(runner, uc, expected_pc, 4)
        observer = record['observers'][0]
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertFalse(runner.stopped)
        # A second hook at a PC that is not LR&~1 is an identity mismatch, not a witness.
        uc.reg_write(arm.UC_ARM_REG_LR, 0x1000B0)
        wait_n_block_boot.observe(runner, uc, expected_pc + 4, 4)
        self.assertTrue(runner.stopped)
        self.assertEqual(runner.stop_category, 'wait_n_block_observer_identity_mismatch')
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')

    def test_observer_freezes_first_hook_lr_not_post_lr(self):
        k, runner, _events, uc = self._blocked()
        self.assertTrue(wait_n_block_boot.apply_transition(runner, uc)['ok'])
        record = cast(Any, runner).wait_n_block_transactions[-1]
        expected_pc = record['ready_main']['restored_architecture']['gpr']['pc']
        wait_n_block_boot.observe(runner, uc, expected_pc, 4)
        first = record['observers'][0]['instructions'][0]
        self.assertEqual(first['frozen_lr'], first['before']['gpr']['lr'])
        self.assertEqual(first['frozen_next_pc'], first['frozen_lr'] & 0xFFFFFFFE)
        self.assertEqual(first['frozen_next_mode'],
                         'thumb' if first['frozen_lr'] & 1 else 'arm')
        # Self-consistent WRONG return: LR and PC are both rewritten to 0x1000B0.
        # The old post-readback LR comparison would accept this as the BX target;
        # the frozen first-hook LR comparison must reject it (BX LR does not modify
        # LR) and stop post-commit without claiming the BX completed.
        uc.reg_write(arm.UC_ARM_REG_LR, 0x1000B0)
        uc.reg_write(arm.UC_ARM_REG_PC, 0x1000B0)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_LR) & 0xFFFFFFFE, 0x1000B0)
        self.assertFalse(uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20)
        wait_n_block_boot.observe(runner, uc, 0x1000B0, 4)
        self.assertTrue(runner.stopped)
        self.assertEqual(runner.stop_category, 'wait_n_block_observer_identity_mismatch')
        self.assertIs(runner.stop_detail['transaction_committed'], True)
        self.assertFalse(runner.stop_detail['guest_continued'])
        observer = record['observers'][0]
        self.assertIn('second_hook_lr_changed', observer['identity_failure'])
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
        self.assertFalse(record['result_ready'] or record['svc_complete'])
        self.assertIs(record['members'][0]['retained'], 1)
        manager = k.thread_manager
        assert manager is not None
        self.assertEqual(ready_context_binding.lookup(k, uc, manager, manager.primary)['reason'],
                         'missing_ready_context_binding')

    def test_observer_capacity_is_bounded_and_rolls_back(self):
        k, runner, _events, uc = self._blocked()
        m = k.thread_manager
        assert m is not None
        binding = ready_context_binding.lookup(k, uc, m, m.primary)['binding']
        before = state(k, runner)
        with mock.patch.object(wait_n_block_boot, '_BINDINGS',
                               {runner: [{'closed': False}, {'closed': False}]}):
            result = wait_n_block_boot.apply_transition(runner, uc)
        self.assertEqual(result['reason'], 'wait_n_block_transaction_rolled_back', result)
        self.assert_restored(k, runner, before)
        self.assertTrue(ready_context_binding.lookup(k, uc, m, m.primary)['ok'])
        self.assertIs(ready_context_binding.lookup(k, uc, m, m.primary)['binding'], binding)


class ProductionRunnerDispatchTests(_RestoreChecks):
    def test_production_runner_dispatch_zero_ready_block_then_native_main(self):
        k, runner, _refs, _events, uc = fixture()
        m = k.thread_manager
        assert m is not None
        runner.wait_n_policy = 'event-any-signaled-or-block'
        runner.max_instructions = runner.count + 200
        runner.stopped = False
        runner.stop_category = None
        cast(Any, runner).stop_detail = None
        before_count = runner.count
        thread_boot.run_engine(runner, uc, TRAP_PC)
        self.assertEqual(runner.stop_category, 'svc_unhandled')
        self.assertEqual(len(cast(Any, runner).wait_n_block_transactions), 1)
        self.assertEqual(runner.wait_n_calls, [])
        record = cast(Any, runner).wait_n_block_transactions[-1]
        self.assertEqual(record['kind'], 'wait_n_block_zero_ready')
        self.assertTrue(record['ready_main']['restored_architecture_is_binding'])
        self.assertTrue(record['linearization']['binding_consumed_verified'])
        self.assertEqual([member['member_index'] for member in record['members']], [0, 1, 2])
        self.assertFalse(record['result_ready'] or record['svc_complete'])
        self.assertFalse(record['timer_scheduled'] or record['wake_implemented'])
        self.assertEqual(m.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
        self.assertIs(k.thread_state, m.primary)
        self.assertEqual(int.from_bytes(uc.mem_read(m.primary.slot_base, 4), 'little'), 0)
        self.assertEqual(bytes(uc.mem_read(m.contexts[3].reg_read(arm.UC_ARM_REG_SP), 4)),
                         struct.pack('<I', SENTINEL))
        observer = record['observers'][0]
        self.assertTrue(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertGreater(runner.count, before_count)
        self.assertEqual(len(record['observers']), 1)
        report = thread_boot.record(runner)
        assert report is not None
        json.dumps(report)
        self.assertEqual(len(cast(Any, runner).wait_n_block_transactions), 1)


class NewProfileDispatchTests(_RestoreChecks):
    def test_one_ready_without_ready_binding_uses_the_old_success_path(self):
        from test_wait_n_runner import run_fixture
        _k, runner, report, state = run_fixture(winner=1, policy='event-any-signaled-or-block')
        rec, = runner.wait_n_calls
        self.assertEqual(rec['index'], 1)
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(getattr(runner, 'wait_n_block_transactions', []), [])
        self.assertEqual(int.from_bytes(runner.uc.mem_read(0x102090, 4), 'little'), 1)
        self.assertEqual([e.signaled for e in state['events']], [False, False, False])
        self.assertEqual(rec['pending_before'], rec['pending_after'])

    def test_zero_ready_without_ready_binding_fails_closed(self):
        from test_wait_n_runner import run_fixture
        _, runner, report, _state = run_fixture(winner=-1, policy='event-any-signaled-or-block')
        self.assertEqual(report['stop_category'], 'wait_n_failclosed')
        self.assertEqual(report['stop_detail']['detail'], 'missing_ready_context_binding')
        self.assertTrue(report['stop_detail']['block'])
        self.assertEqual(runner.wait_n_calls, [])
        self.assertEqual(getattr(runner, 'wait_n_block_transactions', []), [])
