"""Real-model tests for the unlocked-contended APT service-mutex reacquire subset.

Fixture chain (real Kernel3DS/ThreadManager/Unicorn, generated guest bytes, no
original game): the accepted three-thread release chain runs for real (main's
single-waiter transfer, child 3 becoming the owner, its no-waiter release leaving
``priority 63`` and no owner, the child's three-event zero-ready WaitN block and
the verified main restore).  On that live state the test drives the real ARM
``svc #0x24`` reacquire trap, applies the stopped-engine transaction outside
``emu_start`` and checks the model, the actual CPU, the bounded operation record,
the observer and the rollback matrix.

No original MHXX ``.code`` runs here; host Unicorn only.
"""
from __future__ import annotations

import copy
import json
import struct
import unittest
from typing import Any, cast
from unittest import mock

from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcError

import apt_lock_3ds
import apt_mutex_3ds
import apt_mutex_reacquire_3ds as model
import apt_mutex_reacquire_boot as boot
import apt_mutex_reacquire_record as record_bound
import kernel_3ds
import test_wait_n_block_transaction as wait_n_transaction
import wait_n_block_boot

TRAP_PC = 0x100480
NEXT_PC = TRAP_PC + 4
CALLER_PC = 0x100490
WORK = 0x102100
TRAP_RAW = bytes.fromhex('240000ef')
CHECKPOINTS = ('cpu_stage_r0', 'cpu_stage_pc', 'cpu_readback', 'model_priority',
               'model_held', 'model_owner', 'model_effective', 'reschedule_staged',
               'model_lock_count', 'post_observe', 'record', 'linearization')


def fixture():
    """Accepted release + WaitN chain, then a live ARM SVC 0x24 reacquire trap on main."""
    k, runner, _refs, _events, uc = wait_n_transaction.fixture()
    manager = k.thread_manager
    assert manager is not None
    assert wait_n_block_boot.request(runner, uc, wait_n_transaction.TRAP_PC,
                                     bytes.fromhex('250000ef'), 'arm', 4)['ok']
    assert wait_n_block_boot.apply_transition(runner, uc)['ok']
    # Post-block: main is the real Running/current primary, mutex unlocked at 63.
    assert manager.current_id == manager.primary.thread_id
    k.mutex_waits = model.PROFILE
    backend = k.service_registry['APT:A'].transport.server_backend
    handles = k.handles
    assert isinstance(backend, kernel_3ds.APTServerService) and handles is not None
    backing = backend.lock
    assert isinstance(backing, apt_lock_3ds.ServiceMutexBacking)
    ref = next(ref for ref in handles.objects.values()
               if isinstance(ref, apt_lock_3ds.ServiceMutexRef) and ref.backing is backing)
    uc.mem_write(TRAP_PC, TRAP_RAW)
    uc.mem_write(NEXT_PC, bytes.fromhex(model.CONTINUATION_RAW))
    uc.mem_write(CALLER_PC, struct.pack('<II', 0xE1A00000, 0xEF00007F))  # mov r0,r0 ; svc #0x7f
    uc.ctl_remove_cache(TRAP_PC, TRAP_PC + 0x40)
    for reg, value in ((arm.UC_ARM_REG_R0, ref.handle), (arm.UC_ARM_REG_R2, model.INFINITE_TIMEOUT),
                       (arm.UC_ARM_REG_R3, model.INFINITE_TIMEOUT), (arm.UC_ARM_REG_PC, TRAP_PC),
                       (arm.UC_ARM_REG_LR, CALLER_PC), (arm.UC_ARM_REG_R5, WORK)):
        uc.reg_write(reg, value)
    uc.reg_write(arm.UC_ARM_REG_CPSR, uc.reg_read(arm.UC_ARM_REG_CPSR) & ~0x20)
    runner.stopped = False
    # The accepted WaitN transaction registered its own two-hook observer for main's
    # own SVC14 return; this fixture re-uses that main context for a different
    # continuation, so close it explicitly (test-only setup, no model/CPU effect).
    for binding in wait_n_block_boot._BINDINGS.get(runner, ()):
        binding['closed'] = True
    return k, runner, uc, backing, ref.handle


def fingerprint(k, runner):
    manager = k.thread_manager
    handles = k.handles
    assert manager is not None and handles is not None
    uc = runner.uc
    backend = k.service_registry['APT:A'].transport.server_backend
    assert isinstance(backend, kernel_3ds.APTServerService)
    backing = backend.lock
    assert isinstance(backing, apt_lock_3ds.ServiceMutexBacking)
    return {
        'architecture': boot.architecture_snapshot(uc),
        'mutex': (id(backing),
                  id(backing.holding_owner) if backing.holding_owner is not None else None,
                  backing.recursion, backing.priority, backing.guest_refs,
                  backing.service_owned, backing.destroyed, tuple(backing.waiters)),
        'held': (id(manager.primary.held_mutexes), set(manager.primary.held_mutexes)),
        'pending': (id(manager.primary.pending_mutexes), set(manager.primary.pending_mutexes)),
        'status': dict(manager.status),
        'priorities': dict(manager.priorities),
        'nominal': dict(manager.nominal_priorities),
        'contexts': {tid: (id(ctx), bytes(ctx)) for tid, ctx in manager.contexts.items()},
        'waits': {tid: id(wait) for tid, wait in manager.waits.items()},
        'handles': json.dumps(handles.as_record(), sort_keys=True),
        'tls': {tid: boot._sha(uc.mem_read(thread.slot_base, thread.slot_size))
                for tid, thread in manager.threads.items()},
        'records': len(getattr(runner, 'apt_mutex_reacquire_operations', ())),
        'current': manager.current_id,
        'kernel_thread': id(k.thread_state),
        'exclusive': (manager.exclusive_generation, dict(manager.exclusive)),
        'graded_stop': (runner.stopped, runner.stop_category),
        'observers': boot.binding_count(runner),
    }


def request(runner, uc):
    return boot.request(runner, uc, TRAP_PC, TRAP_RAW, 'arm', 4)


def apply(runner, uc):
    return boot.apply_transition(runner, uc)


