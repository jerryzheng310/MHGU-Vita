"""Real-model tests for the explicit PRIMARY/no-waiter APT mutex release cycle.

Fixture chain (real Kernel3DS/ThreadManager/Unicorn, generated guest bytes, no
original game): the accepted release + WaitN chain runs for real, then the
accepted 63 -> 48 reacquire by the primary thread, which leaves the real
``APT_U:Lock`` owned by main with ``priority == 48``, ``recursion == 1`` and no
waiter.  On that live state the tests drive the real ARM ``svc #0x14`` trap of the
new ``apt-transfer-owner-primary-cycle`` release admission, apply the
stopped-engine transaction outside ``emu_start`` and check the pure plan, the
model, the actual CPU, the bounded operation record, the strong native observer,
the fault/rollback matrix and the capacity/containment edges.

No original MHXX ``.code`` runs here; host Unicorn only.
"""
from __future__ import annotations

import copy
import json
import struct
import unittest
from typing import Any, cast
from unittest import mock

from unicorn import arm_const as arm

import apt_lock_3ds
import apt_mutex_reacquire_record as record_bound
import apt_owner_primary_cycle_3ds as model
import apt_owner_primary_cycle_boot as boot
import apt_owner_release_boot as owner_boot
import apt_release_boot as release_router
import event_wait_retention
import test_apt_mutex_reacquire as reacquire_test
import thread_wait_3ds
import wait_n_block_3ds

TRAP_PC = 0x100500
NEXT_PC = TRAP_PC + 4
CALLER_PC = 0x100510
TRAP_RAW = bytes.fromhex(model.TRAP_RAW)
OWNER_PREVIOUS = 'mutex_owner_release_no_waiter'
CHECKPOINTS = ('model_clear_recursion', 'model_release_owner_hold', 'model_priority_unchanged',
               'model_clear_holding_owner', 'model_empty_wakeup_noop',
               'model_no_ready_competitor', 'cpu_return_write', 'cpu_readback',
               'post_observe', 'record', 'post_record_linearization',
               'observer_registered')


def live(target: object) -> Any:
    """Typed Any view used by the deliberately hostile negative tests."""
    return cast(Any, target)


def stage_release_trap(runner, uc, handle):
    """Stage a real ARM ``svc #0x14`` return pair at the trap and its continuation."""
    uc.mem_write(TRAP_PC, TRAP_RAW)
    uc.mem_write(NEXT_PC, bytes.fromhex('1eff2fe1'))     # ARM bx lr
    uc.mem_write(CALLER_PC, struct.pack('<II', 0xE1A00000, 0xEF00007F))
    uc.ctl_remove_cache(TRAP_PC, TRAP_PC + 0x40)
    uc.reg_write(arm.UC_ARM_REG_PC, TRAP_PC)
    uc.reg_write(arm.UC_ARM_REG_R0, handle)
    uc.reg_write(arm.UC_ARM_REG_LR, CALLER_PC)
    uc.reg_write(arm.UC_ARM_REG_CPSR, uc.reg_read(arm.UC_ARM_REG_CPSR) & ~0x20)
    runner.stopped = False
    for binding in reacquire_test.boot._OBSERVERS.get(runner, ()):
        binding['closed'] = True  # test-only: the reacquire continuation is replaced here


def fixture():
    """Accepted chain + 63 -> 48 reacquire, then a live primary release trap."""
    k, runner, uc, backing, handle = reacquire_test.fixture()
    runner.mutex_release = model.PROFILE
    assert reacquire_test.request(runner, uc)['ok']
    outcome = reacquire_test.apply(runner, uc)
    assert outcome['ok'], outcome
    manager = live(k).thread_manager
    assert manager is not None
    assert backing.holding_owner is manager.primary
    assert (backing.recursion, backing.priority) == (1, 48)
    stage_release_trap(runner, uc, handle)
    return k, runner, uc, backing, handle


def trap_dict(uc, pc=TRAP_PC):
    return {'pc': pc, 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 4,
            'architecture': boot.architecture_snapshot(uc)}


def read_trap(uc):
    return trap_dict(uc)


def staged(k, runner, uc, handle):
    """Prepare and bind the live UC/runner + the configured profile (as request does)."""
    plan = model.prepare(k, handle, read_trap(uc))
    if plan.get('ok'):
        model.bind_runtime(plan, uc, runner, getattr(runner, 'mutex_release', 'none'))
    return plan


def pending(k, runner, uc, handle):
    return {'kind': model.KIND, 'plan': staged(k, runner, uc, handle), 'uc': uc, 'pc': TRAP_PC}


def fingerprint(k, runner):
    manager = live(k).thread_manager
    uc = runner.uc
    assert manager is not None
    return {
        'architecture': boot.architecture_snapshot(uc),
        'mutex': None,
        'status': dict(manager.status), 'priorities': dict(manager.priorities),
        'nominal': dict(manager.nominal_priorities),
        'contexts': {tid: id(ctx) for tid, ctx in manager.contexts.items()},
        'waits': {tid: id(wait) for tid, wait in manager.waits.items()},
        'held': {tid: set(thread.held_mutexes) for tid, thread in manager.threads.items()},
        'records': len(runner.release_transactions),
        'current': manager.current_id, 'kernel_thread': id(k.thread_state),
        'stopped': (runner.stopped, runner.stop_category),
    }


def mutex_fingerprint(backing):
    return (id(backing.holding_owner) if backing.holding_owner is not None else None,
            backing.recursion, backing.priority, backing.guest_refs,
            tuple(backing.waiters), backing.service_owned, backing.destroyed)


