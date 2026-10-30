"""Real Unicorn commit and failure injection; synthetic owned thread setup."""
import copy
import unittest
from unittest import mock

import apt_init_3ds
import kernel_3ds
import thread_boot
import thread_wait_3ds
import wait_n_3ds
import wait_n_boot
from test_wait_n_3ds import PrepareTests
from unicorn import arm_const as arm
from unicorn.unicorn import UcError


class CommitTests(unittest.TestCase):
    def setUp(self):
        fixture = PrepareTests('runTest')
        fixture.setUp()
        self.f = fixture
        self.k, self.uc, self.runner = fixture.k, fixture.uc, fixture.runner
        self.m = self.k.thread_manager
        primary = self.m.primary
        tid = self.k.thread_id_allocator.allocate()
        self.child = kernel_3ds.ThreadState(primary.page_start + 0x200, tid, 1)
        self.m.threads[tid] = self.child
        self.m.status[primary.thread_id] = 'Ready'
        self.m.contexts[primary.thread_id] = self.uc.context_save()
        self.m.status[tid] = 'Running'
        self.m.current_id = tid
        self.k.thread_state = self.child
        self.uc.reg_write(arm.UC_ARM_REG_PC, 0x1080)

    def plan(self):
        result = wait_n_3ds.prepare(self.runner, self.uc)
        self.assertTrue(result['ok'], result)
        return result['plan']

    def model(self):
        return (copy.deepcopy(self.f.slot.as_record()), copy.deepcopy(self.k.event_registry.as_record()),
                copy.deepcopy(self.k.handles.as_record()), dict(self.m.status), self.m.current_id,
                bytes(self.child.initialized), bytes(self.child.kernel_written),
                bytes(self.uc.mem_read(self.f.address, 12)))

    def test_unique_winners_commit_only_expected_state(self):
        for winner in range(3):
            for i, event in enumerate(self.f.events):
                event.signaled = i == winner
            self.uc.reg_write(arm.UC_ARM_REG_R0, 0xFFFFFFFF)
            self.uc.reg_write(arm.UC_ARM_REG_R1, self.f.address)
            self.uc.reg_write(arm.UC_ARM_REG_PC, 0x1080)
            self.uc.reg_write(arm.UC_ARM_REG_R5, 0x12345678 + winner)
            before_model = self.model()
            before = thread_boot.snapshot(self.uc)
            pending = copy.deepcopy(self.f.slot.pending)
            plan = self.plan()
            result = wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)
            self.assertTrue(result['ok'], result)
            self.assertEqual((result['index'], result['handle']), (winner, self.f.refs[winner].handle))
            self.assertIs(result['backing'], self.f.events[winner])
            self.assertEqual([e.signaled for e in self.f.events], [False] * 3)
            self.assertEqual(self.f.slot.pending, pending)
            after = thread_boot.snapshot(self.uc)
            expected = copy.deepcopy(before)
            expected['gpr'].update(r0=0, r1=winner, pc=0x1084)
            self.assertEqual(after, expected)
            self.f.events[winner].signaled = True
            self.assertEqual(self.model(), before_model)

    def test_blocked_wait_and_primary_mutex_unchanged(self):
        primary = self.m.primary
        tid = self.k.thread_id_allocator.allocate()
        blocked = kernel_3ds.ThreadState(primary.page_start + 0x400, tid, 2)
        process = self.k.srv_service().notification_registry.records[self.k.process_identity.pid]
        sem = process.semaphore
        ctx = self.uc.context_save()
        wait = thread_wait_3ds.WaitState(blocked, sem, 88, 0x1000, 4, ctx, {}, 'test')
        self.m.threads[tid] = blocked
        self.m.status[tid] = 'WaitSynchAny'
        self.m.contexts[tid] = ctx
        self.m.waits[tid] = wait
        self.m.backing_waiters[sem] = {tid: wait}
        lock = self.k.service_registry['APT:A'].transport.server_backend.lock
        lock.holding_owner = primary
        lock.recursion = 1
        primary.held_mutexes.add(lock)
        snapshot = (bytes(ctx), copy.deepcopy(sem.as_record()), copy.deepcopy(lock.as_record()),
                    bytes(blocked.initialized), bytes(blocked.kernel_written), dict(self.m.status))
        result = wait_n_boot.execute(self.runner, self.uc, 0x1080, self.plan())
        self.assertTrue(result['ok'], result)
        self.assertIs(self.m.waits[tid], wait)
        self.assertIs(self.m.contexts[tid], ctx)
        self.assertIs(self.m.backing_waiters[sem][tid], wait)
        self.assertEqual(snapshot, (bytes(ctx), sem.as_record(), lock.as_record(),
                                   bytes(blocked.initialized), bytes(blocked.kernel_written), dict(self.m.status)))

    def test_register_write_failures_real_backend_and_rollback(self):
        for failing_reg in (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_PC):
            with self.subTest(reg=failing_reg):
                before, model, plan = thread_boot.snapshot(self.uc), self.model(), self.plan()
                real = self.uc.reg_write
                failed = []
                def injected(reg, value, failing_reg=failing_reg, failed=failed, real=real):
                    if reg == failing_reg and not failed:
                        failed.append(True)
                        real(reg, value)  # model an actual partial backend write
                        raise UcError(1)
                    return real(reg, value)
                with mock.patch.object(self.uc, 'reg_write', side_effect=injected):
                    result = wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)
                self.assertEqual(result['reason'], 'wait_n_failed_rolled_back')
                self.assertTrue(result['restoration_confirmed'])
                self.assertEqual(thread_boot.snapshot(self.uc), before)
                self.assertEqual(self.model(), model)

    def test_cpu_readback_failure_rolls_back(self):
        before, model, plan = thread_boot.snapshot(self.uc), self.model(), self.plan()
        real = thread_boot.snapshot
        count = []
        def injected(uc):
            count.append(1)
            if len(count) == 2:
                raise UcError(1)
            return real(uc)
        with mock.patch.object(thread_boot, 'snapshot', side_effect=injected):
            result = wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'wait_n_failed_rolled_back')
        self.assertEqual((thread_boot.snapshot(self.uc), self.model()), (before, model))

    def test_unconfirmed_cpu_restore_is_terminal(self):
        plan = self.plan()
        real = self.uc.reg_write
        def injected(reg, value):
            if reg == arm.UC_ARM_REG_R1:
                raise UcError(1)
            return real(reg, value)
        with mock.patch.object(self.uc, 'reg_write', side_effect=injected):
            result = wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'wait_n_rollback_failed')
        self.assertFalse(result['restoration_confirmed'])
        self.assertTrue(self.f.events[1].signaled)

    def test_partial_event_failure_restores_cpu_and_model(self):
        plan, before, model = self.plan(), thread_boot.snapshot(self.uc), self.model()
        real = apt_init_3ds.ServiceEventBacking.__setattr__
        failed = []
        def injected(obj, name, value):
            real(obj, name, value)
            if obj is self.f.events[1] and name == 'signaled' and value is False and not failed:
                failed.append(True)
                raise RuntimeError('partial event write')
        with mock.patch.object(apt_init_3ds.ServiceEventBacking, '__setattr__', injected):
            result = wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'wait_n_failed_rolled_back')
        self.assertTrue(result['restoration_confirmed'])
        self.assertEqual(thread_boot.snapshot(self.uc), before)
        self.assertEqual(self.model(), model)

    def test_event_restore_failure_is_terminal(self):
        plan = self.plan()
        real = apt_init_3ds.ServiceEventBacking.__setattr__
        def injected(obj, name, value):
            if obj is self.f.events[1] and name == 'signaled':
                if value is False:
                    real(obj, name, value)
                raise RuntimeError('event write fault')
            real(obj, name, value)
        with mock.patch.object(apt_init_3ds.ServiceEventBacking, '__setattr__', injected):
            result = wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'wait_n_rollback_failed')
        self.assertFalse(result['restoration_confirmed'])

    def test_invalidated_plan_fails_before_cpu_write(self):
        plan = self.plan()
        self.f.table.close(self.f.refs[0].handle)
        before, model = thread_boot.snapshot(self.uc), self.model()
        result = wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'wait_n_preflight_failed')
        self.assertEqual((thread_boot.snapshot(self.uc), self.model()), (before, model))

    def test_stale_and_foreign_thread_fail_closed(self):
        plan = self.plan()
        self.f.write_handles([self.f.refs[2].handle, self.f.refs[1].handle, self.f.refs[0].handle])
        before, model = thread_boot.snapshot(self.uc), self.model()
        self.assertEqual(wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)['reason'], 'wait_n_stale_plan')
        self.assertEqual((thread_boot.snapshot(self.uc), self.model()), (before, model))
        self.f.write_handles([r.handle for r in self.f.refs])
        plan = self.plan()
        self.f.events[1].signaled = False
        self.f.events[0].signaled = True
        before, model = thread_boot.snapshot(self.uc), self.model()
        self.assertEqual(wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)['reason'], 'wait_n_stale_plan')
        self.assertEqual((thread_boot.snapshot(self.uc), self.model()), (before, model))
        self.k.thread_state = copy.copy(self.child)
        self.assertEqual(wait_n_boot.execute(self.runner, self.uc, 0x1080, plan)['reason'], 'wait_n_thread_or_pc_invalid')
        self.assertEqual((thread_boot.snapshot(self.uc), self.model()), (before, model))


if __name__ == '__main__':
    unittest.main()