class PrepareTests(unittest.TestCase):
    def test_exact_shape_is_admitted_read_only(self):
        k, runner, uc, backing, handle = fixture()
        before = fingerprint(k, runner)
        plan = model.prepare(k, handle, model.INFINITE_TIMEOUT, model.INFINITE_TIMEOUT, 'arm', 4,
                             {'pc': TRAP_PC, 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 4,
                              'next_raw_hex': model.CONTINUATION_RAW,
                              'architecture': boot.architecture_snapshot(uc)})
        self.assertTrue(plan['ok'], plan)
        self.assertEqual(before, fingerprint(k, runner))
        self.assertIs(plan['backing'], backing)
        manager = k.thread_manager
        assert manager is not None
        self.assertIs(plan['thread'], manager.primary)
        self.assertEqual((plan['mutex_priority_before'], plan['mutex_priority_after']), (63, 48))
        self.assertEqual((plan['recursion_before'], plan['recursion_after']), (0, 1))
        self.assertEqual((plan['effective_before'], plan['effective_after']), (48, 48))
        # SOURCE ORDER metadata: step 1 (priority = current_priority 48) runs BEFORE
        # held_mutexes.insert, so Thread::UpdatePriority observes the mutex at 48.
        # The stale pre-Acquire 63 is kept only in its own field.
        self.assertEqual(plan['decision']['held_mutex_priorities'], [48])
        self.assertEqual(plan['decision']['pre_mutex_priority'], 63)
        self.assertEqual(plan['decision']['current_priority_at_acquire'], 48)
        self.assertEqual(plan['decision']['held_mutex_priorities'],
                         [plan['decision']['current_priority_at_acquire']])
        self.assertNotEqual(plan['decision']['held_mutex_priorities'],
                            [plan['decision']['pre_mutex_priority']])
        self.assertIn('priority = thread->current_priority',
                      plan['decision']['held_priority_source'])
        self.assertEqual(plan['record']['expected_delta']['update_priority_sees'], [48])
        self.assertEqual(plan['decision']['other_ready_thread_ids'], [])
        self.assertEqual(plan['decision']['selected_thread_id'], plan['thread'].thread_id)
        self.assertFalse(plan['decision']['context_switch'])
        self.assertEqual(plan['decision']['staged_before'], 'lock_count increment')
        self.assertEqual(sorted(plan['peers']), ['2', '3'])
        self.assertEqual({peer['wait_kind'] for peer in plan['peers'].values()},
                         {'sm_notification_semaphore', 'wait_n_multi_event'})
        group = next(peer for peer in plan['peers'].values()
                     if peer['wait_kind'] == 'wait_n_multi_event')
        self.assertEqual(group['member_count'], 3)
        self.assertEqual(group['retentions'], [1, 1, 1])
        self.assertTrue(group['all_unsignaled'])
        self.assertEqual(group['reverse_indices'],
                         {str(index): [group['thread_id']] for index in range(3)})
        self.assertEqual([m['member_index'] for m in group['members']], [0, 1, 2])
        self.assertNotIn('backing', group)  # no single-backing assumption
        record = plan['record']
        self.assertEqual(record['kind'], model.KIND)
        self.assertNotIn('wait_n_block_record/2', json.dumps(record))
        self.assertEqual(record['previous_release_provenance'],
                         model.PROVENANCE)
        self.assertIn('No mutable release/wait history JSON', record['previous_release_provenance'])
        self.assertNotIn('release_transactions', json.dumps(record))
        for flag in ('result_ready', 'svc_complete', 'timer_scheduled', 'wake_implemented',
                     'guest_memory_written', 'context_switch'):
            self.assertIs(record[flag], False)
        json.dumps(record)

    def test_old_first_acquire_route_and_guarded_profiles(self):
        # The first Acquire (priority None) stays owned by the accepted old module, also
        # for the new profile (explicit superset), and the old profiles keep refusing 63.
        from test_apt_mutex import fixture as first_fixture
        k, handle = first_fixture()
        k.mutex_waits = model.PROFILE
        self.assertTrue(apt_mutex_3ds.prepare(k, handle, model.INFINITE_TIMEOUT,
                                              model.INFINITE_TIMEOUT)['ok'])
        k, runner, uc, _backing, handle = fixture()
        trap = {'pc': TRAP_PC, 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 4,
                'next_raw_hex': model.CONTINUATION_RAW,
                'architecture': boot.architecture_snapshot(uc)}
        for profile in ('none', 'apt-unlocked', 'apt-unlocked-and-contended'):
            with self.subTest(profile=profile):
                k.mutex_waits = profile
                before = fingerprint(k, runner)
                plan = model.prepare(k, handle, model.INFINITE_TIMEOUT,
                                     model.INFINITE_TIMEOUT, 'arm', 4, trap)
                self.assertFalse(plan['ok'])
                self.assertEqual(plan['reason'], 'mutex_wait_profile_disabled')
                self.assertEqual(before, fingerprint(k, runner))
        k.mutex_waits = model.PROFILE
        # ...and the old first-only module still refuses this live 63 shape unchanged.
        self.assertEqual(apt_mutex_3ds.prepare(k, handle, model.INFINITE_TIMEOUT,
                                               model.INFINITE_TIMEOUT)['reason'],
                         'mutex_not_first_unlocked_acquire')

    def test_refusal_matrix_leaves_every_object_and_register_untouched(self):
        variants = ('recursion', 'priority', 'owner', 'refs', 'waiters', 'held', 'timeout',
                    'thumb', 'next_raw', 'ready', 'signaled', 'semaphore_count',
                    'unknown_peer', 'duplicate_unknown_thread', 'app_mutex_kind',
                    'non_primary', 'several_held')
        expected = {
            'recursion': 'mutex_not_unlocked', 'priority': 'unsupported_mutex_priority',
            'owner': 'mutex_not_unlocked', 'refs': 'invalid_guest_reference_count',
            'waiters': 'mutex_has_a_waiter', 'held': 'primary_holds_or_pends_a_mutex',
            'timeout': 'unsupported_mutex_wait_mode_or_timeout',
            'thumb': 'invalid_live_trap', 'next_raw': 'invalid_reacquire_trap',
            'ready': 'unsupported_ready_competition',
            'signaled': 'group_member_signaled_or_destroyed',
            'semaphore_count': 'missing_or_live_notification_semaphore',
            'unknown_peer': 'unknown_peer_wait_kind',
            'duplicate_unknown_thread': 'inconsistent_scheduler_tables',
            'app_mutex_kind': 'not_current_service_mutex_ref',
            'non_primary': 'mutex_wait_not_owned_running_primary',
            'several_held': 'primary_holds_or_pends_a_mutex',
        }
        self.assertEqual(set(expected), set(variants))
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, uc, backing, handle = fixture()
                manager = k.thread_manager
                assert manager is not None
                group_peer_id = next(tid for tid, wait in manager.waits.items()
                                     if getattr(wait, 'wait_kind', None) == 'wait_n_multi_event')
                group_state = manager.waits[group_peer_id]
                low, high, next_raw = model.INFINITE_TIMEOUT, model.INFINITE_TIMEOUT, model.CONTINUATION_RAW
                if variant == 'recursion':
                    backing.recursion = 1
                elif variant == 'priority':
                    backing.priority = 48
                elif variant == 'owner':
                    backing.holding_owner = manager.primary
                elif variant == 'refs':
                    backing.guest_refs += 1
                elif variant == 'waiters':
                    backing.waiters = (manager.primary,)
                elif variant == 'held':
                    manager.primary.held_mutexes.add(backing)
                elif variant == 'several_held':
                    manager.primary.held_mutexes.update(
                        {backing, apt_lock_3ds.ServiceMutexBacking()})
                elif variant == 'non_primary':
                    k.thread_state = manager.threads[2]
                    manager.current_id = 2
                    manager.status[2] = 'Running'
                    manager.status[manager.primary.thread_id] = 'WaitSynchAny'
                elif variant == 'timeout':
                    low = 0
                elif variant == 'thumb':
                    uc.reg_write(arm.UC_ARM_REG_CPSR,
                                 uc.reg_read(arm.UC_ARM_REG_CPSR) | 0x20)
                elif variant == 'next_raw':
                    next_raw = '00000000'
                elif variant == 'ready':
                    manager.status[group_peer_id] = 'Ready'
                elif variant == 'signaled':
                    group_state.backings[0].signaled = True
                elif variant == 'semaphore_count':
                    service = k.srv_service()
                    assert service is not None and k.process_identity is not None
                    registry = service.notification_registry
                    assert registry is not None
                    registry.records[k.process_identity.pid].semaphore.count = 1
                elif variant == 'unknown_peer':
                    manager.waits[group_peer_id] = object()
                elif variant == 'duplicate_unknown_thread':
                    manager.nominal_priorities[99] = 20
                architecture = boot.architecture_snapshot(uc)
                if variant == 'app_mutex_kind':
                    from test_mutex_3ds import create
                    # A general (App) MutexRef is not the APT service-mutex backing.
                    handle = create(k)['handle']
                    architecture = copy.deepcopy(architecture)
                    architecture['gpr']['r0'] = handle
                before = fingerprint(k, runner)
                plan = model.prepare(k, handle, low, high, 'arm', 4,
                                     {'pc': TRAP_PC, 'raw_hex': model.TRAP_RAW, 'mode': 'arm',
                                      'size': 4, 'next_raw_hex': next_raw,
                                      'architecture': architecture})
                self.assertFalse(plan['ok'], (variant, plan))
                self.assertEqual(plan['reason'], expected[variant], variant)
                self.assertEqual(before, fingerprint(k, runner), variant)


