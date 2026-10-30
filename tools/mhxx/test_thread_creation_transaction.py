"""Real stopped SVC traps: identity-sensitive rollback before any child executes."""
import contextlib
import copy
import unittest
from collections import deque
from typing import Any
from unittest import mock

from unicorn import arm_const as arm
from unicorn.unicorn import UcError

import exclusive_boot
import notification_boot
import thread_boot
import thread_creation_transaction as transaction
import watch_boot
from test_create_thread import fixture


def frozen(value):
    """Independent identity/content witness (no deepcopy of contexts/backings)."""
    if isinstance(value, dict):
        return id(value), tuple((frozen(k), frozen(v)) for k, v in value.items())
    if isinstance(value, (list, tuple, deque)):
        return id(value), tuple(map(frozen, value))
    if isinstance(value, set):
        return id(value), frozenset(map(frozen, value))
    if isinstance(value, bytearray):
        return id(value), bytes(value)
    if value is None or isinstance(value, (str, int, bytes, bool)):
        return type(value), value
    return type(value), id(value)


def witness(runner, uc):
    k, m = runner.kernel, runner.kernel.thread_manager
    fields = tuple((key, frozen(value)) for key, value in m.__dict__.items()
                   if key not in ('exclusive', 'exclusive_pending', 'exclusive_generation'))
    strong = list(m.threads.values()) + list(k.handles.objects.values())
    for wait in m.waits.values():
        strong.extend((wait, wait.backing))
    return (id(m), id(k.thread_state), fields, frozen(k.handles.__dict__),
            frozen(k.thread_id_allocator.__dict__),
            tuple((id(obj), frozen(obj.__dict__)) for obj in strong),
            tuple((name, frozen(getattr(runner, name))) for name in transaction.Creation.RUNNER_FIELDS),
            frozen(runner.watch_scope.__dict__), bytes(uc.mem_read(m.primary.page_start, 0x1000)))


