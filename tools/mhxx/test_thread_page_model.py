"""Internal slot planning only; this does not enable a runtime scheduler profile."""
import copy
import unittest

import kernel_3ds
import threading_3ds
from test_create_thread import fixture


class PageSlotPlanTests(unittest.TestCase):
    def setUp(self):
        self.kernel, _, _ = fixture(policy='none')
        main = self.kernel.thread_state
        assert main is not None
        self.manager = threading_3ds.ThreadManager(main, 48, implementation_capacity=8)
        self.kernel.thread_manager = self.manager
        self.inputs = {'priority': 47, 'entry': 0x100200, 'arg': 0x102020,
                       'stack': 0x102100, 'processor': 0xFFFFFFFE}

    def add(self, tid, slot, status='WaitSynchAny'):
        manager = self.manager
        state = kernel_3ds.ThreadState(manager.primary.page_start + 0x200 * slot, tid, slot)
        manager.threads[tid] = state
        manager.status[tid] = status
        manager.priorities[tid] = 24
        manager.nominal_priorities[tid] = 24
        assert self.kernel.thread_id_allocator is not None
        self.kernel.thread_id_allocator._next = max(self.kernel.thread_id_allocator._next, tid + 1)
        return state

    def test_slot_two_and_capacity_separation(self):
        self.add(2, 1)
        plan = self.manager.validate(self.kernel, self.inputs)
        self.assertTrue(plan['ok'])
        self.assertEqual((plan['slot_index'], plan['tls_base']), (2, 0x1FF82400))
        resource = self.manager.as_record(self.kernel)['resource']
        self.assertEqual((resource['maximum'], resource['implementation_capacity']), (32, 8))
        self.assertNotEqual(self.manager.as_record(self.kernel)['policy'], 'create-preempt-core0')

    def test_lowest_unused_slot(self):
        self.add(2, 2)
        self.add(3, 4)
        plan = self.manager.validate(self.kernel, self.inputs)
        self.assertTrue(plan['ok'])
        self.assertEqual(plan['slot_index'], 1)

    def test_duplicate_bad_owner_full_and_ready_fail_closed(self):
        self.add(2, 1)
        duplicate = self.add(3, 1)
        before = copy.deepcopy(self.manager.as_record(self.kernel))
        self.assertFalse(self.manager.validate(self.kernel, self.inputs)['ok'])
        self.assertEqual(before, self.manager.as_record(self.kernel))
        duplicate.slot_base += 0x200
        self.manager.status[3] = 'Ready'
        self.assertFalse(self.manager.validate(self.kernel, self.inputs)['ok'])
        self.manager.status[3] = 'WaitSynchAny'
        self.assertFalse(self.manager.validate(self.kernel, self.inputs)['ok'])
        duplicate.slot_index = 2
        for slot in range(3, 8):
            self.add(slot + 1, slot)
        self.assertFalse(self.manager.validate(self.kernel, self.inputs)['ok'])

    def test_legacy_capacity_two_and_running_main_required(self):
        self.manager.implementation_capacity = 2
        self.add(2, 1)
        self.assertEqual(self.manager.validate(self.kernel, self.inputs)['reason'], 'secondary_capacity_or_caller')
        del self.manager.threads[2]
        del self.manager.status[2]
        self.manager.status[1] = 'Ready'
        self.assertFalse(self.manager.validate(self.kernel, self.inputs)['ok'])

    def test_public_policy_rejects_unverified_wait_state(self):
        self.kernel.threading = 'create-preempt-core0-page8'
        self.add(2, 1)
        self.assertEqual(self.manager.validate(self.kernel, self.inputs)['reason'], 'unsupported_unverified_blocked_thread')
        self.manager.waits[2] = object()
        self.assertEqual(self.manager.validate(self.kernel, self.inputs)['reason'], 'unsupported_unverified_blocked_thread')

    def test_invalid_capacity(self):
        for value in (0, 9, True):
            with self.subTest(value=value), self.assertRaises(ValueError):
                threading_3ds.ThreadManager(self.manager.primary, 48, value)


if __name__ == '__main__':
    unittest.main()