class PrepareTests(unittest.TestCase):
    def assert_reason(self, mutation, reason, *, profile=model.PROFILE):
        k, runner, uc, backing, handle = fixture()
        mutation(k, runner, uc, backing, handle)
        plan = staged(k, runner, uc, handle)
        self.assertFalse(plan['ok'], plan)
        self.assertEqual(plan['reason'], reason, plan)

    def test_exact_shape_is_admitted_read_only(self):
        k, runner, uc, backing, handle = fixture()
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        plan = staged(k, runner, uc, handle)
        self.assertTrue(plan['ok'], plan)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)
        manager = live(k).thread_manager
        assert manager is not None
        self.assertIs(plan['manager'], manager)
        self.assertIs(plan['owner'], manager.primary)
        self.assertIs(plan['backing'], backing)
        self.assertEqual(plan['kind'], model.KIND)
        self.assertEqual(plan['profile'], model.PROFILE)
        self.assertEqual(plan['mutex_priority_before'], 48)
        self.assertEqual(plan['mutex_priority_after'], 48)
        self.assertEqual((plan['recursion_before'], plan['recursion_after']), (1, 0))
        self.assertEqual((plan['owner_effective_before'], plan['owner_effective_after']), (48, 48))
        self.assertEqual(plan['ready_competitors'], 0)
        self.assertEqual(tuple(plan['blocked_peer_ids']), (2, 3))
        self.assertEqual(plan['blocked_peer_kinds'],
                         ['sm_notification_semaphore', 'wait_n_multi_event'])
        self.assertFalse(plan['context_switch'])
        self.assertEqual(plan['source_order'], list(model.SOURCE_ORDER))
        self.assertNotIn('ready_peer', plan)
        json.dumps({key: value for key, value in plan.items()
                    if key not in ('manager', 'owner', 'ref', 'backing', 'selected_ready',
                                   'bindings')})

    def test_refusal_matrix_leaves_every_object_and_register_untouched(self):
        k, runner, uc, backing, handle = fixture()
        manager = live(k).thread_manager
        assert manager is not None
        # (a) a Ready peer of ANY priority (no preemption competitor is admitted).
        original = manager.status[2]
        before = fingerprint(k, runner)
        manager.status[2] = 'Ready'
        plan = staged(k, runner, uc, handle)
        self.assertEqual(plan['reason'], 'unsupported_ready_competition')
        manager.status[2] = original
        # (b) the stale value must be exactly 48.
        manager_priority = backing.priority
        backing.priority = 63
        self.assertEqual(model.prepare(k, handle, read_trap(uc))['reason'],
                         'unsupported_mutex_priority')
        backing.priority = manager_priority
        # (c) another mutex waiter / pending reference is refused.
        waiter = manager.threads[3]
        waiter.pending_mutexes.add(backing)
        # A pending mutex reference is a waiter by the source's own definition.
        self.assertEqual(model.prepare(k, handle, read_trap(uc))['reason'],
                         'has_waiters')
        waiter.pending_mutexes.discard(backing)
        # (d) nothing above changed a register, a container or a record.
        self.assertEqual(fingerprint(k, runner), before)
        self.assertTrue(model.prepare(k, handle, read_trap(uc))['ok'])

    def test_typed_malformed_inputs_fail_closed(self):
        k, runner, uc, backing, handle = fixture()
        good = read_trap(uc)
        bad_traps = [
            {'pc': TRAP_PC, 'raw_hex': '140000ee', 'mode': 'arm', 'size': 4,
             'architecture': good['architecture']},
            {'pc': float(TRAP_PC), 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 4,
             'architecture': good['architecture']},
            {'pc': TRAP_PC, 'raw_hex': model.TRAP_RAW, 'mode': 'thumb', 'size': 4,
             'architecture': good['architecture']},
            {'pc': TRAP_PC, 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 2,
             'architecture': good['architecture']},
            {'pc': TRAP_PC, 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 4,
             'architecture': None},
            {'pc': TRAP_PC + 2, 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 4,
             'architecture': good['architecture']},
        ]
        for trap in bad_traps:
            self.assertEqual(model.prepare(k, handle, trap)['reason'], 'invalid_release_trap')
        for architecture in ({}, {'gpr': None}, {'gpr': {'pc': TRAP_PC, 'r0': handle + 1,
                                                         'cpsr': 0x10}}):
            trap = {'pc': TRAP_PC, 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 4,
                    'architecture': architecture}
            self.assertEqual(model.prepare(k, handle, trap)['reason'], 'invalid_live_trap')
        self.assertEqual(model.prepare(k, True, good)['reason'], 'unsupported_input')
        self.assertEqual(model.prepare(k, handle, None)['reason'], 'unsupported_input')
        self.assertEqual(model.prepare(None, handle, good)['reason'], 'unsupported_input')
        self.assertTrue(model.prepare(k, handle, good)['ok'])

    def test_ownership_priotity_and_reference_negatives(self):
        cases = (
            (lambda k, r, uc, b, h: setattr(b, 'recursion', 2), 'invalid_ownership'),
            (lambda k, r, uc, b, h: setattr(b, 'holding_owner', None), 'invalid_ownership'),
            (lambda k, r, uc, b, h: setattr(b, 'guest_refs', b.guest_refs + 1),
             'invalid_guest_reference_count'),
            (lambda k, r, uc, b, h: setattr(b, 'waiters', (live(k).thread_manager.threads[3],)),
             'has_waiters'),
            (lambda k, r, uc, b, h: live(k).thread_manager.backing_waiters.__setitem__(b, {}),
             'has_waiters'),
            (lambda k, r, uc, b, h: setattr(live(k).thread_manager.primary, 'pending_mutexes',
                                            {b}), 'invalid_ownership'),
            (lambda k, r, uc, b, h: live(k).thread_manager.priorities.__setitem__(1, 47),
             'unsupported_priority_state'),
            (lambda k, r, uc, b, h: setattr(live(k).thread_manager.primary, 'slot_base', 0x1234),
             'invalid_live_tls'),
            (lambda k, r, uc, b, h: live(k).thread_manager.status.__setitem__(1, 'Ready'),
             'invalid_current_owner'),
        )
        for mutation, reason in cases:
            with self.subTest(reason=reason):
                k, runner, uc, backing, handle = fixture()
                mutation(k, runner, uc, backing, handle)
                plan = staged(k, runner, uc, handle)
                self.assertFalse(plan['ok'], plan)
                self.assertEqual(plan['reason'], reason, plan)

    def test_peer_and_group_plural_relation_negatives(self):
        def group_state(k):
            return live(k).thread_manager.waits[3]

        def drop_member(k, runner, uc, backing, handle):
            state = group_state(k)
            state.backings = state.backings[:2]

        def unpublish(k, runner, uc, backing, handle):
            group_state(k).published = False

        def close_member_ref(k, runner, uc, backing, handle):
            group_state(k).refs[1].closed = True

        def drop_reverse(k, runner, uc, backing, handle):
            state = group_state(k)
            live(k).thread_manager.backing_waiters.pop(state.backings[0])

        def double_retention(k, runner, uc, backing, handle):
            event_wait_retention.retain(group_state(k).backings[2])

        def signal_member(k, runner, uc, backing, handle):
            group_state(k).backings[1].signaled = True

        def wrong_index(k, runner, uc, backing, handle):
            state = group_state(k)
            state.backings = (state.backings[1], state.backings[0], state.backings[2])

        def semaphore_peer_broken(k, runner, uc, backing, handle):
            live(k).thread_manager.waits[2].result_ready = True

        def semaphore_missing(k, runner, uc, backing, handle):
            service = live(k).srv_service()
            process = service.notification_registry.records[live(k).process_identity.pid]
            process.notification_enabled = False

        cases = (
            (drop_member, 'unsupported_group_member_set'),
            (unpublish, 'unsupported_group_wait_state'),
            (close_member_ref, 'unsupported_group_member_reference'),
            (drop_reverse, 'unsupported_group_reverse_relation'),
            (double_retention, 'unsupported_group_retention'),
            (signal_member, 'group_member_signaled_or_destroyed'),
            (wrong_index, 'unsupported_group_member_reference'),
            (semaphore_peer_broken, 'unsupported_semaphore_peer'),
            (semaphore_missing, 'missing_or_live_notification_semaphore'),
        )
        for mutation, reason in cases:
            with self.subTest(reason=reason):
                k, runner, uc, backing, handle = fixture()
                mutation(k, runner, uc, backing, handle)
                plan = staged(k, runner, uc, handle)
                self.assertFalse(plan['ok'], plan)
                self.assertEqual(plan['reason'], reason, plan)