class TransactionTests(unittest.TestCase):
    def _commit(self):
        k, runner, uc, backing, _handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        outcome = apply(runner, uc)
        self.assertTrue(outcome['ok'], outcome)
        return k, runner, uc, backing, outcome['record']

    def test_commit_applies_the_exact_source_shape_and_real_cpu_return(self):
        k, runner, uc, backing, record = self._commit()
        manager = k.thread_manager
        assert manager is not None
        self.assertIs(backing.holding_owner, manager.primary)
        self.assertIn(backing, manager.primary.held_mutexes)
        self.assertEqual((backing.recursion, backing.priority), (1, 48))
        self.assertEqual(manager.priorities[manager.primary.thread_id], 48)
        self.assertEqual(manager.nominal_priorities[manager.primary.thread_id], 48)
        self.assertEqual(manager.current_id, manager.primary.thread_id)
        self.assertEqual(manager.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
        self.assertEqual((uc.reg_read(arm.UC_ARM_REG_R0), uc.reg_read(arm.UC_ARM_REG_PC)),
                         (0, NEXT_PC))
        self.assertEqual(record['result'], 0)
        self.assertFalse(record['context_switch'] or record['wake_performed']
                         or record['timer_created'] or record['wait_created']
                         or record['guest_memory_written'] or record['tls_bytes_written'])
        self.assertEqual(record['mutation']['mutex_priority'], [63, 48])
        self.assertEqual(record['mutation']['owner_thread_id'], [None, 1])
        self.assertEqual(record['source_order'], list(model.SOURCE_ORDER))
        decision = record['priority_reschedule']
        self.assertTrue(decision['requested'])
        self.assertEqual(decision['effective_before'], 48)
        self.assertEqual(decision['effective_after'], 48)
        # What UpdatePriority saw is the value Acquire wrote (48), not the stale 63.
        self.assertEqual(decision['held_mutex_priorities'], [48])
        self.assertEqual(decision['pre_mutex_priority'], 63)
        self.assertEqual(decision['current_priority_at_acquire'], 48)
        self.assertEqual(decision['other_ready_thread_ids'], [])
        self.assertFalse(decision['context_switch'])
        checks = record['boundary_checks']
        self.assertTrue(all(value for key, value in checks.items()
                            if key not in ('stable_components',)), checks)
        self.assertTrue(all(checks['stable_components'].values()))
        self.assertEqual(record['peers']['2']['semaphore_count'], 0)
        group = record['peers']['3']
        self.assertEqual((group['member_count'], group['retentions'], group['all_unsignaled']),
                         (3, [1, 1, 1], True))
        self.assertEqual(len(boot._OBSERVERS[runner]), 1)
        self.assertEqual(boot.binding_count(runner), 1)

    def test_operation_record_is_bounded_deduplicated_and_self_verifying(self):
        _k, runner, uc, _backing, record = self._commit()
        self.assertEqual(record['record_schema'], record_bound.RECORD_SCHEMA)
        self.assertEqual(record['operation_index'], 0)
        self.assertNotIn('wait_n_block_record/2', json.dumps(record))
        self.assertNotIn('wait_n_block', json.dumps(record))
        self.assertLess(record_bound.record_bytes(record), record_bound.MAX_RECORD_BYTES)
        self.assertTrue(record_bound.within_commit_bound(record))
        verified = record_bound.verify_operation(record)
        self.assertTrue(verified['ok'], verified)
        expanded = record_bound.expand_final(record)
        self.assertTrue(expanded['ok'], expanded['reason'])
        self.assertEqual(expanded['final']['observations']['records'],
                         record['boundary_post']['observations']['records'] + 1)
        self.assertEqual(expanded['final']['cpu_architecture'], record['final_cpu'])
        self.assertEqual(record['final_cpu'], boot.architecture_snapshot(uc))
        # The fresh final read is independently recomputable from the stored values.
        parts = record['boundary_final']['parts_sha256']
        self.assertEqual(parts['scheduler'], record_bound.canonical_sha256(
            expanded['final']['scheduler']))
        self.assertEqual(record['boundary_final']['sha256'],
                         record_bound.canonical_sha256(expanded['final']))
        # Tampering with a post part without re-deriving the digests is refused.
        tampered = copy.deepcopy(record)
        tampered['boundary_post']['scheduler']['current_id'] = 99
        self.assertFalse(record_bound.verify_operation(tampered)['ok'])
        tampered = copy.deepcopy(record)
        tampered['boundary_final']['delta']['observations']['records'] += 1
        self.assertFalse(record_bound.expand_final(tampered)['ok'])
        # JSON-safe: no UC/context/token/object repr anywhere.
        def walk(value):
            if isinstance(value, dict):
                return all(walk(item) for item in value.values())
            if isinstance(value, (list, tuple)):
                return all(walk(item) for item in value)
            return value is None or type(value) in (bool, int, str, float)
        self.assertTrue(walk(record))
        report = boot.record(runner)
        assert report is not None
        self.assertEqual(report['operation_count'], 1)
        self.assertEqual(report['capacity'], record_bound.OPERATION_CAPACITY)
        json.dumps(report)

    def test_fault_matrix_rolls_back_every_checkpoint(self):
        for point in CHECKPOINTS:
            with self.subTest(point=point):
                k, runner, uc, _backing, _handle = fixture()
                self.assertTrue(request(runner, uc)['ok'])
                before = fingerprint(k, runner)

                def fault(name, expected=point):
                    if name == expected:
                        raise RuntimeError('injected ' + expected)

                with mock.patch.object(boot, '_checkpoint', side_effect=fault):
                    outcome = apply(runner, uc)
                self.assertEqual(outcome['reason'],
                                 'apt_mutex_reacquire_transaction_rolled_back', outcome)
                self.assertTrue(outcome['restoration_confirmed'])
                self.assertIs(outcome['transaction_committed'], False)
                self.assertTrue(outcome['terminal'])
                self.assertFalse(outcome['guest_resumed'])
                self.assertFalse(outcome['context_restore_attempted'])
                self.assertEqual(before, fingerprint(k, runner))
                self.assertEqual(len(getattr(runner, 'apt_mutex_reacquire_operations', ())), 0)
                self.assertEqual(boot.binding_count(runner), 0)

    def test_real_cpu_wrong_and_partial_writes_are_really_rolled_back(self):
        variants = ('r0_wrong', 'r0_raise', 'pc_wrong', 'pc_raise')
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, uc, _backing, _handle = fixture()
                self.assertTrue(request(runner, uc)['ok'])
                before = fingerprint(k, runner)
                real_write = uc.reg_write

                def bad_write(reg, value, variant=variant, real=real_write):
                    if variant == 'r0_wrong' and reg == arm.UC_ARM_REG_R0 and value == 0:
                        return real(reg, 0x777)
                    if variant == 'r0_raise' and reg == arm.UC_ARM_REG_R0 and value == 0:
                        raise UcError(7)
                    if variant == 'pc_wrong' and reg == arm.UC_ARM_REG_PC and value == NEXT_PC:
                        return real(reg, NEXT_PC + 8)
                    if variant == 'pc_raise' and reg == arm.UC_ARM_REG_PC and value == NEXT_PC:
                        raise UcError(7)
                    return real(reg, value)

                with mock.patch.object(uc, 'reg_write', side_effect=bad_write):
                    outcome = apply(runner, uc)
                self.assertEqual(outcome['reason'],
                                 'apt_mutex_reacquire_transaction_rolled_back', outcome)
                self.assertTrue(outcome['restoration_confirmed'])
                self.assertIs(outcome['transaction_committed'], False)
                self.assertFalse(outcome['context_restore_attempted'])
                self.assertEqual(before, fingerprint(k, runner))

    def test_secret_cpu_damage_is_restored_and_leaves_the_guard_untrusted(self):
        k, runner, uc, _backing, _handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        before = fingerprint(k, runner)

        def damage(name):
            if name == 'model_priority':
                uc.reg_write(arm.UC_ARM_REG_R7, 0xBAD)
                raise RuntimeError('model stage secretly changed the CPU')

        with mock.patch.object(boot, '_checkpoint', side_effect=damage):
            outcome = apply(runner, uc)
        self.assertEqual(outcome['reason'], 'apt_mutex_reacquire_transaction_rolled_back',
                         outcome)
        self.assertTrue(outcome['context_restore_attempted'])
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(outcome['cpu_state'], 'verified_restored')
        now = fingerprint(k, runner)
        self.assertEqual(now['architecture'], before['architecture'])
        generation, guard = now['exclusive']
        self.assertEqual(generation, before['exclusive'][0] + 1)
        self.assertFalse(guard['trusted'])
        self.assertIn('context restore attempted', guard['reason'])
        for key in now:
            if key in ('exclusive', 'architecture'):
                continue
            self.assertEqual(now[key], before[key], key)

    def test_unconfirmed_rollback_is_terminal_unknown_and_never_continues(self):
        _k, runner, uc, _backing, _handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])

        def fault(name):
            if name == 'model_held':
                raise RuntimeError('injected model failure')

        with (mock.patch.object(boot, '_checkpoint', side_effect=fault),
              mock.patch.object(boot, '_restore_cpu',
                                return_value=(False, 'restore_failed', True, 'injected cpu failure'))):
            outcome = apply(runner, uc)
        self.assertEqual(outcome['reason'],
                         'apt_mutex_reacquire_transaction_rollback_failed')
        self.assertIs(outcome['transaction_committed'], None)
        self.assertTrue(outcome['terminal'])
        self.assertTrue(outcome['model_restored'])
        self.assertFalse(outcome['cpu_restored'])
        self.assertFalse(outcome['guest_resumed'])
        self.assertEqual(outcome['cpu_error'], 'injected cpu failure')
        self.assertEqual(len(getattr(runner, 'apt_mutex_reacquire_operations', ())), 0)

    def test_capacity_and_record_bound_roll_back_instead_of_publishing(self):
        # Operation-list capacity: the caller-provided bounded list is already full.
        k, runner, uc, _backing, _handle = fixture()
        cast(Any, runner).apt_mutex_reacquire_operations = [{} for _ in
                                                           range(record_bound.OPERATION_CAPACITY)]
        self.assertTrue(request(runner, uc)['ok'])
        before = fingerprint(k, runner)
        outcome = apply(runner, uc)
        self.assertEqual(outcome['reason'], 'apt_mutex_reacquire_transaction_rolled_back')
        self.assertEqual(len(runner.apt_mutex_reacquire_operations),
                         record_bound.OPERATION_CAPACITY)
        self.assertEqual(before, fingerprint(k, runner))
        # Record size bound: a tiny cap refuses the commit and restores everything.
        k, runner, uc, _backing, _handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        before = fingerprint(k, runner)
        with mock.patch.object(record_bound, 'MAX_RECORD_BYTES', 1024):
            outcome = apply(runner, uc)
        self.assertEqual(outcome['reason'], 'apt_mutex_reacquire_transaction_rolled_back')
        self.assertEqual(len(getattr(runner, 'apt_mutex_reacquire_operations', ())), 0)
        self.assertEqual(before, fingerprint(k, runner))

    def test_post_append_fault_withdraws_the_record_and_restores_the_cpu(self):
        k, runner, uc, backing, _handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        before = fingerprint(k, runner)

        def corrupt(name):
            if name == 'linearization':
                records = runner.apt_mutex_reacquire_operations
                records[-1]['boundary_post']['scheduler']['current_id'] = 99
                raise RuntimeError('late final-record failure')

        with mock.patch.object(boot, '_checkpoint', side_effect=corrupt):
            outcome = apply(runner, uc)
        self.assertEqual(outcome['reason'], 'apt_mutex_reacquire_transaction_rolled_back')
        self.assertEqual(len(getattr(runner, 'apt_mutex_reacquire_operations', ())), 0)
        self.assertEqual((backing.holding_owner, backing.recursion, backing.priority),
                         (None, 0, 63))
        self.assertEqual(before, fingerprint(k, runner))

    def test_stale_and_foreign_plans_are_refused_before_any_write(self):
        variants = ('missing_pending', 'foreign_uc', 'mutex_priority', 'live_register',
                    'next_instruction')
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, uc, backing, _handle = fixture()
                self.assertTrue(request(runner, uc)['ok'])
                target = uc
                if variant == 'missing_pending':
                    cast(Any, runner)._pending_mutex_reacquire = None
                elif variant == 'foreign_uc':
                    target = Uc(UC_ARCH_ARM, UC_MODE_ARM)
                elif variant == 'mutex_priority':
                    backing.priority = 48
                elif variant == 'live_register':
                    uc.reg_write(arm.UC_ARM_REG_R7, 0x1234)
                else:
                    uc.mem_write(NEXT_PC, b'\x00\x00\x00\x00')
                    uc.ctl_remove_cache(NEXT_PC, NEXT_PC + 4)
                before = fingerprint(k, runner)
                outcome = boot.apply_transition(runner, target if target is not None else uc)
                self.assertFalse(outcome['ok'], outcome)
                self.assertIn(outcome['reason'],
                              ('invalid_mutex_reacquire_plan', 'stale_plan', 'invalid_live_trap'))
                self.assertFalse(outcome['guest_resumed'])
                self.assertEqual(before, fingerprint(k, runner))


