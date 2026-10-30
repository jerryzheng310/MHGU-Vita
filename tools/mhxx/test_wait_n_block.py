"""Read-only zero-ready WaitN block model on the real three-thread release fixture.

Fixture chain (real Kernel/ThreadManager/Unicorn, generated guest bytes, no original
game): main thread 1 runs the single-waiter ReleaseMutex transfer, child 3 becomes
the real current Running thread and then releases the mutex to no waiter; main stays
Ready 48 and child 2 stays blocked on its SM semaphore count 0.  Three real event
references are attached afterwards so the boundary matches the accepted capture's
three distinct event handles, all unsignaled (the real run cleared the APT parameter
event with SVC 0x28; here the flag is set directly because this round runs no SVC).
"""
from __future__ import annotations

import hashlib
import json
import struct
import unittest

from unicorn import arm_const as arm

import apt_init_3ds
import apt_lock_3ds
import event_3ds
import kernel_3ds
import ready_context_binding
import thread_boot
import wait_n_3ds
import wait_n_block_3ds
from test_apt_owner_release import fixture as owner_fixture

TRAP_PC = 0x100480
ARRAY = 0x102080
SENTINEL = 0xDEAD0000


def fixture():
    k, runner, report, _captured = owner_fixture()
    uc = runner.uc
    handles, identity, registry = k.handles, k.process_identity, k.event_registry
    assert handles is not None and identity is not None and registry is not None
    backend = k.service_registry['APT:A'].transport.server_backend
    assert isinstance(backend, kernel_3ds.APTServerService) and backend.application is not None
    slot = backend.application
    refs, events = [], []
    for backing in (slot.notification_event, slot.parameter_event):
        ref = apt_init_3ds.ServiceEventRef(backing, identity.pid, 0, 0)
        handles.allocate('ServiceEventRef', 0, 0, session=ref)
        refs.append(ref)
        events.append(backing)
    app = event_3ds.ApplicationEventBacking(registry, 1)
    app.guest_refs = 1
    registry.publish(app)
    ref = event_3ds.EventRef(app, 0, 0)
    handles.allocate('ApplicationEventRef', 0, 0, session=ref)
    refs.append(ref)
    events.append(app)
    for backing in events:
        backing.signaled = False
    uc.mem_write(TRAP_PC, bytes.fromhex('250000ef'))
    uc.mem_write(ARRAY, struct.pack('<III', *(ref.handle for ref in refs)))
    sp = uc.reg_read(arm.UC_ARM_REG_SP)
    uc.mem_write(sp, struct.pack('<I', SENTINEL))
    for reg, value in ((arm.UC_ARM_REG_R0, 0xFFFFFFFF), (arm.UC_ARM_REG_R1, ARRAY),
                       (arm.UC_ARM_REG_R2, 3), (arm.UC_ARM_REG_R3, 0),
                       (arm.UC_ARM_REG_R4, 0xFFFFFFFF), (arm.UC_ARM_REG_R5, 0xCAFEBABE),
                       (arm.UC_ARM_REG_PC, TRAP_PC)):
        uc.reg_write(reg, value)
    uc.reg_write(arm.UC_ARM_REG_CPSR, uc.reg_read(arm.UC_ARM_REG_CPSR) & ~0x20)
    return k, runner, refs, events, report