class RoutingTests(unittest.TestCase):
    def request(self, runner, uc, handle):
        return release_router.request(runner, uc, TRAP_PC, TRAP_RAW, 'arm', 4)

    def test_new_profile_admits_the_primary_release_and_old_profiles_refuse(self):
        k, runner, uc, backing, handle = fixture()
        runner.mutex_release = 'apt-transfer-and-owner-release'
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        refusal = self.request(runner, uc, handle)
        self.assertFalse(refusal['ok'])
        self.assertEqual(refusal['reason'], 'invalid_release_plan')
        self.assertEqual(refusal['owner_release_reason'], 'unsupported_mutex_priority')
        self.assertNotIn('primary_cycle_reason', refusal)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)
        runner.mutex_release = model.PROFILE
        accepted = self.request(runner, uc, handle)
        self.assertTrue(accepted['ok'], accepted)
        pending = runner._pending_release_transaction
        assert isinstance(pending, dict)
        self.assertEqual(pending['kind'], model.KIND)
        self.assertIs(pending['plan']['backing'], backing)
        runner._pending_release_transaction = None
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)

    def test_missing_plan_reasons_are_reported_per_family(self):
        k, runner, uc, backing, handle = fixture()
        runner.mutex_release = model.PROFILE
        backing.priority = 62  # not 63 and not 48: no family may plan it
        outcome = self.request(runner, uc, handle)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['reason'], 'invalid_release_plan')
        self.assertEqual(outcome['transfer_reason'], 'invalid_ownership_or_waiter_count')
        self.assertEqual(outcome['owner_release_reason'], 'unsupported_mutex_priority')
        self.assertEqual(outcome['primary_cycle_reason'], 'unsupported_mutex_priority')


