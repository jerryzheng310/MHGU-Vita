"""Isolated host experiment with real Unicorn; no game execution."""
import unittest
from unittest import mock

from unicorn import UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_READ, UC_PROT_WRITE
from unicorn.unicorn import Uc

import kernel_3ds as k3
import notification_3ds
import resource_3ds
import system_3ds
import thread_wait_3ds
import tls_zero_boot as tz
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_exheader
from test_create_thread import fixture


class ReversibleSlotTests(unittest.TestCase):
    def setUp(self):
        exheader = bytearray(make_exheader(text=(0x100000, 1, 0x600), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
        exheader[0x20E], exheader[0x20F] = 0x34, 0x30
        ps = k3.ProcessState.from_exheader(bytes(exheader))
        self.k = k3.Kernel3DS('minimal-srv-connect', process_state=ps, thread_context='kernel-tls',
                            fp_context='kernel-enabled-vfp', resource_limits='application-commit',
                            resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
                            system_state=system_3ds.select_profile(bytes(exheader), 'old3ds-exheader'),
                            memory_control='application-linear', handle_ops='current-thread-duplicate',
                            thread_queries='current-id', threading='create-preempt-core0')
        self.main = self.k.allocate_main_thread([])
        manager = self.k.thread_manager
        assert manager is not None
        self.m = manager
        mm = k3.GuestMemoryMap()
        mm.register(0x100000, 0x1000, 5, k3.MEMSTATE_CODE, 'code')
        mm.register(0x102000, 0x1000, 3, k3.MEMSTATE_PRIVATE, 'stack')
        mm.finalize()
        self.k.memory_map = mm
        self.inputs = {'priority': 24, 'entry': 0x100200, 'arg': 0, 'stack': 0x102100, 'processor': 0}
        self.plan = self.m.validate(self.k, self.inputs)
        self.assertTrue(self.plan['ok'], self.plan)
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.mem_map(self.main.page_start, 0x1000, UC_PROT_READ | UC_PROT_WRITE)
        for i in range(3):
            self.uc.mem_write(self.main.page_start + i * 0x200, bytes([0x41 + i]) * 0x200)
        self.c = tz.prepare_candidate(self.k, self.inputs, self.plan, self.uc)

    def reserve(self):
        return tz.reserve(self.k, self.uc, self.inputs, self.plan, self.c)

    def assert_original(self):
        for i in range(3):
            self.assertEqual(bytes(self.uc.mem_read(self.main.page_start + i * 0x200, 0x200)), bytes([0x41 + i]) * 0x200)
        self.assertEqual(bytes(self.c.initialized), bytes(0x200))
        self.assertEqual(bytes(self.c.kernel_written), bytes(0x200))
        self.assertEqual(self.c.kernel_writes, [])

    def test_success_and_full_rollback(self):
        r = self.reserve()
        receipt = tz.zero(r)
        self.assertEqual(bytes(self.uc.mem_read(self.c.slot_base, 512)), bytes(512))
        self.assertEqual(bytes(self.c.initialized), bytes(512))
        self.assertEqual(bytes(self.c.kernel_written), b'\1' * 512)
        self.assertEqual(bytes(self.uc.mem_read(self.main.slot_base, 512)), b'A' * 512)
        self.assertEqual(bytes(self.uc.mem_read(self.c.slot_end(), 512)), b'C' * 512)
        self.assertIn('not hardware', receipt.source)
        with self.assertRaises(tz.TLSZeroError):
            tz.zero(r)
        tz.rollback(receipt)
        self.assert_original()
        with self.assertRaises(tz.TLSZeroError):
            tz.zero(r)
        with self.assertRaises(tz.TLSZeroError):
            self.reserve()

    def test_reject_existing_known_and_bad_plan(self):
        for field in ('initialized', 'kernel_written'):
            getattr(self.c, field)[0] = 1
            with self.assertRaises(tz.TLSZeroError):
                self.reserve()
            getattr(self.c, field)[0] = 0
        bad = dict(self.plan, thread_id=88)
        with self.assertRaises(tz.TLSZeroError):
            tz.reserve(self.k, self.uc, self.inputs, bad, self.c)
        self.assert_original()

    def test_foreign_candidate_owner_and_bounds(self):
        for candidate in (self.main, k3.ThreadState(self.main.page_start + 0x400, self.c.thread_id, 2),
                          k3.ThreadState(self.c.slot_base, self.c.thread_id + 1, 1),
                          k3.ThreadState(self.c.slot_base, self.c.thread_id, 1)):
            with self.assertRaises(tz.TLSZeroError):
                tz.reserve(self.k, self.uc, self.inputs, self.plan, candidate)
        self.m.threads[self.c.thread_id] = self.c
        with self.assertRaises(tz.TLSZeroError):
            self.reserve()
        self.assert_original()

    def test_unmapped_and_readonly_page_rejected(self):
        tz.cancel(self.k, self.c)
        for mapped in (False, True):
            uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
            if mapped:
                uc.mem_map(self.main.page_start, 0x1000, UC_PROT_READ)
            candidate = tz.prepare_candidate(self.k, self.inputs, self.plan, uc)
            with self.assertRaises(tz.TLSZeroError):
                tz.reserve(self.k, uc, self.inputs, self.plan, candidate)
            tz.cancel(self.k, candidate)
        self.assert_original()

    def test_unknown_prior_thread_history_is_refused(self):
        allocator = self.k.thread_id_allocator
        assert allocator is not None
        allocator.allocate()
        with self.assertRaises(tz.TLSZeroError):
            self.reserve()
        self.assert_original()

    def test_reservation_exclusivity_and_stale(self):
        r = self.reserve()
        with self.assertRaises(tz.TLSZeroError):
            self.reserve()
        self.m.current_id = 99
        with self.assertRaises(tz.TLSZeroError):
            tz.zero(r)
        self.assert_original()

    def test_partial_write_failure_rolls_back(self):
        r = self.reserve()
        real = self.uc.mem_write
        calls = 0
        def write(addr, data):
            nonlocal calls
            calls += 1
            if calls == 1:
                real(addr, bytes(data[:19]))
                raise RuntimeError('injected partial write')
            return real(addr, data)
        with mock.patch.object(self.uc, 'mem_write', side_effect=write), self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_failed_rolled_back$'):
            tz.zero(r)
        self.assert_original()
        self.assertEqual(r.state, 'rolled_back')

    def test_zero_readback_failure_rolls_back(self):
        r = self.reserve()
        real = self.uc.mem_read
        calls = 0
        def read(addr, size):
            nonlocal calls
            calls += 1
            data = real(addr, size)
            if calls == 2:
                raise RuntimeError('injected zero readback failure')
            return data
        with mock.patch.object(self.uc, 'mem_read', side_effect=read), self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_failed_rolled_back$'):
            tz.zero(r)
        self.assert_original()

    def test_zero_readback_mismatch_rolls_back(self):
        r = self.reserve()
        real = self.uc.mem_read
        calls = 0
        def read(addr, size):
            nonlocal calls
            calls += 1
            data = real(addr, size)
            return b'X' + bytes(data[1:]) if calls == 2 else data
        with mock.patch.object(self.uc, 'mem_read', side_effect=read), self.assertRaisesRegex(
                tz.TLSZeroError, '^tls_zero_failed_rolled_back$'):
            tz.zero(r)
        self.assert_original()

    def test_mark_partial_failure_rolls_back(self):
        r = self.reserve()
        def mark(*args):
            self.c.kernel_written[0] = 1
            self.c.initialized[2] = 1
            self.c.kernel_writes.append({'partial': True})
            raise RuntimeError('injected partial mark')
        with mock.patch.object(self.c, 'record_kernel_write', side_effect=mark), self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_failed_rolled_back$'):
            tz.zero(r)
        self.assert_original()

    def test_rollback_write_or_read_failure_terminal(self):
        r = self.reserve()
        receipt = tz.zero(r)
        with mock.patch.object(self.uc, 'mem_write', side_effect=RuntimeError('fail restore')), self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_rollback_failed$'):
            tz.rollback(receipt)
        self.assertEqual(r.state, 'rollback_failed')
        self.assertIs(getattr(self.m, '_tls_zero_reservation', None), r)

    def test_rollback_readback_failure_is_terminal(self):
        r = self.reserve()
        receipt = tz.zero(r)
        with mock.patch.object(self.uc, 'mem_read', side_effect=RuntimeError('readback failed')), self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_rollback_failed$'):
            tz.rollback(receipt)
        self.assertEqual(r.state, 'rollback_failed')
        self.assertIs(getattr(self.m, '_tls_zero_reservation', None), r)

    def test_rollback_mask_failure_is_terminal(self):
        r = self.reserve()
        receipt = tz.zero(r)
        class BadMask(bytearray):
            def __setitem__(self, key, value):
                raise RuntimeError('mask restore failed')
        self.c.kernel_written = BadMask(self.c.kernel_written)
        with self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_rollback_failed$'):
            tz.rollback(receipt)
        self.assertEqual(r.state, 'rollback_failed')
        self.assertIs(getattr(self.m, '_tls_zero_reservation', None), r)

    def test_published_candidate_never_overwritten(self):
        r = self.reserve()
        receipt = tz.zero(r)
        self.m.threads[self.c.thread_id] = self.c
        self.uc.mem_write(self.c.slot_base, b'G')
        with self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_rollback_failed$'):
            tz.rollback(receipt)
        self.assertEqual(bytes(self.uc.mem_read(self.c.slot_base, 1)), b'G')

    def test_cross_engine_receipt_identity(self):
        r = self.reserve()
        receipt = tz.zero(r)
        other = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        other.mem_map(self.main.page_start, 0x1000)
        other.mem_write(self.c.slot_base, b'Z' * 512)
        r.uc = other
        with self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_rollback_failed$'):
            tz.rollback(receipt)
        self.assertEqual(bytes(other.mem_read(self.c.slot_base, 512)), b'Z' * 512)
        # Failed capability is terminal even if someone restores its engine.
        r.uc = self.uc
        with self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_rollback_failed$'):
            tz.rollback(receipt)
        self.assertEqual(bytes(other.mem_read(self.c.slot_base, 512)), b'Z' * 512)
        self.assertEqual(bytes(self.uc.mem_read(self.c.slot_base, 512)), bytes(512))


class ThirdSlotTests(unittest.TestCase):
    def setUp(self):
        self.k, self.runner, _ = fixture(policy='create-preempt-core0-page8', waiting=True,
                                         wait_policy='notification-infinite')
        manager = self.k.thread_manager
        assert manager is not None
        self.m = manager
        self.uc = self.runner.uc
        self.inputs = {'priority': 25, 'entry': 0x100200, 'arg': 0, 'stack': 0x102100, 'processor': 0}
        self.plan = self.m.validate(self.k, self.inputs)
        self.assertTrue(self.plan['ok'])
        self.assertEqual((self.plan['thread_id'], self.plan['slot_index']), (3, 2))
        self.addr = self.plan['tls_base']
        self.uc.mem_write(self.addr, b'\xa6' * 512)  # synthetic free-slot fixture sentinel
        self.before = self.snapshot()

    def snapshot(self):
        return (tz._graph(self.k),
                tuple((id(t), bytes(self.uc.mem_read(t.slot_base, 512)), bytes(t.initialized),
                       bytes(t.kernel_written), tuple(map(str, t.kernel_writes))) for t in self.m.threads.values()),
                bytes(self.uc.mem_read(self.addr, 512)),
                tuple((name, hasattr(self.m, name), id(getattr(self.m, name, None))) for name in tz._FIELDS))

    def candidate(self):
        return tz.prepare_candidate(self.k, self.inputs, self.plan, self.uc)

    def test_child3_full_rollback_and_fresh_retry(self):
        child2 = self.m.threads[2]
        context = self.m.contexts[2]
        self.assertEqual(self.m.status[2], 'WaitSynchAny')
        candidate = self.candidate()
        r = tz.reserve(self.k, self.uc, self.inputs, self.plan, candidate)
        receipt = tz.zero(r)
        self.assertEqual(bytes(self.uc.mem_read(self.addr, 512)), bytes(512))
        self.assertNotIn(candidate.thread_id, self.m.threads)
        self.assertIs(self.m.threads[2], child2)
        self.assertIs(self.m.contexts[2], context)
        self.assertEqual(tz._graph(self.k), self.before[0])
        self.assertEqual(self.snapshot()[1], self.before[1])
        tz.rollback(receipt)
        self.assertEqual(self.snapshot(), self.before)
        with self.assertRaises(tz.TLSZeroError):
            tz.rollback(receipt)
        candidate2 = self.candidate()
        self.assertIsNot(candidate, candidate2)
        r2 = tz.reserve(self.k, self.uc, self.inputs, self.plan, candidate2)
        with self.assertRaises(tz.TLSZeroError):
            tz.rollback(receipt)
        tz.cancel(self.k, candidate2, r2)
        self.assertEqual(self.snapshot(), self.before)

    def test_child3_partial_write_and_partial_mask_restore_everything(self):
        for failure in ('write', 'mask'):
            candidate = self.candidate()
            r = tz.reserve(self.k, self.uc, self.inputs, self.plan, candidate)
            if failure == 'write':
                real = self.uc.mem_write
                calls = 0
                def partial_write(addr, data, real=real):
                    nonlocal calls
                    calls += 1
                    if calls == 1:
                        real(addr, bytes(data[:13]))
                        raise RuntimeError('partial write')
                    return real(addr, data)
                patch = mock.patch.object(self.uc, 'mem_write', side_effect=partial_write)
            else:
                def partial_mask(*args, candidate=candidate):
                    candidate.initialized[2] = 1
                    candidate.kernel_written[3] = 1
                    candidate.kernel_writes.append({'partial': 1})
                    raise RuntimeError('partial mask')
                patch = mock.patch.object(candidate, 'record_kernel_write', side_effect=partial_mask)
            with patch, self.assertRaisesRegex(tz.TLSZeroError, '^tls_zero_failed_rolled_back$'):
                tz.zero(r)
            self.assertEqual(self.snapshot(), self.before)
            self.assertEqual(bytes(candidate.initialized), bytes(512))
            self.assertEqual(bytes(candidate.kernel_written), bytes(512))
            self.assertEqual(candidate.kernel_writes, [])

    def test_cancel_failed_reserve_and_do_not_cancel_other_reservation(self):
        candidate = self.candidate()
        other = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        other.mem_map(self.m.primary.page_start, 0x1000)
        with self.assertRaises(tz.TLSZeroError):
            tz.reserve(self.k, other, self.inputs, self.plan, candidate)
        tz.cancel(self.k, candidate)
        self.assertEqual(self.snapshot(), self.before)
        candidate = self.candidate()
        r = tz.reserve(self.k, self.uc, self.inputs, self.plan, candidate)
        with self.assertRaises(tz.TLSZeroError):
            tz.cancel(self.k, candidate)
        with self.assertRaises(tz.TLSZeroError):
            tz.cancel(self.k, self.m.threads[2], r)
        tz.cancel(self.k, candidate, r)
        self.assertEqual(self.snapshot(), self.before)

    def test_duplicate_and_missing_old_thread_fail_closed(self):
        child = self.m.threads[2]
        original_slot, original_tid = child.slot_index, child.thread_id
        child.slot_index = 0
        with self.assertRaises(tz.TLSZeroError):
            self.candidate()
        child.slot_index = original_slot
        child.thread_id = self.m.primary.thread_id
        with self.assertRaises(tz.TLSZeroError):
            self.candidate()
        child.thread_id = original_tid
        del self.m.threads[2]
        with self.assertRaises(tz.TLSZeroError):
            self.candidate()

    def test_restore_prior_transient_attribute_identity(self):
        old = set()
        self.m.__dict__['_tls_zero_burned_slots'] = old
        self.m.__dict__['_tls_zero_candidate'] = None
        expected = self.snapshot()
        candidate = self.candidate()
        r = tz.reserve(self.k, self.uc, self.inputs, self.plan, candidate)
        tz.rollback(tz.zero(r))
        self.assertEqual(self.snapshot(), expected)
        self.assertIs(getattr(self.m, '_tls_zero_burned_slots', None), old)

    def test_existing_backing_mismatch_refused_before_reservation(self):
        wait = self.m.waits[2]
        old_backing = wait.backing
        old_map = self.m.backing_waiters[old_backing]
        wait.backing = notification_3ds.NotificationSemaphore()  # inconsistent rebind
        try:
            with self.assertRaisesRegex(tz.TLSZeroError, '^unverified_blocked_wait_binding$'):
                tz._graph(self.k)
            with self.assertRaises(tz.TLSZeroError):
                self.candidate()
        finally:
            wait.backing = old_backing
        with self.assertRaisesRegex(tz.TLSZeroError, '^unverified_blocked_wait_binding$'):
            del self.m.backing_waiters[old_backing]
            tz._graph(self.k)
        self.m.backing_waiters[old_backing] = old_map
        candidate = self.candidate()  # restored fixture accepts a fresh candidate
        tz.cancel(self.k, candidate)
        self.assertEqual(self.snapshot(), self.before)

    def test_rebound_backing_after_reservation_rejects_and_bytes_untouched(self):
        wait = self.m.waits[2]
        old_backing = wait.backing
        candidate = self.candidate()
        r = tz.reserve(self.k, self.uc, self.inputs, self.plan, candidate)
        foreign = notification_3ds.NotificationSemaphore()  # a different real semaphore
        wait.backing = foreign
        self.m.backing_waiters[foreign] = self.m.backing_waiters.pop(old_backing)
        try:
            with self.assertRaisesRegex(tz.TLSZeroError, '^invalid_or_stale_reservation$'):
                r.validate()
            with self.assertRaisesRegex(tz.TLSZeroError, '^invalid_or_stale_reservation$'):
                tz.zero(r)
            with self.assertRaisesRegex(tz.TLSZeroError, '^invalid_cancel$'):
                tz.cancel(self.k, candidate, r)  # cancel must not silently repair the rebind
            self.assertEqual(bytes(self.uc.mem_read(self.addr, 512)), b'\xa6' * 512)
            self.assertEqual(bytes(candidate.initialized), bytes(512))
            self.assertEqual(bytes(candidate.kernel_written), bytes(512))
            self.assertEqual(candidate.kernel_writes, [])
            for thread, expected in zip(self.m.threads.values(), self.before[1]):
                self.assertEqual(bytes(self.uc.mem_read(thread.slot_base, 512)), expected[1])
        finally:
            wait.backing = old_backing
            self.m.backing_waiters[old_backing] = self.m.backing_waiters.pop(foreign)
        tz.cancel(self.k, candidate, r)  # restored fixture: original reservation transient restored
        self.assertEqual(self.snapshot(), self.before)
        self.assertIs(self.m.backing_waiters[old_backing][2], wait)

    def test_backing_waiters_map_replacements_rejected(self):
        wait = self.m.waits[2]
        old_backing = wait.backing
        old_map = self.m.backing_waiters[old_backing]
        other = notification_3ds.NotificationSemaphore()
        candidate = self.candidate()
        r = tz.reserve(self.k, self.uc, self.inputs, self.plan, candidate)
        try:
            # New container with equal value contents still breaks the frozen map identity.
            self.m.backing_waiters[old_backing] = {2: wait}
            self.assertIsNot(self.m.backing_waiters[old_backing], old_map)
            with self.assertRaises(tz.TLSZeroError):
                r.validate()
            self.m.backing_waiters[old_backing] = old_map
            # Removing the backing entry breaks the forward binding check.
            del self.m.backing_waiters[old_backing]
            with self.assertRaises(tz.TLSZeroError):
                r.validate()
            self.m.backing_waiters[old_backing] = old_map
            # A foreign WaitState with equal field values but different identity.
            foreign_wait = thread_wait_3ds.WaitState(wait.thread, old_backing, wait.original_handle,
                wait.trap_pc, wait.deferred_resume_pc - wait.trap_pc, wait.context, wait.context_record,
                wait.tls_bytes_sha256_at_block)
            self.m.backing_waiters[old_backing][2] = foreign_wait
            with self.assertRaises(tz.TLSZeroError):
                r.validate()
            self.m.backing_waiters[old_backing][2] = wait
            # A reverse pseudo-entry under a different real backing key.
            self.m.backing_waiters[other] = {2: wait}
            with self.assertRaises(tz.TLSZeroError):
                r.validate()
            del self.m.backing_waiters[other]
            self.assertEqual(bytes(self.uc.mem_read(self.addr, 512)), b'\xa6' * 512)
            self.assertEqual(bytes(candidate.initialized), bytes(512))
            self.assertEqual(bytes(candidate.kernel_written), bytes(512))
            self.assertEqual(candidate.kernel_writes, [])
        finally:
            self.m.backing_waiters.pop(other, None)
        tz.cancel(self.k, candidate, r)
        self.assertEqual(self.snapshot(), self.before)
        self.assertIs(self.m.backing_waiters[old_backing][2], wait)


if __name__ == '__main__':
    unittest.main()