class ObserverTests(unittest.TestCase):
    def _committed(self):
        k, runner, uc, backing, _handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        outcome = apply(runner, uc)
        self.assertTrue(outcome['ok'], outcome)
        return k, runner, uc, outcome['record'], backing

    def test_first_hook_alone_never_claims_execution_and_budget_truncation_stays_incomplete(self):
        _k, runner, uc, record, _backing = self._committed()
        observer = record['observers'][0]
        self.assertEqual(observer['expected_initial_pc'], NEXT_PC)
        self.assertEqual(observer['expected_initial_raw_hex'], model.CONTINUATION_RAW)
        boot.observe(runner, uc, NEXT_PC, 4)
        self.assertEqual(len(observer['instructions']), 1)
        self.assertEqual(observer['instructions'][0]['raw_hex'], model.CONTINUATION_RAW)
        self.assertEqual(observer['instructions'][0]['frozen_lr'], CALLER_PC)
        self.assertEqual(observer['instructions'][0]['frozen_next_pc'], CALLER_PC)
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
        # A budget stop before the next hook must leave that honest state intact.
        runner.stopped = True
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
        json.dumps(record)

    def test_native_bx_then_frozen_lr_caller_witness(self):
        _k, runner, uc, record, _backing = self._committed()
        observer = record['observers'][0]
        # Real engine execution of the guest's own ARM bx lr at trap+4.
        uc.emu_start(NEXT_PC, 0, 0, 1)
        self.assertFalse(runner.stopped, runner.stop_detail)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_PC), CALLER_PC)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_LR), CALLER_PC)  # bx does not change LR
        # The next code hook (the caller) completes the two-instruction witness.
        uc.emu_start(CALLER_PC, 0, 0, 1)
        self.assertFalse(runner.stopped, runner.stop_detail)
        self.assertEqual(len(observer['instructions']), 2)
        self.assertEqual(observer['instructions'][1]['pc'], CALLER_PC)
        self.assertEqual(observer['instructions'][1]['raw_hex'], '0000a0e1')
        self.assertTrue(observer['instructions'][1]['source_bytes_exact'])
        self.assertGreater(observer['instructions'][1]['hook_count'],
                           observer['instructions'][0]['hook_count'])
        self.assertTrue(observer['instructions'][1]['before']['gpr']['lr'] == CALLER_PC)
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertTrue(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['instructions'][0]['next_readback']['gpr']['pc'], CALLER_PC)
        self.assertEqual(boot.binding_count(runner), 0)

    def test_observer_identity_mismatch_is_a_committed_terminal_stop(self):
        variants = ('foreign_thread', 'tls', 'kernel')
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, uc, record, backing = self._committed()
                manager = k.thread_manager
                assert manager is not None
                if variant == 'foreign_thread':
                    manager.current_id = manager.threads[2].thread_id
                elif variant == 'tls':
                    uc.cpr_write(15, 0, 13, 0, 3, 0, False,
                                 manager.primary.slot_base + 0x200)
                else:
                    runner.kernel = None
                boot.observe(runner, uc, NEXT_PC, 4)
                self.assertTrue(runner.stopped)
                self.assertEqual(runner.stop_category,
                                 'apt_mutex_reacquire_observer_identity_mismatch')
                self.assertIs(runner.stop_detail['transaction_committed'], True)
                self.assertFalse(runner.stop_detail['guest_continued'])
                self.assertEqual(record['observers'][0]['native_execution_witness'],
                                 'incomplete_not_witnessed')
                # No rollback was invented: the model keeps the committed reacquire.
                self.assertIs(backing.holding_owner, manager.primary)
                self.assertEqual((backing.recursion, backing.priority), (1, 48))
                self.assertEqual(record['mutation']['owner_thread_id'], [None, 1])

    def test_prospective_observer_capacity_refusal_is_bounded_and_committed(self):
        k, runner, uc, record, backing = self._committed()
        latched = record_bound.record_bytes(record)
        with mock.patch.object(record_bound, 'MAX_RECORD_BYTES',
                               latched + record_bound.OBSERVER_HEADROOM_BYTES + 1):
            boot.observe(runner, uc, NEXT_PC, 4)
        self.assertTrue(runner.stopped)
        self.assertEqual(runner.stop_category,
                         'apt_mutex_reacquire_observer_record_capacity')
        self.assertIs(runner.stop_detail['transaction_committed'], True)
        self.assertFalse(runner.stop_detail['guest_continued'])
        observer = record['observers'][0]
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'],
                         'incomplete_not_witnessed')
        refusal = observer['capacity_refusal']
        self.assertFalse(refusal['appended'])
        self.assertFalse(refusal['record_complete'])
        self.assertGreater(refusal['projected_bytes_with_append'], latched)
        manager = k.thread_manager
        assert manager is not None
        self.assertIs(backing.holding_owner, manager.primary)