class TransactionTests(unittest.TestCase):
    def test_commit_applies_the_exact_source_shape_and_real_cpu_return(self):
        k, runner, uc, backing, handle = fixture()
        pre_mutex = mutex_fingerprint(backing)
        pre_state = fingerprint(k, runner)
        apply = boot.apply_transition(runner, uc, pending(k, runner, uc, handle))
        self.assertTrue(apply['ok'], apply)
        self.assertTrue(apply['transaction_committed'])
        self.assertFalse(apply['guest_resumed'])
        self.assertFalse(apply['context_switched'])
        self.assertEqual(apply['selected_thread_id'], 1)
        checks = apply['boundary_checks']
        self.assertTrue(all(value is True for key, value in checks.items()
                            if key != 'stable_components'))
        self.assertTrue(all(checks['stable_components'].values()))
        expected = boot.architecture_snapshot(uc)
        self.assertEqual(expected['gpr']['r0'], 0)
        self.assertEqual(expected['gpr']['pc'], NEXT_PC)
        pre_arch = pre_state['architecture']
        for key in ('d0_d15', 'fpscr', 'fpexc', 'fpsid', 'cpacr', 'tpidruro', 'tpidrurw', 'spsr'):
            self.assertEqual(expected[key], pre_arch[key], key)
        for register, value in pre_arch['gpr'].items():
            if register in ('r0', 'pc'):
                continue
            self.assertEqual(expected['gpr'][register], value, register)
        # Only the documented model delta, everything else identical.
        self.assertEqual(mutex_fingerprint(backing), (None, 0, 48, pre_mutex[3], (), True, False))
        post_state = fingerprint(k, runner)
        self.assertEqual(post_state['current'], 1)
        self.assertEqual(post_state['status'], pre_state['status'])
        self.assertEqual(post_state['priorities'], pre_state['priorities'])
        self.assertEqual(post_state['records'], pre_state['records'] + 1)
        record = runner.release_transactions[-1]
        self.assertEqual(record['kind'], model.KIND)
        self.assertEqual(record['release_profile'], model.PROFILE)
        self.assertEqual(record['operation_kind'], 'primary_no_waiter_cycle')
        history = record['history']
        self.assertEqual(history['mutex_priority_before'], 48)
        self.assertEqual(history['mutex_priority_after'], 48)
        self.assertEqual((history['recursion_before'], history['recursion_after']), (1, 0))
        self.assertEqual(history['ready_competitors'], 0)
        self.assertEqual(history['wakeups'], 0)
        self.assertEqual(history['blocked_peer_ids'], [2, 3])
        self.assertEqual(history['source_order'], list(model.SOURCE_ORDER))
        self.assertNotIn('"ready_peer":', json.dumps(record))
        self.assertLess(record_bound.record_bytes(record) + boot.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)
        self.assertTrue(history['linearization']['post_record_boundary_verified'])
        self.assertEqual(boot.binding_count(runner), 1)

    def test_fault_matrix_rolls_back_every_checkpoint(self):
        for point in CHECKPOINTS:
            with self.subTest(checkpoint=point):
                k, runner, uc, backing, handle = fixture()
                plan = staged(k, runner, uc, handle)
                before = (fingerprint(k, runner), mutex_fingerprint(backing))
                pending = {'kind': model.KIND, 'plan': plan, 'uc': uc, 'pc': TRAP_PC}

                def checkpoint(name, expected=point):
                    if name == expected:
                        raise RuntimeError('injected ' + name + ' failure')

                with mock.patch.object(boot, '_checkpoint', checkpoint):
                    outcome = boot.apply_transition(runner, uc, pending)
                self.assertFalse(outcome['ok'], outcome)
                self.assertTrue(outcome['reason'].endswith('_rolled_back'), outcome)
                self.assertIs(outcome['transaction_committed'], False)
                self.assertTrue(outcome['restoration_confirmed'])
                self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)
                self.assertEqual(boot.binding_count(runner), 0)
                if outcome['context_restore_attempted']:
                    # An attempted context restore always leaves the exclusive-monitor
                    # guard conservatively untrusted (never a silent rollback).
                    manager = live(k).thread_manager
                    assert manager is not None
                    self.assertFalse(outcome['exclusive_monitor_clear_verified'])
                    self.assertIs(manager.exclusive.get('trusted'), False)
                    self.assertIs(manager.exclusive.get('backend_monitor_clear_verified'), False)

    def test_hidden_gpr_and_cp15_damage_is_really_restored(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        before = boot.architecture_snapshot(uc)

        def checkpoint(name):
            if name == 'model_empty_wakeup_noop':
                uc.reg_write(arm.UC_ARM_REG_R7, 0xDEADBEEF)
                uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0x12345678)

        with mock.patch.object(boot, '_checkpoint', checkpoint):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        self.assertFalse(outcome['ok'], outcome)
        self.assertTrue(outcome['restoration_confirmed'], outcome)
        self.assertIs(outcome['transaction_committed'], False)
        self.assertEqual(boot.architecture_snapshot(uc), before)
        self.assertIn(outcome['cpu_state'], ('verified_restored', 'verified_after_partial_restore'))
        self.assertTrue(outcome['context_restore_attempted'])
        self.assertFalse(outcome['exclusive_monitor_clear_verified'])

    def test_permanent_read_fault_is_a_structured_unknown_commit(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        real = boot.boundary_snapshot
        calls = {'n': 0}

        def snapshot(runner_, uc_, plan_, phase):
            calls['n'] += 1
            if phase.startswith('post'):
                raise RuntimeError('injected permanent read failure')
            return real(runner_, uc_, plan_, phase)

        with mock.patch.object(boot, 'boundary_snapshot', snapshot):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome['transaction_committed'], None)
        self.assertFalse(outcome['restoration_confirmed'])
        self.assertEqual(outcome['error'], 'injected permanent read failure')
        self.assertEqual(outcome['reason'], 'primary_cycle_transaction_rollback_failed')

    def test_unconfirmed_cpu_rollback_is_unknown_and_never_continues(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        real = boot.architecture_snapshot
        state = {'fail': False}

        def checkpoint(name):
            if name == 'cpu_return_write':
                state['fail'] = True

        def snapshot(target):
            if state['fail']:
                raise RuntimeError('injected architecture read fault')
            return real(target)

        with mock.patch.object(boot, '_checkpoint', checkpoint), \
                mock.patch.object(boot, 'architecture_snapshot', snapshot):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        boot.architecture_snapshot = real
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome['transaction_committed'], None)
        self.assertIn(outcome['cpu_state'],
                      ('snapshot_unavailable', 'readback_mismatch', 'restore_failed'))
        self.assertFalse(outcome['restoration_confirmed'])
        self.assertFalse(outcome['cpu_restored'])
        self.assertEqual(outcome['error'], 'injected architecture read fault')

    def test_evidence_capacity_rolls_back_instead_of_publishing(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        while len(runner.release_transactions) < boot.HISTORY_CAPACITY:
            runner.release_transactions.append({})
        count = len(runner.release_transactions)
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                     'uc': uc, 'pc': TRAP_PC})
        self.assertFalse(outcome['ok'], outcome)
        self.assertTrue(outcome['reason'].endswith('_rolled_back'), outcome)
        self.assertEqual(len(runner.release_transactions), count)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)

    def test_stale_and_cloned_plans_are_refused_before_any_write(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        pending = {'kind': model.KIND, 'plan': plan, 'uc': uc, 'pc': TRAP_PC}
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        # (a) a same-valued clone of the ThreadManager is a different boundary.
        original = live(k).thread_manager
        live(k).thread_manager = mock.Mock(wraps=original)
        outcome = boot.apply_transition(runner, uc, pending)
        live(k).thread_manager = original
        self.assertEqual(outcome['reason'], 'stale_plan')
        self.assertFalse(outcome['transaction_committed'])
        # (b) a replaced live trap is refused.
        uc.reg_write(arm.UC_ARM_REG_R0, handle + 1)
        outcome = boot.apply_transition(runner, uc, pending)
        uc.reg_write(arm.UC_ARM_REG_R0, handle)
        self.assertEqual(outcome['reason'], 'invalid_live_trap')
        self.assertFalse(outcome['transaction_committed'])
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)

    def test_precommit_observation_failure_is_committed_false(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        before = (fingerprint(k, runner), mutex_fingerprint(backing))

        def snapshot(*args, **kwargs):
            raise RuntimeError('injected pre observation failure')

        with mock.patch.object(boot, 'boundary_snapshot', snapshot):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        self.assertEqual(outcome['reason'], 'primary_cycle_precommit_observation_failed')
        self.assertIs(outcome['transaction_committed'], False)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)


