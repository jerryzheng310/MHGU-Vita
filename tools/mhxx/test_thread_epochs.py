"""Three real Unicorn contexts and per-creation archive attribution."""
import copy
import hashlib
import unittest
from unittest import mock

from unicorn import arm_const as arm

import code_boot
import kernel_3ds
import thread_boot
import thread_wait_boot
from test_create_thread import fixture


class ThreeThreadEpochTests(unittest.TestCase):
    def test_real_three_thread_preemption_and_archives(self):
        kernel, runner, report = fixture(waiting=True, wait_policy='notification-infinite', three=True)
        manager = kernel.thread_manager
        assert manager is not None and kernel.handles is not None
        self.assertEqual((report['stop_category'], report['pc_at_stop']), ('svc_unhandled', 0x10028C))
        self.assertEqual(manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        first, second = report['threading']['transitions']
        self.assertTrue(first['parent_saved_context_still_held'])
        self.assertTrue(second['parent_saved_context_still_held'])
        self.assertNotEqual(first['parent_saved_context']['unicorn_context_sha256'],
                            second['parent_saved_context']['unicorn_context_sha256'])
        for transition in (first, second):
            archived = manager.creation_context_archives_by_child[transition['to_thread_id']]
            self.assertEqual(hashlib.sha256(bytes(archived)).hexdigest(),
                             transition['parent_saved_context']['unicorn_context_sha256'])
        self.assertIs(manager.creation_context_archives[1], manager.contexts[1])
        self.assertIs(manager.contexts[1], manager.creation_context_archives_by_child[3])
        self.assertIsNot(manager.creation_context_archives_by_child[2], manager.contexts[1])
        for tid, slot in ((1, 0x1FF82000), (2, 0x1FF82200), (3, 0x1FF82400)):
            self.assertEqual(manager.threads[tid].slot_base, slot)
        child = manager.threads[3]
        self.assertIs(kernel.thread_state, child)
        ref = kernel.handles.lookup(second['handle'])
        self.assertIsInstance(ref, kernel_3ds.ThreadRef)
        assert isinstance(ref, kernel_3ds.ThreadRef)
        self.assertIs(ref.backing, child)
        initial = second['child_initial_context']['architecture']
        self.assertEqual((initial['gpr']['r0'], initial['gpr']['pc'], initial['gpr']['sp'],
                          initial['gpr']['cpsr']), (0x102020, 0x100280, 0x102120, 0x10))
        self.assertEqual((initial['tpidruro'], initial['tpidrurw']), (0x1FF82400, 0))
        self.assertEqual(initial['d0_d15'], [0] * 16)
        self.assertEqual((initial['fpscr'], initial['fpexc']), (0x03C00000, 0x40000000))
        self.assertEqual(second['child_tls_at_creation']['known_bytes'], 0)
        self.assertEqual((sum(child.initialized), sum(child.kernel_written)), (4, 0))
        self.assertEqual(bytes(child.initialized[:4]), b'\1' * 4)
        wait = report['threading']['blocked_wait_evidence'][0]
        self.assertTrue(wait['saved_blocked_context_unchanged'])
        self.assertTrue(wait['tls_bytes_unchanged_while_blocked'])
        self.assertEqual(manager.threads[2].initialized[:4], b'\1' * 4)
        self.assertEqual(sum(manager.threads[2].kernel_written), 0)
        self.assertEqual(manager.waits[2].backing.count, 0)
        parent = second['parent_saved_context']['architecture']['gpr']
        self.assertEqual((parent['r0'], parent['r1'], parent['pc']), (0, second['handle'], 0x100110))
        output = second['parent_output']
        self.assertEqual(output['status'], 'NativeOutStorePending')
        self.assertFalse(output['hle_wrote_output'])
        self.assertEqual(output['run_end_bytes_hex'], '00000000')
        self.assertFalse(output['watch']['captures'])
        self.assertEqual(report['threading']['entries_observed'][1]['tpidruro'], 0x1FF82400)
        mrc = report['threading']['native_mrc_observations']
        self.assertEqual([(event['thread_id'], event['mrc_pc']) for event in mrc],
                         [(1, 0x100000), (2, 0x100200), (3, 0x100280)])
        self.assertEqual(mrc[-1]['value_after'], 0x1FF82400)
        self.assertEqual(report['threading']['native_tls_write_samples'][3][0]['value'], 0x66)
        self.assertEqual(report['instruction_count'], 52)
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R4), 0x1FF82400)

    def test_mrc_sampling_survives_prior_thread_burst(self):
        kernel, runner, report = fixture(policy='create-preempt-core0-page8', waiting=True,
                                         wait_policy='notification-infinite', three=True, mrc_burst=18)
        events = report['threading']['native_mrc_observations']
        self.assertEqual(sum(e['thread_id'] == 1 for e in events), 16)
        self.assertEqual([e['thread_id'] for e in events[-2:]], [2, 3])
        event = events[-1]
        self.assertEqual((event['mrc_pc'], event['next_pc'], event['destination_register'], event['value_after']),
                         (0x100280, 0x100284, 'r4', 0x1FF82400))
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R4), event['value_after'])
        sampling = report['threading']['native_mrc_sampling']
        self.assertEqual(sampling['suppressed_by_thread'][1], 2)
        self.assertEqual((sampling['limit_per_thread'], sampling['total_limit']), (16, 128))
        self.assertEqual(sampling['sampled_by_thread'], {1: 16, 2: 1, 3: 1})
        assert kernel.thread_manager is not None
        self.assertIs(kernel.thread_state, kernel.thread_manager.threads[3])

    def test_each_thread_has_independent_bounded_burst(self):
        _, _, report = fixture(policy='create-preempt-core0-page8', waiting=True,
                               wait_policy='notification-infinite', three=True, budget=300,
                               mrc_burst=20, child_mrc_burst=20)
        threading = report['threading']
        events = threading['native_mrc_observations']
        self.assertEqual([e['thread_id'] for e in events], [1] * 16 + [2] * 16 + [3] * 16)
        self.assertEqual(threading['native_mrc_sampling']['suppressed_by_thread'], {1: 4, 2: 4, 3: 4})
        self.assertLessEqual(len(events), threading['native_mrc_sampling']['total_limit'])
        for event in events:
            self.assertEqual(event['value_after'], 0x1FF82000 + (event['thread_id'] - 1) * 0x200)

    def test_identity_collision_and_repeated_hooks_do_not_reattribute(self):
        original = thread_boot.observe
        seen = []
        def observe(runner, uc, pc):
            if pc == 0x100284 and not seen:
                seen.append(True)
                real = runner.kernel.thread_state
                runner.kernel.thread_state = copy.copy(real)  # same TID, not manager-owned
                try:
                    original(runner, uc, pc)
                finally:
                    runner.kernel.thread_state = real
            original(runner, uc, pc)
            original(runner, uc, pc)  # same completed object must not be sampled twice
        with mock.patch.object(thread_boot, 'observe', side_effect=observe):
            _, _, report = fixture(waiting=True, wait_policy='notification-infinite', three=True)
        self.assertEqual(seen, [True])
        self.assertEqual([e['thread_id'] for e in report['threading']['native_mrc_observations']], [1, 2])

    def test_mrc_mismatch_does_not_publish_thread_sample(self):
        original = code_boot.Runner._close_pending_mrc
        def close(runner, uc):
            if runner._pending_mrc['pc'] == 0x100280:
                read = uc.reg_read
                with mock.patch.object(uc, 'reg_read', side_effect=lambda reg: 0 if reg == arm.UC_ARM_REG_R4 else read(reg)):
                    return original(runner, uc)
            return original(runner, uc)
        with mock.patch.object(code_boot.Runner, '_close_pending_mrc', close):
            _, _, report = fixture(waiting=True, wait_policy='notification-infinite', three=True)
        self.assertEqual(report['stop_category'], 'cp15_native_mismatch')
        self.assertNotIn(3, [e['thread_id'] for e in report['threading']['native_mrc_observations']])

    def test_no_stale_mrc_at_child_three_first_hook(self):
        _, _, report = fixture(waiting=True, wait_policy='notification-infinite', three=True, budget=49)
        self.assertEqual(report['stop_category'], 'stopped_budget')
        self.assertEqual([e['thread_id'] for e in report['threading']['entries_observed']], [2, 3])
        self.assertNotIn(3, [e['thread_id'] for e in report['threading']['native_mrc_observations']])

    def test_second_creation_restore_failures_do_not_publish(self):
        for failure, reason in (('prepare_save_fail', 'thread_context_prepare_failed'),
                                ('prepare_fail', 'thread_context_prepare_failed'),
                                ('rollback_fail', 'context_rollback_failed')):
            with self.subTest(failure=failure):
                kernel, _, report = fixture(waiting=True, wait_policy='notification-infinite', three=True,
                                            failure=failure, failure_on_second=True)
                manager = kernel.thread_manager
                assert manager is not None and kernel.handles is not None and kernel.thread_id_allocator is not None
                self.assertEqual(report['stop_category'], reason)
                self.assertEqual(manager.status, {1: 'Running', 2: 'WaitSynchAny'})
                self.assertEqual(list(manager.creation_context_archives_by_child), [2])
                self.assertEqual([thread.slot_index for thread in manager.threads.values()], [0, 1])
                self.assertIs(manager.waits[2].thread, manager.threads[2])
                self.assertIs(manager.backing_waiters[manager.waits[2].backing][2], manager.waits[2])
                self.assertEqual(manager.waits[2].backing.count, 0)
                self.assertEqual(kernel.thread_id_allocator.issued, [1, 2])
                self.assertEqual((kernel.handles.created, kernel.handles.closed, kernel.handles._next_handle), (2, 0, 3))
                self.assertEqual(report['stop_detail']['restoration_confirmed'], failure != 'rollback_fail')
                self.assertEqual(report['stop_detail']['terminal_mismatch'], failure == 'rollback_fail')
                self.assertTrue(report['threading']['blocked_wait_evidence'][0]['saved_blocked_context_unchanged'])
                self.assertTrue(report['threading']['blocked_wait_evidence'][0]['tls_bytes_unchanged_while_blocked'])

    def test_later_epoch_wait_is_fail_closed(self):
        kernel, runner, _ = fixture(waiting=True, wait_policy='notification-infinite', three=True)
        assert kernel.thread_manager is not None
        runner.uc.reg_write(arm.UC_ARM_REG_R0, 1)
        runner.uc.reg_write(arm.UC_ARM_REG_R2, 0xFFFFFFFF)
        runner.uc.reg_write(arm.UC_ARM_REG_R3, 0xFFFFFFFF)
        with mock.patch.object(runner, 'stop') as stop:
            thread_wait_boot.request(runner, runner.uc, 0x10028C, bytes.fromhex('240000ef'), 'arm', 4)
        self.assertEqual(stop.call_args.args[0], 'thread_wait_failclosed')
        self.assertEqual(stop.call_args.args[1]['reason'], 'unsupported_notification_wait_creation_epoch')
        self.assertEqual(kernel.thread_manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})


if __name__ == '__main__':
    unittest.main()