class StrongRootBindingTests(unittest.TestCase):
    """A plan must keep THE SAME live objects: same-valued clones are stale, never rebound."""

    def _pending(self):
        k, runner, uc, backing, handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        pending = cast(Any, runner)._pending_mutex_reacquire
        self.assertIsInstance(pending, dict)
        plan = pending['plan']
        return k, runner, uc, backing, handle, plan

    @staticmethod
    def _group_tid(manager):
        return next(tid for tid, wait in manager.waits.items()
                    if getattr(wait, 'wait_kind', None) == 'wait_n_multi_event')

    def test_request_binds_only_actual_live_objects(self):
        k, runner, uc, backing, _handle, plan = self._pending()
        manager = k.thread_manager
        handles = k.handles
        assert manager is not None and handles is not None
        assert k.process_identity is not None
        entry = k.service_registry['APT:A']
        transport = entry.transport
        backend = transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService)
        service = k.srv_service()
        assert service is not None and service.notification_registry is not None
        registry = service.notification_registry
        bindings = plan['bindings']
        self.assertIs(bindings['kernel'], k)
        self.assertIs(bindings['manager'], manager)
        self.assertIs(bindings['primary'], manager.primary)
        self.assertIs(bindings['handles'], handles)
        self.assertIs(bindings['handles_objects'], handles.objects)
        self.assertIs(bindings['entry'], entry)
        self.assertIs(bindings['transport'], transport)
        self.assertIs(bindings['backend'], backend)
        self.assertIs(bindings['backend_lock'], backing)
        self.assertIs(bindings['process'], k.process_identity)
        self.assertIs(bindings['mutex_ref'], plan['ref'])
        self.assertIs(bindings['mutex_ref_backing'], backing)
        self.assertIs(bindings['mutex_backing'], backing)
        self.assertIs(bindings['uc'], uc)
        self.assertIs(bindings['runner'], runner)
        for name in ('threads', 'status', 'priorities', 'nominal_priorities', 'waits',
                     'contexts', 'backing_waiters'):
            self.assertIs(bindings['containers'][name], getattr(manager, name), name)
        group_tid = self._group_tid(manager)
        group = bindings['peers'][group_tid]
        self.assertIs(group['thread'], manager.threads[group_tid])
        self.assertIs(group['wait'], manager.waits[group_tid])
        self.assertIs(group['context'], manager.contexts[group_tid])
        self.assertEqual(len(group['backings']), 3)
        state = manager.waits[group_tid]
        for index, (ref, back) in enumerate(zip(state.refs, state.backings, strict=True)):
            self.assertIs(group['refs'][index], ref)
            self.assertIs(group['backings'][index], back)
        for backing_item, container in group['reverse']:
            self.assertIs(container, manager.backing_waiters[backing_item])
        sm_tid = next(tid for tid in bindings['peers'] if tid != group_tid)
        sm = bindings['peers'][sm_tid]
        self.assertIs(sm['wait'], manager.waits[sm_tid])
        self.assertIs(sm['backings'][0], registry.records[k.process_identity.pid].semaphore)
        self.assertEqual(plan['known_model']['kind'], model.KIND)
        self.assertEqual(plan['known_model']['priority'], 63)
        self.assertNotIn('bindings', json.dumps(plan['record']))
        self.assertNotIn('known_model', json.dumps(plan['record']))

    def _substitutions(self, k, runner, uc, backing):
        manager = k.thread_manager
        handles = k.handles
        assert manager is not None and handles is not None
        entry = k.service_registry['APT:A']
        transport = entry.transport
        backend = transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService)
        group_tid = self._group_tid(manager)

        def replace_peer_context():
            state = manager.waits[group_tid]
            clone = uc.context_save()
            manager.contexts[group_tid] = clone
            state.context = clone

        def replace_inner_reverse():
            semaphore = manager.waits[next(tid for tid in manager.waits
                                           if tid != group_tid)].backing
            manager.backing_waiters[semaphore] = dict(manager.backing_waiters[semaphore])

        return {
            'kernel_clone': lambda: setattr(runner, 'kernel', copy.copy(k)),
            'namespace_container': lambda: setattr(handles, 'objects',
                                                   dict(handles.objects)),
            'handles_clone': lambda: setattr(k, 'handles', copy.copy(handles)),
            'service_registry_container': lambda: setattr(k, 'service_registry',
                                                          dict(k.service_registry)),
            'backend_clone': lambda: setattr(transport, 'server_backend',
                                             copy.copy(backend)),
            'backend_lock_clone': lambda: setattr(backend, 'lock', copy.copy(backing)),
            'mutex_ref_backing_clone': lambda: setattr(manager, 'deferred_ref_marker', None)
            if False else setattr(next(ref for ref in handles.objects.values()
                                      if isinstance(ref, apt_lock_3ds.ServiceMutexRef)),
                                  'backing', copy.copy(backing)),
            'graph_container': lambda: setattr(manager, 'backing_waiters',
                                               dict(manager.backing_waiters)),
            'inner_reverse': replace_inner_reverse,
            'waits_container': lambda: setattr(manager, 'waits', dict(manager.waits)),
            'status_container': lambda: setattr(manager, 'status', dict(manager.status)),
            'peer_context': replace_peer_context,
            'slot_geometry': lambda: setattr(manager.primary, 'slot_index',
                                             manager.primary.slot_index + 1),
        }

    def test_same_valued_substitutions_are_stale_and_publish_nothing(self):
        variants = ('kernel_clone', 'namespace_container', 'handles_clone',
                    'service_registry_container', 'backend_clone', 'backend_lock_clone',
                    'mutex_ref_backing_clone', 'graph_container', 'inner_reverse',
                    'waits_container', 'status_container', 'peer_context', 'slot_geometry')
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, uc, backing, handle, _plan = self._pending()
                trap = boot.architecture_snapshot(uc)
                self._substitutions(k, runner, uc, backing)[variant]()
                outcome = apply(runner, uc)
                self.assertFalse(outcome['ok'], (variant, outcome))
                self.assertEqual(outcome['reason'], 'stale_plan', (variant, outcome))
                self.assertIs(outcome['transaction_committed'], False)
                self.assertFalse(outcome['guest_resumed'])
                self.assertTrue(outcome.get('binding_failures') or outcome.get('detail'),
                                variant)
                self.assertTrue(all(len(item) <= 64 for item in
                                    outcome.get('binding_failures') or ()), variant)
                self.assertEqual(uc.reg_read(arm.UC_ARM_REG_R0), handle)
                self.assertEqual(uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
                self.assertEqual(boot.architecture_snapshot(uc), trap)
                self.assertEqual((backing.holding_owner, backing.recursion,
                                  backing.priority), (None, 0, 63))
                self.assertEqual(len(runner.apt_mutex_reacquire_operations), 0)
                self.assertEqual(boot.binding_count(runner), 0)

    def test_late_container_substitution_rolls_back_and_restores_original_roots(self):
        k, runner, uc, _backing, _handle, _plan = self._pending()
        manager = k.thread_manager
        assert manager is not None
        original, contents = manager.waits, dict(manager.waits)
        before = fingerprint(k, runner)

        def swap(name):
            if name == 'record':
                manager.waits = dict(manager.waits)  # equal-valued NEW container
                raise RuntimeError('late equal-valued container substitution')

        with mock.patch.object(boot, '_checkpoint', side_effect=swap):
            outcome = apply(runner, uc)
        self.assertEqual(outcome['reason'], 'apt_mutex_reacquire_transaction_rolled_back',
                         outcome)
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertIs(outcome['transaction_committed'], False)
        self.assertIs(manager.waits, original)
        self.assertEqual(manager.waits, contents)
        self.assertTrue(outcome['recovery_roots_intact'])
        self.assertEqual(before, fingerprint(k, runner))

    def test_unrestorable_late_root_swap_commits_unknown(self):
        _k, runner, uc, backing, _handle, _plan = self._pending()
        kernel = runner.kernel
        assert kernel is not None
        entry = kernel.service_registry['APT:A']
        backend = entry.transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService)

        def swap(name):
            if name == 'post_observe':
                # A root this transaction does not own/restore: the backend's lock
                # now points at an equal clone (same fields, different object).
                backend.lock = copy.copy(backing)
                raise RuntimeError('late unrestorable root swap')

        with mock.patch.object(boot, '_checkpoint', side_effect=swap):
            outcome = apply(runner, uc)
        self.assertEqual(outcome['reason'],
                         'apt_mutex_reacquire_transaction_rollback_failed', outcome)
        self.assertIsNone(outcome['transaction_committed'])
        self.assertFalse(outcome['restoration_confirmed'])
        self.assertFalse(outcome['recovery_roots_intact'])
        self.assertIn('recovery_roots=', outcome['rollback_error'])
        self.assertIn('backend_lock', outcome['rollback_error'])
        self.assertTrue(outcome['terminal'])
        self.assertFalse(outcome['guest_resumed'])
        self.assertEqual(len(runner.apt_mutex_reacquire_operations), 0)
        self.assertEqual(boot.binding_count(runner), 0)

    def test_group_retentions_use_actual_group_state_not_diagnostic_json(self):
        k, runner, uc, _backing, _handle, plan = self._pending()
        manager = k.thread_manager
        assert manager is not None
        group_tid = self._group_tid(manager)
        plan['peers'][str(group_tid)]['retentions'] = ['bogus', 'bogus', 'bogus']
        plan['peers'][str(group_tid)]['member_count'] = 99
        snapshot = boot.boundary_snapshot(runner, uc, plan)
        self.assertEqual(snapshot['scheduler']['retentions'],
                         {'0': 1, '1': 1, '2': 1})
        manager.waits[group_tid] = object()
        with self.assertRaises(RuntimeError):
            boot.boundary_snapshot(runner, uc, plan)