class ObserverTests(unittest.TestCase):
    def _committed(self):
        k, runner, uc, backing, handle = fixture()
        apply = boot.apply_transition(runner, uc, pending(k, runner, uc, handle))
        self.assertTrue(apply['ok'], apply)
        return k, runner, uc, runner.release_transactions[-1]

    def test_first_hook_alone_never_claims_execution(self):
        k, runner, uc, record = self._committed()
        observer = record['observers'][0]
        runner.count = 500
        boot.observe(runner, uc, NEXT_PC, 4)
        self.assertEqual(observer['native_execution_witness'], 'not_witnessed')
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertEqual(len(observer['instructions']), 1)
        self.assertEqual(observer['instructions'][0]['raw_hex'], '1eff2fe1')
        self.assertEqual(observer['instructions'][0]['mode'], 'arm')
        self.assertEqual(observer['instructions'][0]['frozen_lr'], CALLER_PC)
        self.assertNotIn('next_readback', observer['instructions'][0])

    def test_second_same_owner_hook_proves_the_bx(self):
        k, runner, uc, record = self._committed()
        observer = record['observers'][0]
        runner.count = 500
        boot.observe(runner, uc, NEXT_PC, 4)
        uc.reg_write(arm.UC_ARM_REG_PC, CALLER_PC)
        runner.count = 501
        boot.observe(runner, uc, CALLER_PC, 4)
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertTrue(observer['native_guest_executed_by_owner'])
        self.assertEqual([entry['pc'] for entry in observer['instructions']],
                         [NEXT_PC, CALLER_PC])
        self.assertEqual(observer['instructions'][1]['raw_hex'], '0000a0e1')
        self.assertGreater(observer['instructions'][1]['hook_count'],
                           observer['instructions'][0]['hook_count'])
        self.assertLess(record_bound.record_bytes(record) + boot.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)

    def test_wrong_second_hook_is_a_committed_stop_without_rollback(self):
        k, runner, uc, record = self._committed()
        observer = record['observers'][0]
        runner.count = 500
        boot.observe(runner, uc, NEXT_PC, 4)
        uc.reg_write(arm.UC_ARM_REG_LR, 0x100999)
        uc.reg_write(arm.UC_ARM_REG_PC, 0x100998)
        runner.count = 501
        boot.observe(runner, uc, 0x100998, 4)
        self.assertEqual(observer['identity_failure'], 'second_hook_lr_changed')
        self.assertEqual(observer['native_execution_witness'], 'not_witnessed')
        self.assertTrue(runner.stopped)
        self.assertEqual(runner.stop_category,
                         'primary_cycle_release_observer_identity_mismatch')
        self.assertTrue(runner.stop_detail['transaction_committed'])
        self.assertFalse(runner.stop_detail['guest_continued'])

    def test_non_unicode_bounded_error_metadata(self):
        k, runner, uc, record = self._committed()
        observer = record['observers'][0]
        runner.count = 500
        boot.observe(runner, uc, NEXT_PC, 4)

        class UnicodeError(Exception):
            def __str__(self):
                return '坏' * 4000

        def read(*args, **kwargs):
            raise UnicodeError()

        with mock.patch('unicorn.unicorn.Uc.mem_read', read):
            uc.reg_write(arm.UC_ARM_REG_PC, CALLER_PC)
            runner.count = 501
            boot.observe(runner, uc, CALLER_PC, 4)
        self.assertTrue(runner.stopped)
        self.assertTrue(runner.stop_detail['transaction_committed'])
        text = runner.stop_detail['error']
        self.assertLessEqual(len(json.dumps(text).encode()), record_bound.ERROR_JSON_BYTES)
        self.assertTrue(observer.get('identity_failure_error'))
        self.assertEqual(observer['native_execution_witness'], 'not_witnessed')
        self.assertLess(record_bound.record_bytes(record) + boot.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)

    def test_observer_without_open_binding_does_nothing(self):
        k, runner, uc, record = self._committed()
        bindings = boot._BINDINGS.get(runner)
        assert bindings is not None
        bindings[0]['closed'] = True
        runner.count = 600
        boot.observe(runner, uc, NEXT_PC, 4)
        self.assertFalse(runner.stopped)
        self.assertEqual(record['observers'][0]['instructions'], [])




