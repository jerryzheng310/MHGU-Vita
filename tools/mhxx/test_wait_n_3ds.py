"""Provisional WaitN preparation, using real kernel objects and Unicorn."""
import copy
import struct
import unittest
from types import SimpleNamespace
from typing import Any

import apt_init_3ds
import event_3ds
import kernel_3ds
import resource_3ds
import wait_n_3ds
from test_service_handles import EXHEADER
from unicorn import UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_WRITE
from unicorn import arm_const as arm
from unicorn.unicorn import Uc


class PrepareTests(unittest.TestCase):
    def setUp(self):
        self.k: Any = kernel_3ds.Kernel3DS('minimal-srv-connect',
            process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
            thread_context='kernel-tls', fp_context='kernel-enabled-vfp', threading='create-preempt-core0',
            srv_protocol='app-notifications', service_handles='apt-a',
            apt_lock='get-lock-attr0', apt_init='application-first',
            sync_objects='mutex-create-unlocked', mutex_waits='apt-unlocked',
            sync_events='event-create-oneshot',
            resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'test'))
        self.k.allocate_main_thread([])
        self.table = self.k.handles
        self.slot = self.k.service_registry['APT:A'].transport.server_backend.application
        self.slot.initialize(0x300, 0, 1)
        self.events = [self.slot.notification_event, self.slot.parameter_event]
        self.refs = []
        for backing in self.events:
            ref = apt_init_3ds.ServiceEventRef(backing, self.k.process_identity.pid, 0, 0)
            self.table.allocate('ServiceEventRef', 0, 0, session=ref)
            self.refs.append(ref)
        registry = self.k.event_registry
        backing = event_3ds.ApplicationEventBacking(registry, 1)
        ref = event_3ds.EventRef(backing, 0, 0)
        self.table.allocate('ApplicationEventRef', 0, 0, session=ref)
        registry.publish(backing)
        self.events.append(backing)
        self.refs.append(ref)
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.mem_map(0x1000, 0x1000)
        self.address = 0x1040
        self.runner = SimpleNamespace(kernel=self.k, _guest_byte_readable=self.readable)
        for reg, value in ((arm.UC_ARM_REG_R0, 0xFFFFFFFF), (arm.UC_ARM_REG_R1, self.address),
                           (arm.UC_ARM_REG_R2, 3), (arm.UC_ARM_REG_R3, 0),
                           (arm.UC_ARM_REG_R4, 0xFFFFFFFF), (arm.UC_ARM_REG_R5, 0xDEADBEEF)):
            self.uc.reg_write(reg, value)
        self.write_handles([ref.handle for ref in self.refs])

    @staticmethod
    def readable(address):
        return (True, None, None) if 0x1000 <= address < 0x2000 else (False, 'not_mapped_readable', None)

    def write_handles(self, values):
        self.uc.mem_write(self.address, struct.pack('<III', *values))

    def snapshot(self):
        return (copy.deepcopy(self.slot.as_record()), copy.deepcopy(self.k.event_registry.as_record()),
                copy.deepcopy(self.table.as_record()), bytes(self.uc.mem_read(self.address, 12)),
                tuple(self.uc.reg_read(reg) for reg in (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1,
                    arm.UC_ARM_REG_R2, arm.UC_ARM_REG_R3, arm.UC_ARM_REG_R4, arm.UC_ARM_REG_R5)))

    def reject_unchanged(self):
        before = self.snapshot()
        self.assertFalse(wait_n_3ds.prepare(self.runner, self.uc)['ok'])
        self.assertEqual(before, self.snapshot())

    def test_winners_and_reordering_are_read_only(self):
        for winner in range(3):
            for i, event in enumerate(self.events):
                event.signaled = i == winner
            for order in ((0, 1, 2), (2, 0, 1)):
                self.write_handles([self.refs[i].handle for i in order])
                before = self.snapshot()
                result = wait_n_3ds.prepare(self.runner, self.uc)
                self.assertTrue(result['ok'], result)
                self.assertEqual(result['plan'].winner, order.index(winner))
                self.assertIs(result['plan'].backings[result['plan'].winner], self.events[winner])
                self.assertEqual(before, self.snapshot())
                self.assertIsNotNone(self.slot.pending)

    def test_arguments_ready_counts_and_duplicates(self):
        for reg, bad in ((arm.UC_ARM_REG_R0, 0), (arm.UC_ARM_REG_R4, 0),
                         (arm.UC_ARM_REG_R2, 2), (arm.UC_ARM_REG_R3, 1)):
            old = self.uc.reg_read(reg)
            self.uc.reg_write(reg, bad)
            self.reject_unchanged()
            self.uc.reg_write(reg, old)
        self.events[1].signaled = False
        self.reject_unchanged()
        self.events[0].signaled = self.events[1].signaled = True
        self.reject_unchanged()
        self.events[0].signaled = False
        self.write_handles([self.refs[0].handle, self.refs[0].handle, self.refs[2].handle])
        self.reject_unchanged()
        alias = apt_init_3ds.ServiceEventRef(self.events[0], self.k.process_identity.pid, 0, 0)
        self.table.allocate('ServiceEventRef', 0, 0, session=alias)
        self.write_handles([self.refs[0].handle, alias.handle, self.refs[2].handle])
        self.reject_unchanged()

    def test_invalid_refs_and_foreign_backings(self):
        self.write_handles([self.refs[0].handle, 99999, self.refs[2].handle])
        self.reject_unchanged()
        self.write_handles([r.handle for r in self.refs])
        self.refs[0].owner_pid += 1
        self.reject_unchanged()
        self.refs[0].owner_pid -= 1
        original = self.refs[0].backing
        self.refs[0].backing = apt_init_3ds.ServiceEventBacking('APT:Notification')
        self.reject_unchanged()
        self.refs[0].backing = original
        app = self.refs[2].backing
        self.k.event_registry.live[app.object_id] = event_3ds.ApplicationEventBacking(self.k.event_registry, 1)
        self.reject_unchanged()
        self.k.event_registry.live[app.object_id] = app
        app.reset_type = 'Sticky'
        self.reject_unchanged()
        app.reset_type = 'OneShot'
        self.table.close(self.refs[0].handle)
        self.reject_unchanged()
        arbiter = self.table.allocate('AddressArbiter', 0, 0)
        self.write_handles([arbiter.handle, self.refs[1].handle, self.refs[2].handle])
        self.reject_unchanged()

    def test_guarded_read_failures(self):
        self.uc.reg_write(arm.UC_ARM_REG_R1, 0x1FFC)
        self.reject_unchanged()
        self.uc.reg_write(arm.UC_ARM_REG_R1, 0xFFFFFFFC)
        self.reject_unchanged()
        self.uc.reg_write(arm.UC_ARM_REG_R1, self.address)
        self.runner._guest_byte_readable = lambda a: (False, 'tls_uninitialized', None)
        self.reject_unchanged()
        self.runner._guest_byte_readable = self.readable
        self.uc.mem_protect(0x1000, 0x1000, UC_PROT_WRITE)
        result = wait_n_3ds.prepare(self.runner, self.uc)
        self.assertEqual(result['reason'], 'engine_not_mapped_readable')


if __name__ == '__main__':
    unittest.main()