class RollbackContainmentTests(unittest.TestCase):
    """Rollback reads/verification must never escape or fake a restore."""

    def _late_failure(self):
        def late(name):
            if name == 'record':
                raise RuntimeError('injected late failure')
        return late

    def _assert_contained(self, outcome, token, original='injected late failure'):
        self.assertEqual(outcome['reason'],
                         'apt_mutex_reacquire_transaction_rollback_failed', outcome)
        self.assertIsNone(outcome['transaction_committed'])
        self.assertTrue(outcome['terminal'])
        self.assertFalse(outcome['guest_resumed'])
        self.assertFalse(outcome['restoration_confirmed'])
        self.assertEqual(outcome['original_error'], outcome['error'])
        self.assertIn(original, outcome['original_error'])
        self.assertIn(token, outcome['rollback_error'])
        self.assertLessEqual(len(outcome['rollback_error']), 400)
        self.assertLessEqual(len(outcome['error']), 400)

    def test_persistent_architecture_read_fault_after_post_checkpoint(self):
        _k, runner, uc, backing, handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        state = {'armed': False}
        real_snapshot = boot.architecture_snapshot

        def snap(target):
            if state['armed']:
                raise RuntimeError('persistent architecture read fault')
            return real_snapshot(target)

        def cp(name):
            if name == 'post_observe':
                state['armed'] = True
            if name == 'record':
                raise RuntimeError('injected late failure')

        with (mock.patch.object(boot, 'architecture_snapshot', side_effect=snap),
              mock.patch.object(boot, '_checkpoint', side_effect=cp)):
            outcome = apply(runner, uc)
        self._assert_contained(outcome, 'read_before=')
        self.assertIn('persistent architecture read fault', outcome['rollback_error'])
        self.assertFalse(outcome['cpu_restored'])
        self.assertTrue(outcome['model_restored'])
        self.assertEqual((backing.holding_owner, backing.recursion, backing.priority),
                         (None, 0, 63))
        self.assertEqual(len(runner.apt_mutex_reacquire_operations), 0)
        self.assertEqual(boot.binding_count(runner), 0)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_R0), handle)

    def test_rollback_stage_exceptions_are_contained(self):
        cases = {
            'restore_state': (lambda: mock.patch.object(
                boot, '_restore_state', side_effect=RuntimeError('injected restore_state')),
                'restore_state='),
            'restore_cpu': (lambda: mock.patch.object(
                boot, '_restore_cpu', side_effect=RuntimeError('injected restore_cpu')),
                'restore_cpu='),
            'recovery_confirmed': (lambda: mock.patch.object(
                boot, '_recovery_confirmed', side_effect=RuntimeError('injected verify')),
                'recovery_verify='),
        }
        for name, (patcher, token) in cases.items():
            with self.subTest(case=name):
                _k, runner, uc, _backing, _handle = fixture()
                self.assertTrue(request(runner, uc)['ok'])
                with (mock.patch.object(boot, '_checkpoint', side_effect=self._late_failure()),
                      patcher()):
                    outcome = apply(runner, uc)
                self._assert_contained(outcome, token)
                self.assertEqual(len(runner.apt_mutex_reacquire_operations), 0)
                self.assertEqual(boot.binding_count(runner), 0)

    def test_recovery_boundary_read_fault_is_contained(self):
        _k, runner, uc, _backing, _handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        real_boundary = boot.boundary_snapshot
        calls = {'count': 0}

        def flaky(runner_, uc_, plan_):
            calls['count'] += 1
            if calls['count'] >= 3:  # pre, post ok; the recovery read raises
                raise RuntimeError('recovery boundary read fault')
            return real_boundary(runner_, uc_, plan_)

        with (mock.patch.object(boot, '_checkpoint', side_effect=self._late_failure()),
              mock.patch.object(boot, 'boundary_snapshot', side_effect=flaky)):
            outcome = apply(runner, uc)
        self._assert_contained(outcome, 'recovery_verify=')
        self.assertIsNone(outcome['boundary_post_after_rollback'])
        self.assertEqual(len(runner.apt_mutex_reacquire_operations), 0)
        self.assertEqual(boot.binding_count(runner), 0)

    def test_precommit_observation_failure_is_committed_false(self):
        _k, runner, uc, backing, handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        with mock.patch.object(boot, 'boundary_snapshot',
                               side_effect=RuntimeError('precommit observation fault')):
            outcome = apply(runner, uc)
        self.assertEqual(outcome['reason'],
                         'apt_mutex_reacquire_precommit_observation_failed')
        self.assertIs(outcome['transaction_committed'], False)
        self.assertFalse(outcome['guest_resumed'])
        self.assertTrue(outcome['terminal'])
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_R0), handle)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_PC), TRAP_PC)
        self.assertEqual((backing.holding_owner, backing.recursion, backing.priority),
                         (None, 0, 63))
        self.assertEqual(len(runner.apt_mutex_reacquire_operations), 0)