class ExactAdmissionTests(unittest.TestCase):
    """The tightened admission: exact 48 primary, 3 threads, one SM + one Group peer."""

    def test_primary_priority_is_exactly_48(self):
        for value in (47, 0, 49, 63):
            with self.subTest(priority=value):
                k, runner, uc, backing, handle = fixture()
                live(k).thread_manager.priorities[1] = value
                plan = model.prepare(k, handle, read_trap(uc))
                self.assertFalse(plan['ok'], plan)
                self.assertEqual(plan['reason'], 'unsupported_priority_state')
        k, runner, uc, backing, handle = fixture()
        self.assertTrue(model.prepare(k, handle, read_trap(uc))['ok'])

    def test_exactly_three_owned_threads(self):
        k, runner, uc, backing, handle = fixture()
        manager = live(k).thread_manager
        before = fingerprint(k, runner)
        manager.threads[4] = manager.threads[3]
        plan = model.prepare(k, handle, read_trap(uc))
        del manager.threads[4]
        self.assertFalse(plan['ok'], plan)
        self.assertEqual(plan['reason'], 'inconsistent_scheduler_tables')
        self.assertEqual(fingerprint(k, runner), before)

    def test_peer_composition_is_exactly_one_sm_and_one_group(self):
        k, runner, uc, backing, handle = fixture()
        manager = live(k).thread_manager
        handle_of = lambda tid: manager.waits[tid].original_handle  # noqa: E731
        group = manager.waits[3]
        service = live(k).srv_service()
        process = service.notification_registry.records[live(k).process_identity.pid]
        second_sm = thread_wait_3ds.WaitState(manager.threads[3], process.semaphore,
                                              handle_of(2), 0x100240, 4,
                                              manager.contexts[3], {}, '0' * 64)
        saved_waits = dict(manager.waits)
        saved_reverse = {b: dict(w) for b, w in manager.backing_waiters.items()}
        # (a) two SM peers
        manager.waits[3] = second_sm
        for b in list(manager.backing_waiters):
            manager.backing_waiters[b].pop(3, None)
            if not manager.backing_waiters[b]:
                del manager.backing_waiters[b]
        manager.backing_waiters.setdefault(process.semaphore, {})[3] = second_sm
        plan = model.prepare(k, handle, read_trap(uc))
        self.assertFalse(plan['ok'], plan)
        self.assertEqual(plan['reason'], 'unsupported_peer_composition', plan)
        # restore and try two Group peers
        manager.waits.clear()
        manager.waits.update(saved_waits)
        manager.backing_waiters.clear()
        for b, w in saved_reverse.items():
            manager.backing_waiters[b] = dict(w)
        second_group = wait_n_block_3ds.GroupEventWaitState(
            manager.threads[2], group.refs, group.backings, group.original_handles,
            manager.contexts[2], group.trap_pc)
        second_group.published = True  # individually valid; the COMPOSITION must refuse
        saved2 = dict(manager.waits)
        reverse2 = {b: dict(w) for b, w in manager.backing_waiters.items()}
        manager.waits[2] = second_group
        for b in second_group.backings:
            manager.backing_waiters.setdefault(b, {})[2] = second_group
        for b in list(manager.backing_waiters):
            if b is not process.semaphore:
                continue
        plan = model.prepare(k, handle, read_trap(uc))
        manager.waits.clear()
        manager.waits.update(saved2)
        manager.backing_waiters.clear()
        for b, w in reverse2.items():
            manager.backing_waiters[b] = dict(w)
        self.assertFalse(plan['ok'], plan)
        self.assertEqual(plan['reason'], 'unsupported_peer_composition', plan)

    def test_missing_peer_is_refused(self):
        k, runner, uc, backing, handle = fixture()
        manager = live(k).thread_manager
        manager.waits[3].published = False
        plan = model.prepare(k, handle, read_trap(uc))
        self.assertFalse(plan['ok'], plan)
        self.assertEqual(plan['reason'], 'unsupported_group_wait_state')
        manager.waits[2].backing = None
        plan = model.prepare(k, handle, read_trap(uc))
        self.assertFalse(plan['ok'], plan)
        self.assertIn(plan['reason'], ('unsupported_semaphore_peer',
                                       'missing_or_live_notification_semaphore'))

    def test_alias_mutex_reference_is_refused(self):
        k, runner, uc, backing, handle = fixture()
        before = fingerprint(k, runner)
        alias = apt_lock_3ds.ServiceMutexRef(backing, live(k).process_identity.pid, 0, 0)
        live(k).handles.allocate('ServiceMutexRef', 0, 0, session=alias)
        plan = model.prepare(k, handle, read_trap(uc))
        self.assertFalse(plan['ok'], plan)
        self.assertEqual(plan['reason'], 'invalid_guest_reference_count')
        alias.close()
        self.assertEqual(fingerprint(k, runner)['architecture'],
                         before['architecture'])
        self.assertTrue(model.prepare(k, handle, read_trap(uc))['ok'])

    def test_fake_backend_is_refused(self):
        k, runner, uc, backing, handle = fixture()
        transport = live(k).service_registry['APT:A'].transport
        real = transport.server_backend

        class FakeBackend:
            lock = real.lock
            application = real.application

        live(transport).server_backend = FakeBackend()
        before = fingerprint(k, runner)
        plan = model.prepare(k, handle, read_trap(uc))
        live(transport).server_backend = real
        self.assertFalse(plan['ok'], plan)
        self.assertEqual(plan['reason'], 'invalid_mutex_identity')
        self.assertEqual(fingerprint(k, runner), before)
        self.assertTrue(model.prepare(k, handle, read_trap(uc))['ok'])


