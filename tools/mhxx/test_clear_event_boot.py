"""ClearEvent transactions against real Unicorn and typed kernel objects."""
import copy
import unittest
from unittest import mock

from unicorn import arm_const as arm
from unicorn.unicorn import UcError

import apt_init_3ds
import clear_event_3ds
import clear_event_boot
import thread_boot
from test_wait_n_boot import CommitTests


class ClearCommitTests(unittest.TestCase):
    def setUp(self):
        self.f = CommitTests('runTest')
        self.f.setUp()
        self.uc, self.k, self.runner = self.f.uc, self.f.k, self.f.runner

    def plan(self, index=1):
        self.uc.reg_write(arm.UC_ARM_REG_R0, self.f.f.refs[index].handle)
        result = clear_event_3ds.prepare(self.runner, self.uc)
        self.assertTrue(result['ok'], result)
        return result['plan']

    def test_events_and_poison_registers(self):
        for index in (0, 1, 2):
            for signal in (False, True):
                event = self.f.f.events[index]
                event.signaled = signal
                self.uc.reg_write(arm.UC_ARM_REG_PC, 0x1080)
                for reg in (arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_R3, arm.UC_ARM_REG_R5):
                    self.uc.reg_write(reg, 0xDEADBEEF)
                plan = self.plan(index)
                before, model = thread_boot.snapshot(self.uc), self.f.model()
                result = clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)
                self.assertTrue(result['ok'], result)
                self.assertIs(result['backing'], event)
                expected = copy.deepcopy(before)
                expected['gpr'].update(r0=0, pc=0x1084)
                self.assertEqual(thread_boot.snapshot(self.uc), expected)
                self.assertFalse(event.signaled)
                event.signaled = signal
                self.assertEqual(self.f.model(), model)

    def test_primary_and_snapshot_failure(self):
        self.k.thread_state = self.f.m.primary
        self.f.m.current_id = self.f.m.primary.thread_id
        self.f.m.status[self.f.m.primary.thread_id] = 'Running'
        plan = self.plan()
        model = self.f.model()
        with mock.patch.object(thread_boot, 'snapshot', side_effect=UcError(1)):
            result = clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'clear_event_preflight_exception')
        self.assertEqual(self.f.model(), model)
        self.assertTrue(clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)['ok'])

    def test_event_restore_failure(self):
        self.f.f.events[1].signaled = True
        plan = self.plan()
        real = apt_init_3ds.ServiceEventBacking.__setattr__
        def injected(obj, name, value):
            if obj is plan.backing and name == 'signaled':
                if value is False:
                    real(obj, name, value)
                raise RuntimeError('event fault')
            real(obj, name, value)
        with mock.patch.object(apt_init_3ds.ServiceEventBacking, '__setattr__', injected):
            result = clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'clear_event_rollback_failed')
        self.assertFalse(result['restoration_confirmed'])

    def test_revalidation_and_thread(self):
        plan = self.plan()
        self.f.f.events[1].signaled = not plan.signaled
        self.assertEqual(clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)['reason'], 'clear_event_stale_plan')
        plan = self.plan()
        self.k.thread_state = copy.copy(self.f.child)
        self.assertEqual(clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)['reason'],
                         'clear_event_thread_or_pc_invalid')
        self.k.thread_state = self.f.child
        self.f.f.table.close(plan.handle)
        self.assertEqual(clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)['reason'],
                         'clear_event_preflight_failed')
        self.uc.reg_write(arm.UC_ARM_REG_R0, 0xFFFFFFFF)
        self.assertFalse(clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)['ok'])

    def test_real_register_partial_write_and_rollback(self):
        for reg in (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_PC):
            plan = self.plan()
            before, model = thread_boot.snapshot(self.uc), self.f.model()
            real, failed = self.uc.reg_write, []
            def injected(which, value, reg=reg, failed=failed, real=real):
                if which == reg and not failed:
                    failed.append(True)
                    real(which, value)
                    raise UcError(1)
                return real(which, value)
            with mock.patch.object(self.uc, 'reg_write', side_effect=injected):
                result = clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)
            self.assertEqual(result['reason'], 'clear_event_failed_rolled_back')
            self.assertTrue(result['restoration_confirmed'])
            self.assertEqual((thread_boot.snapshot(self.uc), self.f.model()), (before, model))

    def test_restore_failure_is_terminal(self):
        plan = self.plan()
        real = self.uc.reg_write
        def injected(reg, value):
            if reg == arm.UC_ARM_REG_PC:
                raise UcError(1)
            return real(reg, value)
        with mock.patch.object(self.uc, 'reg_write', side_effect=injected):
            result = clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'clear_event_rollback_failed')
        self.assertFalse(result['restoration_confirmed'])

    def test_partial_event_failure_and_restore(self):
        self.f.f.events[1].signaled = True
        plan = self.plan()
        before, model = thread_boot.snapshot(self.uc), self.f.model()
        real, failed = apt_init_3ds.ServiceEventBacking.__setattr__, []
        def injected(obj, name, value):
            real(obj, name, value)
            if obj is plan.backing and name == 'signaled' and value is False and not failed:
                failed.append(True)
                raise RuntimeError('partial event write')
        with mock.patch.object(apt_init_3ds.ServiceEventBacking, '__setattr__', injected):
            result = clear_event_boot.execute(self.runner, self.uc, 0x1080, plan)
        self.assertEqual(result['reason'], 'clear_event_failed_rolled_back')
        self.assertTrue(result['restoration_confirmed'])
        self.assertEqual((thread_boot.snapshot(self.uc), self.f.model()), (before, model))


if __name__ == '__main__':
    unittest.main()