def _pad_record_to(record, target_bytes):
    """Test-only exact padding: JSON size grows by exactly one byte per added 'x'."""
    base = len(json.dumps({**record, 'trailer_padding': ''}).encode())
    assert target_bytes >= base, (target_bytes, base)
    low, high = 0, target_bytes
    while low < high:
        middle = (low + high + 1) // 2
        size = len(json.dumps({**record, 'trailer_padding': 'x' * middle}).encode())
        if size <= target_bytes:
            low = middle
        else:
            high = middle - 1
    padded = dict(record)
    padded['trailer_padding'] = 'x' * low
    assert len(json.dumps(padded).encode()) == target_bytes
    return padded


class UnprintableError(Exception):
    def __str__(self):
        raise ValueError('no printable text')


class JsonByteCapTests(unittest.TestCase):
    """The final record cap is a JSON BYTE budget, never a character count."""

    def test_bounded_error_and_text_are_json_byte_bounded(self):
        record = record_bound
        samples = ('错' * 400, '"\\' * 500, 'A' * 4000)
        for text in samples:
            self.assertGreater(len(json.dumps(text).encode()), record.ERROR_JSON_BYTES)
            bounded = record.bounded_error(RuntimeError(text))
            self.assertLessEqual(len(json.dumps(bounded).encode()),
                                 record.ERROR_JSON_BYTES)
            self.assertNotEqual(bounded, text)
            self.assertTrue(bounded.endswith('...'))
            self.assertEqual(record.bounded_text(text), bounded)
        unprintable = record.bounded_error(UnprintableError())
        self.assertEqual(unprintable, record.UNPRINTABLE_ERROR)
        self.assertLessEqual(len(json.dumps(unprintable).encode()),
                             record.ERROR_JSON_BYTES)
        self.assertEqual(record.bounded_text(UnprintableError()), record.UNPRINTABLE_ERROR)
        # The bounded text still fits the proven observer headroom with its key.
        self.assertLessEqual(record.json_text_bytes(unprintable)
                             + record.ERROR_METADATA_OVERHEAD_BYTES,
                             record.OBSERVER_HEADROOM_BYTES)

    def test_roots_reject_non_integer_thread_keys_without_normalizing(self):
        k, _runner, _uc, _backing, _handle, _plan = StrongRootBindingTests()._pending()
        manager = k.thread_manager
        assert manager is not None
        primary_id = manager.primary.thread_id
        cast(Any, manager.threads)['9'] = manager.threads[primary_id]
        with self.assertRaises(ValueError):
            model.roots(k)
        self.assertNotIn(9, {type(key) for key in manager.threads})
        self.assertIn('9', manager.threads)  # not silently normalized/removed

    def test_near_cap_committed_record_observer_error_append_is_byte_capped(self):
        # Measurement pass (deterministic sizes): natural committed bytes, the
        # serialized size of the FIRST hook entry, and the record size at build.
        captured = {}
        real_record = boot._operation_record

        def capture(*args, **kwargs):
            record = real_record(*args, **kwargs)
            captured['at_build'] = record_bound.record_bytes(record)
            return record

        _k, runner, uc, _backing, _handle = fixture()
        self.assertTrue(request(runner, uc)['ok'])
        with mock.patch.object(boot, '_operation_record', side_effect=capture):
            measured = apply(runner, uc)
        self.assertTrue(measured['ok'], measured)
        record = measured['record']
        natural = record_bound.record_bytes(record)
        boot.observe(runner, uc, NEXT_PC, 4)  # first hook only, on the natural record
        entry = record_bound.record_bytes(record) - natural
        self.assertGreater(entry, 0)
        cap = record_bound.MAX_RECORD_BYTES
        headroom = record_bound.OBSERVER_HEADROOM_BYTES
        target_after_first = cap - headroom - 1
        target_commit = target_after_first - entry
        self.assertGreater(target_commit, natural)
        self.assertLess(target_commit + headroom, cap)
        target_build = captured['at_build'] + (target_commit - natural)

        variants = (('cjk_400', lambda: RuntimeError('错' * 400)),
                    ('quotes_backslashes', lambda: RuntimeError('"\\' * 500)),
                    ('ascii_4000', lambda: RuntimeError('A' * 4000)),
                    ('unprintable', UnprintableError))
        for name, factory in variants:
            with self.subTest(variant=name):
                k, runner, uc, backing, _handle = fixture()
                self.assertTrue(request(runner, uc)['ok'])

                def padded(*args, **kwargs):
                    return _pad_record_to(real_record(*args, **kwargs), target_build)

                with mock.patch.object(boot, '_operation_record', side_effect=padded):
                    outcome = apply(runner, uc)
                self.assertTrue(outcome['ok'], outcome)
                record = outcome['record']
                self.assertEqual(record_bound.record_bytes(record), target_commit)
                boot.observe(runner, uc, NEXT_PC, 4)  # FIRST hook: leaves exactly the 512 B reserve
                self.assertEqual(record_bound.record_bytes(record), target_after_first)
                self.assertEqual(record_bound.record_bytes(record) + headroom, cap - 1)
                with mock.patch.object(boot.thread_boot, 'snapshot',
                                       side_effect=factory()):
                    boot.observe(runner, uc, CALLER_PC, 4)  # mismatch -> post-commit error append
                self.assertTrue(runner.stopped)
                self.assertEqual(runner.stop_category,
                                 'apt_mutex_reacquire_observer_identity_mismatch')
                stop = runner.stop_detail
                self.assertIs(stop['terminal'], True)
                self.assertIs(stop['transaction_committed'], True)
                self.assertFalse(stop['guest_continued'])
                self.assertIs(stop['identity_failure_recorded'], True)
                self.assertNotIn('restoration_confirmed', stop)
                self.assertNotIn('rollback_error', stop)
                self.assertLessEqual(len(json.dumps(stop['error']).encode()),
                                     record_bound.ERROR_JSON_BYTES)
                observer = record['observers'][0]
                self.assertFalse(observer['native_guest_executed_by_owner'])
                self.assertEqual(observer['native_execution_witness'],
                                 'incomplete_not_witnessed')
                self.assertEqual(len(observer['instructions']), 1)
                self.assertNotIn('next_readback', observer['instructions'][0])
                self.assertLessEqual(len(json.dumps(observer['identity_failure']).encode()),
                                     record_bound.ERROR_JSON_BYTES)
                # The committed record really is near the cap, and the metadata
                # append stays strictly under it thanks to the 400 B budget + 512 B reserve.
                final = record_bound.record_bytes(record)
                self.assertLess(final, record_bound.MAX_RECORD_BYTES)
                self.assertGreaterEqual(final, cap - headroom)
                self.assertEqual(len(runner.apt_mutex_reacquire_operations), 1)
                manager = k.thread_manager
                assert manager is not None
                self.assertEqual((backing.holding_owner, backing.recursion,
                                  backing.priority), (manager.primary, 1, 48))
                json.dumps(record)


if __name__ == '__main__':
    unittest.main()