def snapshot(k, runner):
    m = k.thread_manager
    uc = runner.uc
    assert m is not None
    backend = k.service_registry['APT:A'].transport.server_backend
    assert isinstance(backend, kernel_3ds.APTServerService) and backend.application is not None
    slot = backend.application
    store = ready_context_binding._debug_store(m)
    checked = ready_context_binding.lookup(k, uc, m, m.primary)
    return {
        'architecture': thread_boot.snapshot(uc),
        'data': hashlib.sha256(bytes(uc.mem_read(0x102000, 0x1000))).hexdigest(),
        'stack_word': bytes(uc.mem_read(uc.reg_read(arm.UC_ARM_REG_SP), 4)),
        'status': dict(m.status), 'priorities': dict(m.priorities),
        'nominal_priorities': dict(m.nominal_priorities),
        'contexts': tuple((tid, id(ctx), bytes(ctx)) for tid, ctx in m.contexts.items()),
        'waits': tuple((tid, id(w)) for tid, w in m.waits.items()),
        'backing_waiters': tuple((id(backing), tuple((tid, id(w)) for tid, w in waits.items()))
                                 for backing, waits in m.backing_waiters.items()),
        'handles': json.dumps(k.handles.as_record(), sort_keys=True),
        'slot': json.dumps(slot.as_record(), sort_keys=True),
        'registry': json.dumps(k.event_registry.as_record(), sort_keys=True),
        'transactions': len(runner.release_transactions),
        'wait_transitions': len(m.wait_transitions),
        'clock': None if k.clock_state is None else (k.clock_state.total_calls,
                                                     k.clock_state.successful_calls),
        'exclusive': (m.exclusive_generation, dict(m.exclusive)),
        'current': m.current_id,
        'kernel_thread': k.thread_state.thread_id,
        'store': None if store is None else (id(store), dict(store.bindings),
                                             dict(store.epochs), store.generation),
        'binding': checked['binding'].as_record() if checked.get('ok') else checked['reason'],
    }