class StrongRootTests(unittest.TestCase):
    """request -> apply root identity: clones are stale, late swaps really restore."""

    def test_same_valued_manager_clone_is_stale(self):
        k, runner, uc, backing, handle = fixture()
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        plan = staged(k, runner, uc, handle)
        original = live(k).thread_manager
        live(k).thread_manager = mock.Mock(wraps=original)
        outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                     'uc': uc, 'pc': TRAP_PC})
        live(k).thread_manager = original
        self.assertEqual(outcome['reason'], 'stale_plan', outcome)
        self.assertIs(outcome['transaction_committed'], False)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)
        self.assertEqual(runner.release_transactions[-1].get('kind'), OWNER_PREVIOUS)

    def test_same_valued_kernel_copy_is_stale(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        clone = copy.copy(k)  # same attribute values, different object identity
        runner.kernel = clone
        outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                     'uc': uc, 'pc': TRAP_PC})
        runner.kernel = k
        self.assertEqual(outcome['reason'], 'stale_plan', outcome)
        self.assertIs(outcome['transaction_committed'], False)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)

    def test_namespace_and_peer_context_clones_are_stale(self):
        k, runner, uc, backing, handle = fixture()
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        plan = staged(k, runner, uc, handle)
        # (a) an equal copy of the handle namespace map is a different boundary.
        original_objects = live(k).handles.objects
        live(k).handles.objects = dict(original_objects)
        outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                     'uc': uc, 'pc': TRAP_PC})
        live(k).handles.objects = original_objects
        self.assertEqual(outcome['reason'], 'stale_plan', outcome)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)
        # (b) a different context OBJECT for the blocked peer (Unicorn exposes no
        # public equal-value UcContext constructor, so identity is the check).
        manager = live(k).thread_manager
        real_context = manager.contexts[3]
        manager.contexts[3] = uc.context_save()
        outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                     'uc': uc, 'pc': TRAP_PC})
        manager.contexts[3] = real_context
        self.assertEqual(outcome['reason'], 'stale_plan', outcome)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)

    def test_profile_change_between_request_and_apply_is_stale(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        runner.mutex_release = 'apt-transfer-and-owner-release'
        outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                     'uc': uc, 'pc': TRAP_PC})
        runner.mutex_release = model.PROFILE
        self.assertEqual(outcome['reason'], 'stale_profile', outcome)
        self.assertIs(outcome['transaction_committed'], False)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)

    def test_late_root_swap_is_rolled_back_and_roots_reverified(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        before = (fingerprint(k, runner), mutex_fingerprint(backing))
        original_objects = live(k).handles.objects
        swapped = {'swap': True}

        def checkpoint(name):
            if name == 'post_observe':
                live(k).handles.objects = swapped

        with mock.patch.object(boot, '_checkpoint', checkpoint):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome['transaction_committed'], False, outcome)
        self.assertTrue(outcome['restoration_confirmed'], outcome)
        self.assertTrue(outcome['roots_restored'])
        self.assertIs(live(k).handles.objects, original_objects)
        self.assertEqual((fingerprint(k, runner), mutex_fingerprint(backing)), before)

    def test_unrestorable_late_root_swap_is_unknown(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)

        def checkpoint(name):
            if name == 'post_observe':
                live(k).handles.objects = {'swap': True}

        real_restore_roots = boot._restore_roots

        def broken_restore(slots):
            return False, 'injected unrestorable root'

        with mock.patch.object(boot, '_checkpoint', checkpoint), \
                mock.patch.object(boot, '_restore_roots', broken_restore):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        boot._restore_roots = real_restore_roots
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome['transaction_committed'], None, outcome)
        self.assertFalse(outcome['restoration_confirmed'])
        self.assertIn('injected unrestorable root', outcome['rollback_error'] or '')


