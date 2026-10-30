"""Read-only ClearEvent preflight with real Unicorn and kernel objects."""
import copy
import unittest

from unicorn import arm_const as arm

import apt_init_3ds
import clear_event_3ds
import event_3ds
from test_wait_n_3ds import PrepareTests


class ClearPrepareTests(unittest.TestCase):
    def setUp(self):
        self.f = PrepareTests('runTest')
        self.f.setUp()

    def select(self, handle):
        self.f.uc.reg_write(arm.UC_ARM_REG_R0, handle)

    def check(self, success):
        before = self.f.snapshot()
        result = clear_event_3ds.prepare(self.f.runner, self.f.uc)
        self.assertEqual(result['ok'], success, result)
        self.assertEqual(self.f.snapshot(), before)
        return result

    def test_real_events_both_states_ignore_stale_registers(self):
        for ref, backing in zip(self.f.refs, self.f.events, strict=True):
            for signaled in (False, True):
                backing.signaled = signaled
                self.select(ref.handle)
                for reg in (arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_R3, arm.UC_ARM_REG_R5):
                    self.f.uc.reg_write(reg, 0xDEADBEEF)
                plan = self.check(True)['plan']
                self.assertIs(plan.ref, ref)
                self.assertIs(plan.backing, backing)
                self.assertIs(plan.signaled, signaled)
                self.assertIs(plan.table, self.f.table)

    def test_foreign_and_invalid_are_rejected(self):
        f = self.f
        ref = f.refs[0]
        self.select(ref.handle)
        ref.owner_pid += 1
        self.check(False)
        ref.owner_pid -= 1
        original = ref.backing
        ref.backing = apt_init_3ds.ServiceEventBacking('APT:Notification')
        self.check(False)
        ref.backing = original
        app = f.refs[2].backing
        self.select(f.refs[2].handle)
        f.k.event_registry.live[app.object_id] = event_3ds.ApplicationEventBacking(f.k.event_registry, 1)
        self.check(False)
        f.k.event_registry.live[app.object_id] = app
        app.reset_type = 'Sticky'
        self.check(False)
        app.reset_type = 'OneShot'
        f.table.close(ref.handle)
        self.select(ref.handle)
        self.check(False)
        other = f.table.allocate('AddressArbiter', 0, 0)
        self.select(other.handle)
        self.check(False)
        self.select(0xFFFFFFFF)
        self.check(False)

    def test_foreign_namespace_same_number_is_not_identity(self):
        f = self.f
        foreign = PrepareTests('runTest')
        foreign.setUp()
        self.assertEqual(f.refs[2].handle, foreign.refs[2].handle)
        f.refs[2].backing = foreign.refs[2].backing
        self.select(f.refs[2].handle)
        self.check(False)
        self.assertIsNot(f.refs[2].backing, copy.copy(f.events[2]))


if __name__ == '__main__':
    unittest.main()