class WaitNBlockModelTests(unittest.TestCase):
    def test_zero_ready_prepare_is_read_only(self):
        k, runner, refs, events, report = fixture()
        uc, m = runner.uc, k.thread_manager
        assert m is not None
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(m.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        before = snapshot(k, runner)
        result = wait_n_block_3ds.prepare(runner, uc)
        self.assertTrue(result['ok'], result)
        self.assertEqual(before, snapshot(k, runner))
        plan, record = result['plan'], result['record']
        self.assertEqual((plan.address, plan.trap_pc, plan.deferred_resume_pc), (ARRAY, TRAP_PC, TRAP_PC + 4))
        self.assertEqual(plan.handles, tuple(ref.handle for ref in refs))
        self.assertEqual(tuple(plan.backings), tuple(events))
        self.assertIs(plan.thread, k.thread_state)
        self.assertIs(plan.binding, ready_context_binding.lookup(k, uc, m, m.primary)['binding'])
        self.assertEqual(record['ready_count'], 0)
        self.assertEqual(record['signaled'], [False, False, False])
        self.assertEqual((record['count'], record['wait_all'], record['timeout_s64']), (3, 0, -1))
        self.assertEqual((record['blocked_thread_id'], record['deferred_resume_pc']), (3, TRAP_PC + 4))
        self.assertEqual(record['trap']['raw_hex'], '250000ef')
        self.assertEqual([member['member_index'] for member in record['members']], [0, 1, 2])
        self.assertIn('host incomplete-SVC policy', record['source_policy'])
        self.assertIn('not an Azahar blocked-architecture equivalence', record['source_policy'])
        self.assertIn('fail closed', record['wake_policy'])
        for flag in ('result_ready', 'svc_complete', 'timer_scheduled', 'wake_implemented'):
            self.assertIs(record[flag], False)
        self.assertEqual(record['ready_context'], before['binding'])
        self.assertTrue(record['no_guest_write'] and record['no_event_consumed'])
        self.assertTrue(record['no_pending_consumed'] and record['no_clock_or_handle_change'])
        self.assertFalse(record['published_to_manager_waits'])
        self.assertNotIn('backing', record)
        self.assertNotIn('r5', record)
        self.assertNotIn('r5', record['trap'])
        self.assertNotIn('CAFEBABE', json.dumps(record).upper())
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_R5), 0xCAFEBABE)
        json.dumps(record)
        self.assertFalse(any(backing.signaled for backing in events))
        backend = k.service_registry['APT:A'].transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService) and backend.application is not None
        self.assertIsNotNone(backend.application.pending)

    def test_ready_count_is_distinguished_without_touching_the_model(self):
        k, runner, _refs, events, _report = fixture()
        uc = runner.uc
        events[0].signaled = True
        before = snapshot(k, runner)
        result = wait_n_block_3ds.prepare(runner, uc)
        self.assertEqual((result['reason'], result['ready_count']),
                         ('one_ready_event_not_this_zero_ready_subset', 1))
        self.assertEqual(before, snapshot(k, runner))
        self.assertTrue(wait_n_3ds.prepare(runner, uc)['ok'])  # the old one-ready path is unchanged
        events[1].signaled = True
        self.assertEqual(wait_n_block_3ds.prepare(runner, uc)['reason'], 'unsupported_ready_count')
        self.assertEqual(wait_n_block_3ds.prepare(runner, uc)['ready_count'], 2)
        events[0].signaled = events[1].signaled = False
        self.assertEqual(wait_n_3ds.prepare(runner, uc)['reason'], 'unsupported_ready_count')
        self.assertTrue(wait_n_block_3ds.prepare(runner, uc)['ok'])

    def test_refusals_leave_every_model_and_register_untouched(self):
        variants = ('no_binding', 'archive_context', 'tls', 'duplicate', 'unknown_handle',
                    'foreign_app_event', 'wait_all', 'count', 'timeout', 'thumb', 'opcode',
                    'extra_ready', 'no_ready_main', 'held_mutex', 'main_current', 'unknown_wait')
        expected = {
            'no_binding': 'missing_ready_context_binding',
            'archive_context': 'ready_context_replaced',
            'tls': 'ready_context_tls_mismatch',
            'duplicate': 'duplicate_event',
            'unknown_handle': 'invalid_handle',
            'foreign_app_event': 'foreign_application_event',
            'wait_all': 'unsupported_wait_arguments',
            'count': 'unsupported_wait_arguments',
            'timeout': 'unsupported_wait_arguments',
            'thumb': 'unsupported_mode_or_trap_alignment',
            'opcode': 'not_a_wait_synchronization_n_trap',
            'extra_ready': 'unsupported_ready_set',
            'no_ready_main': 'unsupported_ready_set',
            'held_mutex': 'current_thread_holds_or_waits_on_a_mutex',
            'main_current': 'zero_ready_requires_running_current_child',
            'unknown_wait': 'inconsistent_waits',
        }
        self.assertEqual(set(expected), set(variants))
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, refs, events, _report = fixture()
                uc, m = runner.uc, k.thread_manager
                assert m is not None
                if variant == 'no_binding':
                    store = ready_context_binding._debug_store(m)
                    assert store is not None
                    store.bindings.clear()
                elif variant == 'archive_context':
                    m.contexts[m.primary.thread_id] = m.creation_context_archives_by_child[3]
                elif variant == 'tls':
                    m.primary.slot_base += 0x200
                elif variant == 'duplicate':
                    identity = k.process_identity
                    assert identity is not None
                    alias = apt_init_3ds.ServiceEventRef(events[0], identity.pid, 0, 0)
                    handles = k.handles
                    assert handles is not None
                    handles.allocate('ServiceEventRef', 0, 0, session=alias)
                    uc.mem_write(ARRAY, struct.pack('<III', refs[0].handle, alias.handle, refs[2].handle))
                elif variant == 'unknown_handle':
                    uc.mem_write(ARRAY, struct.pack('<III', refs[0].handle, 0xABCDEF, refs[2].handle))
                elif variant == 'foreign_app_event':
                    registry = k.event_registry
                    assert registry is not None
                    registry.live[refs[2].backing.object_id] = event_3ds.ApplicationEventBacking(registry, 1)
                elif variant == 'wait_all':
                    uc.reg_write(arm.UC_ARM_REG_R3, 1)
                elif variant == 'count':
                    uc.reg_write(arm.UC_ARM_REG_R2, 2)
                elif variant == 'timeout':
                    uc.reg_write(arm.UC_ARM_REG_R4, 0)
                elif variant == 'thumb':
                    uc.reg_write(arm.UC_ARM_REG_CPSR, uc.reg_read(arm.UC_ARM_REG_CPSR) | 0x20)
                elif variant == 'opcode':
                    uc.mem_write(TRAP_PC, bytes.fromhex('240000ef'))
                elif variant == 'extra_ready':
                    m.status[2] = 'Ready'
                elif variant == 'no_ready_main':
                    m.status[m.primary.thread_id] = 'Running'
                elif variant == 'held_mutex':
                    m.threads[3].held_mutexes.add(apt_lock_3ds.ServiceMutexBacking())
                elif variant == 'main_current':
                    m.current_id = m.primary.thread_id
                    m.status[m.primary.thread_id] = 'Running'
                    m.status[3] = 'Ready'
                    k.thread_state = m.primary
                elif variant == 'unknown_wait':
                    m.waits[99] = object()
                before = snapshot(k, runner)
                result = wait_n_block_3ds.prepare(runner, uc)
                self.assertFalse(result['ok'], (variant, result))
                self.assertEqual(before, snapshot(k, runner), variant)
                self.assertEqual(result['reason'], expected[variant], variant)

    def test_group_wait_state_is_plural_and_strong(self):
        k, runner, refs, events, _report = fixture()
        m = k.thread_manager
        assert m is not None
        plan = wait_n_block_3ds.prepare(runner, runner.uc)['plan']
        state = wait_n_block_3ds.GroupEventWaitState(
            plan.thread, plan.refs, plan.backings, plan.handles, plan.context, plan.trap_pc)
        self.assertFalse(hasattr(state, 'backing'))
        self.assertEqual(len(state.backings), 3)
        self.assertEqual(len({id(backing) for backing in state.backings}), 3)
        for index, member in enumerate(state.members()):
            self.assertEqual(member['member_index'], index)
            self.assertIs(member['wait_state'], state)
            self.assertIs(member['backing'], events[index])
            self.assertIs(member['ref'], refs[index])
            self.assertEqual(member['original_handle'], refs[index].handle)
        record = state.as_record()
        self.assertEqual((record['wait_kind'], record['plural'], record['member_count']),
                         ('wait_n_multi_event', True, 3))
        self.assertFalse(record['single_backing'])
        self.assertNotIn('backing', record)
        self.assertEqual([member['member_index'] for member in record['members']], [0, 1, 2])
        self.assertTrue(all(member['shares_this_wait_state'] for member in record['members']))
        self.assertEqual((record['result_ready'], record['svc_complete'],
                          record['timer_scheduled'], record['wake_implemented']),
                         (False, False, False, False))
        self.assertEqual(record['waiting_thread_id'], 3)
        self.assertIn('no unknown TLS bytes', record['tls_policy'])
        self.assertEqual(record['blocked_context_sha256'],
                         hashlib.sha256(bytes(plan.context)).hexdigest())
        self.assertFalse(record['published_to_manager_waits'])
        json.dumps(record)
        self.assertIs(plan.context, plan.context)
        self.assertNotIn(plan.thread.thread_id, m.waits)
        with self.assertRaises(ValueError):
            wait_n_block_3ds.GroupEventWaitState(plan.thread, plan.refs, (events[0], events[0], events[2]),
                                                plan.handles, plan.context, plan.trap_pc)
        with self.assertRaises(TypeError):
            wait_n_block_3ds.GroupEventWaitState(plan.thread, plan.refs, plan.backings,
                                                plan.handles, {}, plan.trap_pc)
        with self.assertRaises(ValueError):
            wait_n_block_3ds.GroupEventWaitState(plan.thread, plan.refs, plan.backings,
                                                (refs[0].handle, refs[1].handle, 0), plan.context,
                                                plan.trap_pc)
        with self.assertRaises(ValueError):
            wait_n_block_3ds.GroupEventWaitState(plan.thread, plan.refs, plan.backings,
                                                plan.handles, plan.context, plan.trap_pc + 2)


if __name__ == '__main__':
    unittest.main()