class CreationTransactionTests(unittest.TestCase):
    def exercise(self, fault, second=False, recovery_fails=False, *, tls_allocation: Any = 'none'):
        apply = thread_boot.apply_transition
        hit = []

        def intercepted(runner, uc):
            pending = runner.pending_thread_transition
            if (pending['plan']['thread_id'] == 3) != second:
                return apply(runner, uc)
            k, m = runner.kernel, runner.kernel.thread_manager
            plan = pending['plan']
            # Opaque engine bytes, not a TLS license. Also keep a free neighbour.
            uc.mem_write(plan['tls_base'], b'\xa7' * 512)
            uc.mem_write(m.primary.page_start + 0xE00, b'\xd3' * 512)
            before_arch = thread_boot.snapshot(uc)
            original_checkpoint = transaction.checkpoint
            with contextlib.ExitStack() as stack:
                def inject(obj, name, at=1, after=False):
                    real = getattr(obj, name)
                    calls = 0

                    def call(*args, **kwargs):
                        nonlocal calls
                        calls += 1
                        if calls == at:
                            if after:
                                real(*args, **kwargs)
                            if name == 'context_restore':
                                uc.reg_write(arm.UC_ARM_REG_R12, 0xBAD)
                                uc.cpr_write(15, 0, 13, 0, 3, 0, False, 0xBAD000)
                                uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xBAD001)
                            raise UcError(7) if name.startswith('context_') else RuntimeError(fault)
                        if name == 'context_restore' and recovery_fails and calls > at:
                            raise RuntimeError('recovery restore unavailable')
                        return real(*args, **kwargs)
                    stack.enter_context(mock.patch.object(obj, name, side_effect=call))

                if fault.startswith('save'):
                    inject(uc, 'context_save', int(fault[-1]))
                elif fault.startswith('restore'):
                    inject(uc, 'context_restore', int(fault[-1]))
                elif fault.startswith('handle'):
                    inject(k.handles, 'allocate', after=fault.endswith('after'))
                elif fault.startswith('tid'):
                    inject(k.thread_id_allocator, 'allocate', after=fault.endswith('after'))
                elif fault == 'bind_after':
                    inject(runner.watch_scope, 'bind', after=True)
                elif fault == 'close_after':
                    inject(runner.watch_scope, 'close', after=True)
                elif fault == 'thread_record':
                    inject(m, 'thread_record')
                elif fault == 'context_record':
                    inject(thread_boot, 'context_record')
                elif fault == 'conserved_after':
                    inject(notification_boot, 'conserved_state', at=2)
                elif fault == 'primary_report':
                    inject(runner, '_thread_context_record')
                elif fault == 'exclusive_after':
                    inject(exclusive_boot, 'context_loaded', after=True)
                elif fault == 'observer_read':
                    # First read is the pre-preparation conserved-state snapshot;
                    # opt-in reuse targets the actual post-zero observer instead.
                    inject(watch_boot, 'read', at=2 if tls_allocation == 'azahar-zero-slot' else 1)
                else:
                    def checkpoint(tx, stage):
                        original_checkpoint(tx, stage)
                        if stage == fault:
                            raise RuntimeError(fault)
                    stack.enter_context(mock.patch.object(transaction, 'checkpoint', side_effect=checkpoint))
                before = witness(runner, uc)
                apply(runner, uc, tls_allocation=tls_allocation)
                self.assertTrue(runner.stopped)
                self.assertIsNone(runner.pending_thread_transition)
                self.assertEqual(witness(runner, uc), before)
                if recovery_fails:
                    self.assertEqual(runner.stop_category, 'context_rollback_failed')
                    self.assertIsNone(runner.stop_detail['transaction_committed'])
                    self.assertFalse(runner.stop_detail['restoration_confirmed'])
                    self.assertNotEqual(thread_boot.snapshot(uc), before_arch)
                else:
                    self.assertEqual(runner.stop_category, 'thread_context_prepare_failed', runner.stop_detail)
                    self.assertIs(runner.stop_detail['transaction_committed'], False)
                    self.assertTrue(runner.stop_detail['restoration_confirmed'])
                    self.assertEqual(thread_boot.snapshot(uc), before_arch)
                if fault != 'save1':
                    self.assertFalse(m.exclusive['trusted'])
                    self.assertFalse(m.exclusive['backend_monitor_clear_verified'])
                    self.assertIsNone(m.exclusive_pending)
                if second:
                    wait = m.waits[2]
                    self.assertIs(wait.thread, m.threads[2])
                    self.assertIs(wait.context, m.contexts[2])
                    self.assertIs(m.backing_waiters[wait.backing][2], wait)
                    self.assertEqual(wait.backing.count, 0)
                    self.assertEqual(list(m.creation_context_archives_by_child), [2])
                hit.append(True)

        with mock.patch.object(thread_boot, 'apply_transition', side_effect=intercepted):
            k, runner, report = fixture(policy='create-preempt-core0-page8', poison=True,
                                        waiting=second, wait_policy='notification-infinite' if second else 'none',
                                        three=second)
        self.assertEqual(hit, [True])
        assert k.thread_id_allocator is not None
        self.assertEqual(k.thread_id_allocator.issued, [1, 2] if second else [1])
        self.assertEqual(report['threading']['current_thread_id'], 1)
        return k, runner, report

    def test_context_save_boundaries(self):
        for second in (False, True):
            for fault in ('save1', 'save2', 'save3'):
                with self.subTest(second=second, fault=fault):
                    self.exercise(fault, second)

    def test_real_context_restores_and_unrecoverable_restore(self):
        for second in (False, True):
            for fault in ('restore1', 'restore2'):
                with self.subTest(second=second, fault=fault):
                    self.exercise(fault, second)
            with self.subTest(second=second, fault='rollback failure'):
                self.exercise('restore2', second, recovery_fails=True)

    def test_allocators_before_and_after_mutation(self):
        for second in (False, True):
            for fault in ('handle_before', 'handle_after', 'tid_before', 'tid_after'):
                with self.subTest(second=second, fault=fault):
                    self.exercise(fault, second)

    def test_every_model_and_observer_checkpoint(self):
        for second in (False, True):
            for fault in ('candidate_reserved', 'handle_allocation', 'tid_allocation', 'before_publication',
                          'model_published', 'owner_published', 'before_observers', 'observers_prepared',
                          'transition_recorded', 'event_recorded', 'commit_verification'):
                with self.subTest(second=second, fault=fault):
                    self.exercise(fault, second)

    def test_actual_observer_exceptions_after_side_effects(self):
        for second in (False, True):
            for fault in ('bind_after', 'close_after', 'thread_record', 'context_record', 'conserved_after',
                          'primary_report', 'exclusive_after', 'observer_read'):
                with self.subTest(second=second, fault=fault):
                    self.exercise(fault, second)

    def test_commit_validation_rejects_silent_graph_and_cpu_corruption(self):
        apply = thread_boot.apply_transition
        for second in (False, True):
            for corruption in ('owner', 'tid', 'handle', 'context', 'architecture', 'slot', 'mask_identity', 'old_wait'):
                if corruption == 'old_wait' and not second:
                    continue
                with self.subTest(second=second, corruption=corruption):
                    captured = []
                    checkpoint = transaction.checkpoint

                    def intercept(r, uc, second=second, corruption=corruption,
                                  checkpoint=checkpoint, captured=captured):
                        if (r.pending_thread_transition['plan']['thread_id'] == 3) != second:
                            return apply(r, uc)
                        before, arch = witness(r, uc), thread_boot.snapshot(uc)

                        def corrupt(tx, stage):
                            checkpoint(tx, stage)
                            if stage != 'commit_verification':
                                return
                            m = tx.manager
                            if corruption == 'owner':
                                tx.kernel.thread_state = m.primary
                            elif corruption == 'tid':
                                tx.allocator.issued.append(999)
                            elif corruption == 'handle':
                                tx.handles.created += 1
                            elif corruption == 'context':
                                m.contexts[tx.candidate.thread_id] = copy.copy(m.contexts[1])
                            elif corruption == 'architecture':
                                uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xBAD)
                            elif corruption == 'slot':
                                tx.candidate.slot_base += 512
                            elif corruption == 'mask_identity':
                                tx.candidate.initialized = bytearray(512)
                            else:
                                m.waits[2].backing.count = 1
                        with mock.patch.object(transaction, 'checkpoint', side_effect=corrupt):
                            apply(r, uc)
                        self.assertEqual(witness(r, uc), before)
                        self.assertEqual(thread_boot.snapshot(uc), arch)
                        self.assertIs(r.stop_detail['transaction_committed'], False)
                        captured.append(True)
                    with mock.patch.object(thread_boot, 'apply_transition', side_effect=intercept):
                        fixture(policy='create-preempt-core0-page8', waiting=second,
                                wait_policy='notification-infinite' if second else 'none', three=second)
                    self.assertEqual(captured, [True])

    def test_private_candidate_memory_and_provenance_share_rollback(self):
        checkpoint = transaction.checkpoint
        captured = []

        def mutate(tx, stage):
            checkpoint(tx, stage)
            if stage == 'candidate_reserved':
                child = tx.candidate
                self.assertNotIn(child.thread_id, tx.manager.threads)
                masks = child.initialized, child.kernel_written, child.kernel_writes
                captured.append((tx, masks))
                tx.uc.mem_write(child.slot_base, b'\x92' * 512)
                child.kernel_written[0] = 1
                child.kernel_writes.append({'synthetic_failure': True})
                raise RuntimeError('private candidate fault, NOT TLS zero policy')
        with mock.patch.object(transaction, 'checkpoint', side_effect=mutate):
            _, _, report = fixture()
        self.assertIs(report['stop_detail']['transaction_committed'], False)
        tx, masks = captured[0]
        child = tx.candidate
        for actual, previous in zip((child.initialized, child.kernel_written, child.kernel_writes), masks, strict=True):
            self.assertIs(actual, previous)
        self.assertEqual(bytes(tx.uc.mem_read(child.slot_base, 512)), tx.slot_before)
        self.assertFalse(any(child.initialized) or any(child.kernel_written) or child.kernel_writes)

    def test_recovery_readback_and_silent_restore_failure_are_terminal(self):
        apply = thread_boot.apply_transition
        for second in (False, True):
            for fault in ('readback', 'silent_restore', 'graph_verify'):
                with self.subTest(second=second, fault=fault):
                    captured = []

                    def intercept(r, uc, second=second, fault=fault, captured=captured):
                        if (r.pending_thread_transition['plan']['thread_id'] == 3) != second:
                            return apply(r, uc)
                        before, arch = witness(r, uc), thread_boot.snapshot(uc)
                        checkpoint, restore, snapshot = transaction.checkpoint, uc.context_restore, thread_boot.snapshot
                        recovering = False
                        fired = False

                        def restore_context(context):
                            nonlocal recovering
                            recovering = fired
                            if not (recovering and fault == 'silent_restore'):
                                restore(context)

                        def readback(engine):
                            if recovering and fault == 'readback':
                                raise RuntimeError('fresh recovery readback unavailable')
                            return snapshot(engine)

                        def fail(tx, stage):
                            nonlocal fired
                            checkpoint(tx, stage)
                            if stage == 'commit_verification':
                                fired = True
                                if fault == 'graph_verify':
                                    tx.graph.verify = mock.Mock(side_effect=RuntimeError('graph attestation unavailable'))
                                raise RuntimeError('precommit fault')
                        with (mock.patch.object(transaction, 'checkpoint', side_effect=fail),
                              mock.patch.object(uc, 'context_restore', side_effect=restore_context),
                              mock.patch.object(thread_boot, 'snapshot', side_effect=readback)):
                            apply(r, uc)
                        self.assertEqual(witness(r, uc), before)
                        self.assertEqual(r.stop_category, 'context_rollback_failed')
                        self.assertIsNone(r.stop_detail['transaction_committed'])
                        self.assertFalse(r.stop_detail['restoration_confirmed'])
                        if fault != 'silent_restore':
                            self.assertEqual(snapshot(uc), arch)
                        else:
                            self.assertNotEqual(snapshot(uc), arch)
                        captured.append(True)
                    with mock.patch.object(thread_boot, 'apply_transition', side_effect=intercept):
                        fixture(policy='create-preempt-core0-page8', waiting=second,
                                wait_policy='notification-infinite' if second else 'none', three=second)
                    self.assertEqual(captured, [True])

    def test_unrecoverable_candidate_memory_is_terminal_without_touching_old_wait(self):
        for second in (False, True):
            with self.subTest(second=second):
                checkpoint = transaction.checkpoint
                captured = []
                with contextlib.ExitStack() as stack:
                    def mutate(tx, stage, second=second, checkpoint=checkpoint, captured=captured, stack=stack):
                        checkpoint(tx, stage)
                        if stage != 'candidate_reserved' or (tx.candidate.thread_id == 3) != second:
                            return
                        old = [(t, bytes(tx.uc.mem_read(t.slot_base, 512)), bytes(t.initialized),
                                bytes(t.kernel_written)) for t in tx.manager.threads.values()]
                        tx.uc.mem_write(tx.candidate.slot_base, b'\x92' * 512)
                        stack.enter_context(mock.patch.object(tx.uc, 'mem_write', side_effect=RuntimeError('slot recovery unavailable')))
                        captured.append((tx, old))
                        raise RuntimeError('candidate partial mutation')
                    stack.enter_context(mock.patch.object(transaction, 'checkpoint', side_effect=mutate))
                    _, _, report = fixture(policy='create-preempt-core0-page8', waiting=second,
                                            wait_policy='notification-infinite' if second else 'none', three=second)
                self.assertEqual(report['stop_category'], 'context_rollback_failed')
                self.assertIsNone(report['stop_detail']['transaction_committed'])
                self.assertFalse(report['stop_detail']['restoration_confirmed'])
                tx, old = captured[0]
                for thread, data, guest, kernel in old:
                    self.assertEqual(bytes(tx.uc.mem_read(thread.slot_base, 512)), data)
                    self.assertEqual(bytes(thread.initialized), guest)
                    self.assertEqual(bytes(thread.kernel_written), kernel)
                if second:
                    wait = tx.manager.waits[2]
                    self.assertIs(tx.manager.contexts[2], wait.context)
                    self.assertIs(tx.manager.backing_waiters[wait.backing][2], wait)
                    self.assertEqual(wait.backing.count, 0)

    def test_success_runs_real_fixture_entry_tls_and_preserves_epoch(self):
        checkpoints = []
        original = transaction.checkpoint
        apply = thread_boot.apply_transition
        def no_host_tls_write(runner, uc):
            with mock.patch.object(uc, 'mem_write', wraps=uc.mem_write) as write:
                apply(runner, uc)
                write.assert_not_called()
        def checkpoint(tx, stage):
            original(tx, stage)
            if stage == 'commit_verification':
                self.assertFalse(tx.committed)
                checkpoints.append(tx)
        with (mock.patch.object(transaction, 'checkpoint', side_effect=checkpoint),
              mock.patch.object(thread_boot, 'apply_transition', side_effect=no_host_tls_write)):
            k, runner, report = fixture(policy='create-preempt-core0-page8', waiting=True,
                                        wait_policy='notification-infinite', three=True)
        self.assertEqual(len(checkpoints), 2)
        self.assertTrue(all(tx.committed for tx in checkpoints))
        self.assertEqual(report['instruction_count'], 52)
        assert k.thread_manager is not None and k.thread_state is not None
        self.assertEqual(k.thread_manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertEqual([e['thread_id'] for e in report['threading']['native_mrc_observations']], [1, 2, 3])
        self.assertEqual(bytes(runner.uc.mem_read(k.thread_state.slot_base, 4)), b'\x66\0\0\0')
        self.assertTrue(all(t['parent_saved_context_still_held'] for t in report['threading']['transitions']))
        self.assertIs(k.thread_manager.contexts[2], k.thread_manager.waits[2].context)


if __name__ == '__main__':
    unittest.main()
