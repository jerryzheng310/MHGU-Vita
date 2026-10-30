"""Guarded observer tests; no WaitSynchronizationN implementation."""
import copy
import struct
import unittest
from unittest import mock

from unicorn import UC_PROT_WRITE
from unicorn import arm_const as arm

import system_3ds
import thread_boot
import wait_n_diagnostic
from test_create_thread import fixture


class WaitNDiagnosticTests(unittest.TestCase):
    def run_boundary(self, enabled):
        original = thread_boot.observe
        def observe(runner, uc, pc):
            if pc == 0x10028C:
                uc.mem_write(0x102040, struct.pack('<III', 1, 2, 999))
                uc.reg_write(arm.UC_ARM_REG_R1, 0x102040)
                uc.reg_write(arm.UC_ARM_REG_R2, 3)
            original(runner, uc, pc)
        with mock.patch.object(thread_boot, 'observe', side_effect=observe):
            return fixture(waiting=True, wait_policy='notification-infinite', three=True,
                           third_stop_svc=0x25, diagnose_wait_n=enabled)

    def test_real_runner_opt_in_and_no_state_changes(self):
        k, runner, report = self.run_boundary(True)
        _, _, baseline = self.run_boundary(False)
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(baseline['stop_category'], 'svc_unhandled')
        self.assertNotIn('wait_n_input_observation', baseline['stop_detail'])
        obs = report['stop_detail']['wait_n_input_observation']
        self.assertTrue(obs['ok'])
        self.assertEqual(obs['raw_hex'], '0100000002000000e7030000')
        self.assertEqual([h['value'] for h in obs['handles']], [1, 2, 999])
        self.assertEqual([h['open'] for h in obs['handles']], [True, True, False])
        uc = runner.uc
        assert k.handles is not None and k.thread_manager is not None
        before = [uc.reg_read(i) for i in (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_PC)]
        memory = bytes(uc.mem_read(0x102040, 12))
        handles = {n: (id(o), o.closed, getattr(o, 'backing', None)) for n, o in k.handles.objects.items()}
        counts = (k.handles.created, k.handles.closed, k.clock_state)
        slots = {i: (bytes(t.initialized), bytes(t.kernel_written)) for i, t in k.thread_manager.threads.items()}
        self.assertEqual(wait_n_diagnostic.inspect(runner, uc, 0x10028C)['raw_hex'], obs['raw_hex'])
        self.assertEqual(before, [uc.reg_read(i) for i in (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_PC)])
        self.assertEqual(memory, bytes(uc.mem_read(0x102040, 12)))
        self.assertEqual(handles, {n: (id(o), o.closed, getattr(o, 'backing', None)) for n, o in k.handles.objects.items()})
        self.assertEqual(counts, (k.handles.created, k.handles.closed, k.clock_state))
        self.assertEqual(slots, {i: (bytes(t.initialized), bytes(t.kernel_written)) for i, t in k.thread_manager.threads.items()})

    def test_guard_rejections_and_short_read(self):
        k, runner, _ = self.run_boundary(True)
        uc = runner.uc
        read = wait_n_diagnostic.guarded_read
        ts = k.thread_state
        assert ts is not None
        self.assertEqual(read(runner, uc, ts.slot_base + 16, 4)['reason'], 'tls_uninitialized')
        self.assertEqual(read(runner, uc, ts.page_start + 0xE00, 4)['reason'], 'tls_unallocated_slot')
        self.assertEqual(read(runner, uc, system_3ds.CONFIG_MEMORY_VADDR + 0x100, 4)['reason'], 'config_memory_unknown_read')
        self.assertEqual(read(runner, uc, 0x40000000, 4)['reason'], 'not_mapped_readable')
        self.assertEqual(read(runner, uc, 0xFFFFFFFC, 12)['reason'], 'address_overflow')
        self.assertFalse(read(runner, uc, 0x102FFC, 12)['ok'])
        uc.mem_protect(0x102000, 0x1000, UC_PROT_WRITE)
        self.assertEqual(read(runner, uc, 0x102040, 12)['reason'], 'engine_not_mapped_readable')
        uc.mem_protect(0x102000, 0x1000, 3)
        with mock.patch.object(uc, 'mem_read', return_value=b'\x01'):
            self.assertEqual(read(runner, uc, 0x102040, 12)['reason'], 'engine_short_read')
        uc.reg_write(arm.UC_ARM_REG_R2, 4)
        self.assertEqual(wait_n_diagnostic.inspect(runner, uc, 0x10028C)['reason'], 'unsupported_count')

    def test_foreign_identity_has_no_side_effect_on_guard(self):
        k, runner, _ = self.run_boundary(True)
        assert k.thread_state is not None and k.thread_manager is not None
        before = copy.copy(k.thread_state)
        self.assertEqual(before.thread_id, k.thread_state.thread_id)
        self.assertFalse(k.thread_manager.owns(before))
        self.assertTrue(wait_n_diagnostic.guarded_read(runner, runner.uc, 0x102040, 12)['ok'])


if __name__ == '__main__':
    unittest.main()