class RollbackContainmentTests(unittest.TestCase):
    """A second exception during recovery never escapes and never fakes a restore."""

    def _faulted(self, point='record'):
        def checkpoint(name):
            if name == point:
                raise RuntimeError('injected ' + name)

        return checkpoint

    def test_restore_helper_exception_is_contained(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)

        def boom(*args, **kwargs):
            raise RuntimeError('injected restore failure')

        with mock.patch.object(boot, '_checkpoint', self._faulted()), \
                mock.patch.object(owner_boot, '_restore_model', boom):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        self.assertEqual(outcome['reason'], 'primary_cycle_transaction_rollback_failed')
        self.assertIs(outcome['transaction_committed'], None)
        self.assertEqual(outcome['original_error'], 'injected record')
        self.assertIn('restore_model=injected restore failure', outcome['rollback_error'])
        self.assertFalse(outcome['model_restored'])

    def test_restore_result_read_failure_is_contained(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)

        class Broken(dict):
            def get(self, *args, **kwargs):
                raise RuntimeError('injected read failure')

        with mock.patch.object(boot, '_checkpoint', self._faulted()), \
                mock.patch.object(owner_boot, '_restore_model', lambda *a, **kw: Broken()):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        self.assertIs(outcome['transaction_committed'], None)
        self.assertEqual(outcome['original_error'], 'injected record')
        self.assertIn('read failure', outcome['rollback_error'])

    def test_recovery_boundary_failure_is_contained(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        real = boot.boundary_snapshot

        def snapshot(runner_, uc_, plan_, phase):
            if phase.startswith('post_rollback'):
                raise RuntimeError('injected recovery read failure')
            return real(runner_, uc_, plan_, phase)

        with mock.patch.object(boot, '_checkpoint', self._faulted()), \
                mock.patch.object(boot, 'boundary_snapshot', snapshot):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        self.assertIs(outcome['transaction_committed'], None)
        self.assertEqual(outcome['original_error'], 'injected record')
        self.assertIn('recovery', outcome['rollback_error'])
        self.assertFalse(outcome['recovery_confirmed'])

    def test_cpu_read_failure_still_attempts_the_opaque_restore(self):
        k, runner, uc, backing, handle = fixture()
        plan = staged(k, runner, uc, handle)
        state = {'fail': False}

        def checkpoint(name):
            if name == 'cpu_return_write':
                state['fail'] = True
                raise RuntimeError('injected cpu_return_write')

        real = boot.architecture_snapshot

        def snapshot(target):
            if state['fail']:
                raise RuntimeError('injected architecture read failure')
            return real(target)

        with mock.patch.object(boot, '_checkpoint', checkpoint), \
                mock.patch.object(boot, 'architecture_snapshot', snapshot):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': TRAP_PC})
        boot.architecture_snapshot = real
        self.assertIs(outcome['transaction_committed'], None)
        self.assertTrue(outcome['context_restore_attempted'])
        self.assertFalse(outcome['cpu_restored'])
        self.assertIn(outcome['cpu_state'], ('readback_mismatch', 'restore_failed',
                                             'snapshot_unavailable'))


class ObserverHardeningTests(unittest.TestCase):
    """The primary observer keeps the screen/reacquire strength (real objects only)."""

    def _committed(self):
        k, runner, uc, backing, handle = fixture()
        outcome = boot.apply_transition(runner, uc, pending(k, runner, uc, handle))
        self.assertTrue(outcome['ok'], outcome)
        runner.count = 700
        return k, runner, uc, runner.release_transactions[-1]

    def _stop(self, runner):
        self.assertTrue(runner.stopped)
        self.assertEqual(runner.stop_category,
                         'primary_cycle_release_observer_identity_mismatch')
        self.assertTrue(runner.stop_detail['transaction_committed'])
        self.assertFalse(runner.stop_detail['guest_continued'])

    def test_same_valued_kernel_root_replacement_is_a_committed_stop(self):
        k, runner, uc, record = self._committed()
        binding = boot._BINDINGS[runner][0]
        binding['manager'] = mock.Mock(wraps=live(k).thread_manager)
        boot.observe(runner, uc, NEXT_PC, 4)
        self._stop(runner)
        self.assertEqual(record['observers'][0]['identity_failure'], 'manager_identity_changed')
        self.assertEqual(record['observers'][0]['native_execution_witness'], 'not_witnessed')

    def test_thread_replacement_is_a_committed_stop(self):
        k, runner, uc, record = self._committed()
        manager = live(k).thread_manager
        real_thread = manager.threads[1]
        manager.threads[1] = mock.Mock(wraps=real_thread)
        boot.observe(runner, uc, NEXT_PC, 4)
        manager.threads[1] = real_thread
        self._stop(runner)
        self.assertIn(record['observers'][0]['identity_failure'],
                      ('primary_not_current', 'strong_roots_changed',
                       'owner_not_current_or_replaced'))

    def test_slot_geometry_change_is_a_committed_stop(self):
        k, runner, uc, record = self._committed()
        owner = live(k).thread_manager.primary
        real = owner.slot_index
        owner.slot_index = real + 1
        boot.observe(runner, uc, NEXT_PC, 4)
        owner.slot_index = real
        self._stop(runner)
        self.assertEqual(record['observers'][0]['identity_failure'],
                         'primary_slot_geometry_changed')

    def test_ready_status_before_the_first_hook_is_a_committed_stop(self):
        k, runner, uc, record = self._committed()
        manager = live(k).thread_manager
        manager.status[1] = 'Ready'
        boot.observe(runner, uc, NEXT_PC, 4)
        manager.status[1] = 'Running'
        self._stop(runner)
        self.assertEqual(record['observers'][0]['identity_failure'], 'primary_not_running')

    def test_secret_gpr_and_cp15_damage_before_the_first_hook_cannot_claim(self):
        for damage in ('gpr', 'cp15'):
            with self.subTest(damage=damage):
                k, runner, uc, record = self._committed()
                if damage == 'gpr':
                    uc.reg_write(arm.UC_ARM_REG_R7, 0xDEADBEEF)
                else:
                    uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0x12345678)
                boot.observe(runner, uc, NEXT_PC, 4)
                self._stop(runner)
                self.assertEqual(record['observers'][0]['identity_failure'],
                                 'first_hook_architecture_differs_from_commit')
                self.assertEqual(record['observers'][0]['instructions'], [])

    def test_opcode_swap_is_a_committed_stop(self):
        k, runner, uc, record = self._committed()
        real = bytes(uc.mem_read(NEXT_PC, 4))
        uc.mem_write(NEXT_PC, struct.pack('<I', 0xE1A00000))
        boot.observe(runner, uc, NEXT_PC, 4)
        uc.mem_write(NEXT_PC, real)
        self._stop(runner)
        self.assertEqual(record['observers'][0]['identity_failure'],
                         'expected_instruction_bytes_changed')

    def test_duplicate_hook_counter_is_a_committed_stop(self):
        k, runner, uc, record = self._committed()
        boot.observe(runner, uc, NEXT_PC, 4)
        uc.reg_write(arm.UC_ARM_REG_PC, CALLER_PC)
        boot.observe(runner, uc, CALLER_PC, 4)  # same runner.count: no new proof
        self._stop(runner)
        self.assertEqual(record['observers'][0]['identity_failure'],
                         'hook_counter_not_increasing')
        self.assertEqual(record['observers'][0]['native_execution_witness'], 'not_witnessed')
        self.assertLess(record_bound.record_bytes(record) + boot.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)


if __name__ == '__main__':
    unittest.main()
