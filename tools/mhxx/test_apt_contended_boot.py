"""Synthetic three-context deferred mutex wait, real Unicorn and report path."""
import json
import unittest
from unittest import mock

import apt_contended_3ds as model
import apt_contended_boot as boot
import thread_boot
from apt_lock_3ds import ServiceMutexRef
from test_apt_lock import lock_backing
from test_apt_mutex import fixture as apt_fixture
from test_create_thread import fixture as thread_fixture
from unicorn import arm_const as arm
from unicorn.unicorn import UcError


def fixture():
    source, old_handle = apt_fixture()
    assert source.handles is not None
    ref = source.handles.lookup(old_handle)
    assert isinstance(ref, ServiceMutexRef)
    def setup(runner, uc):
        k = runner.kernel
        assert k.handles is not None and k.process_identity is not None and k.thread_manager is not None
        k.service_registry['APT:A'] = source.service_registry['APT:A']
        ref.handle = 200
        ref.owner_pid = k.process_identity.pid
        k.handles.objects[200] = ref
        b = lock_backing(k)
        b.holding_owner = k.thread_manager.primary
        b.recursion, b.priority = 1, 48
        k.thread_manager.primary.held_mutexes.add(b)
        # Synthetic program literal for child 3, after child 2 already blocked.
        uc.mem_write(0x100240, (200).to_bytes(4, 'little'))
    k, runner, _ = thread_fixture(waiting=True, wait_policy='notification-infinite', three=True,
                                   three_wait=True, before_second_request=setup)
    assert k.thread_manager is not None and k.thread_state is not None
    k.mutex_waits = model.PROFILE
    k.thread_manager.priorities[k.thread_state.thread_id] = 47
    k.thread_manager.nominal_priorities[k.thread_state.thread_id] = 47
    return k, runner


class DeferredTests(unittest.TestCase):
    def test_real_context_switch_and_report(self):
        k, runner = fixture()
        m = k.thread_manager
        assert m is not None and k.thread_state is not None
        child = k.thread_state
        old_wait = m.waits[2]
        pc = runner.uc.reg_read(arm.UC_ARM_REG_PC)
        self.assertEqual(pc, 0x100298)
        before_output = bytes(runner.uc.mem_read(0x102038, 4))
        self.assertTrue(boot.request(runner, runner.uc, pc, bytes.fromhex('240000ef'), 'arm', 4)['ok'])
        result = boot.apply_transition(runner, runner.uc)
        self.assertTrue(result['ok'], result)
        self.assertEqual(m.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
        self.assertIs(k.thread_state, m.primary)
        self.assertIs(m.waits[2], old_wait)
        self.assertEqual(old_wait.backing.count, 0)
        b = lock_backing(k)
        self.assertIs(b.waiters[0], child)
        self.assertIn(b, child.pending_mutexes)
        self.assertEqual((b.priority, m.priorities[1], b.recursion), (47, 47, 1))
        self.assertIs(b.holding_owner, m.primary)
        self.assertEqual(thread_boot.snapshot(runner.uc), m.transitions[1]['parent_saved_context']['architecture'])
        self.assertNotEqual(thread_boot.snapshot(runner.uc), m.transitions[0]['parent_saved_context']['architecture'])
        self.assertEqual(bytes(runner.uc.mem_read(0x102038, 4)), before_output)
        report = thread_boot.record(runner)
        assert report is not None
        json.dumps(report)
        self.assertEqual(len(report['blocked_wait_evidence']), 2)
        self.assertTrue(all(w['tls_bytes_unchanged_while_blocked'] for w in report['blocked_wait_evidence']))
        self.assertTrue(all(not w['result_ready'] and not w['timer_scheduled'] for w in report['blocked_wait_evidence']))
        self.assertFalse(m.exclusive['trusted'])
        # Execute precisely one actual owner instruction after the deferred transaction.
        runner.stopped = False
        parent_pc = runner.uc.reg_read(arm.UC_ARM_REG_PC)
        runner.uc.emu_start(parent_pc, 0, count=1)
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), parent_pc + 4)

    def test_context_failures_and_rollback(self):
        for fail_child_restore in (False, True):
            with self.subTest(fail_child_restore=fail_child_restore):
                k, runner = fixture()
                m = k.thread_manager
                assert m is not None and k.thread_state is not None
                b = lock_backing(k)
                state = (dict(m.waits), dict(m.backing_waiters), dict(m.contexts), dict(m.status),
                         dict(m.priorities), list(m.mutex_reschedules), b.waiters, b.priority,
                         set(k.thread_state.pending_mutexes), thread_boot.snapshot(runner.uc))
                pc = state[-1]['gpr']['pc']
                runner.stopped = False
                self.assertTrue(boot.request(runner, runner.uc, pc, bytes.fromhex('240000ef'), 'arm', 4)['ok'])
                original = runner.uc.context_restore
                calls = 0
                def restore(ctx, saved_restore=original, fail_recovery=fail_child_restore):
                    nonlocal calls
                    calls += 1
                    if calls == 1:
                        saved_restore(ctx)  # backend changed CPU before reporting failure
                        raise UcError(7)
                    if fail_recovery:
                        raise UcError(7)
                    return saved_restore(ctx)
                with mock.patch.object(runner.uc, 'context_restore', side_effect=restore):
                    result = boot.apply_transition(runner, runner.uc)
                self.assertEqual(result['reason'], 'contended_context_rollback_failed' if fail_child_restore
                                 else 'contended_context_failed')
                self.assertEqual(result['restoration_confirmed'], not fail_child_restore)
                self.assertTrue(runner.stopped)
                self.assertEqual(runner.stop_category, result['reason'])
                self.assertEqual(state[:-1], (m.waits, m.backing_waiters, m.contexts, m.status,
                                               m.priorities, m.mutex_reschedules, b.waiters, b.priority,
                                               k.thread_state.pending_mutexes))
                if not fail_child_restore:
                    self.assertEqual(thread_boot.snapshot(runner.uc), state[-1])
                self.assertFalse(m.exclusive['trusted'])


if __name__ == '__main__':
    unittest.main()
