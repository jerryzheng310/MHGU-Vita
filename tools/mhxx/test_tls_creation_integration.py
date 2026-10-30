"""Internal opt-in only: generated ARM fixture, real Kernel/Manager/Unicorn."""
import contextlib
import copy
import hashlib
import struct
import unittest
from unittest import mock

from unicorn import arm_const as arm

import kernel_3ds
import test_thread_creation_transaction as creation_tests
import thread_boot
import thread_creation_transaction as creation
import tls_allocation_3ds as tls
from test_create_thread import fixture


def integration_fixture(policy='azahar-zero-slot', three=False):
    apply, observe, checkpoint = thread_boot.apply_transition, thread_boot.observe, creation.checkpoint
    captures, reads, reserved = [], [], []

    def transition(runner, uc):
        m, plan = runner.kernel.thread_manager, runner.pending_thread_transition['plan']
        if plan['thread_id'] == 2:
            for slot in range(1, 8):
                uc.mem_write(m.primary.page_start + slot * 512, bytes([0xA0 + slot]) * 512)
        # Preserve the original generated fixture's stores/wait: branch through
        # an added MRC + actual LDR [TLS+0x184], then back to entry+4.
        if policy != 'none' or not three or plan['thread_id'] == 3:
            entry = plan['entry']
            cave = 0x100600 + (plan['thread_id'] - 2) * 0x20
            branch = 0xEA000000 | (((cave - entry - 8) // 4) & 0xFFFFFF)
            back = 0xEA000000 | (((entry + 4 - cave - 16) // 4) & 0xFFFFFF)
            uc.mem_write(entry, struct.pack('<I', branch))
            uc.mem_write(cave, struct.pack('<III', 0xEE1D4F70, 0xE5949184, back))
        before = bytes(uc.mem_read(m.primary.page_start, 0x1000))
        apply(runner, uc, tls_allocation=policy)
        if not runner.stopped:
            child = runner.kernel.thread_state
            offset = child.slot_base - m.primary.page_start
            expected = before[:offset] + bytes(512) + before[offset + 512:] if policy != 'none' else before
            assert bytes(uc.mem_read(m.primary.page_start, 0x1000)) == expected
            captures.append((before, copy.deepcopy(m.transitions[-1])))

    def checked(tx, stage):
        checkpoint(tx, stage)
        if stage == 'candidate_reserved':
            reserved.append(tx)
        if stage == 'tls_zero_completed':
            assert thread_boot.snapshot(tx.uc) == tx.architecture
            assert tx.kernel.thread_state is tx.parent
            assert not tx.manager.owns(tx.candidate)
            assert bytes(tx.uc.mem_read(tx.candidate.slot_base, 512)) == bytes(512)
            assert not any(tx.candidate.initialized)
            assert bytes(tx.candidate.kernel_written) == b'\1' * 512

    def observed(runner, uc, pc):
        observe(runner, uc, pc)
        if pc in (0x100608, 0x100628):
            reads.append({'pc': pc, 'owner': runner.kernel.thread_state.thread_id,
                          'value': uc.reg_read(arm.UC_ARM_REG_R9),
                          'tpidruro': uc.cpr_read(15, 0, 13, 0, 3, 0, False)})

    with (mock.patch.object(thread_boot, 'apply_transition', side_effect=transition),
          mock.patch.object(thread_boot, 'observe', side_effect=observed),
          mock.patch.object(creation, 'checkpoint', side_effect=checked)):
        k, runner, report = fixture(policy='create-preempt-core0-page8', waiting=three,
                                    wait_policy='notification-infinite' if three else 'none', three=three)
    return k, runner, report, captures, reads, reserved


class TLSCreationIntegrationTests(unittest.TestCase):
    def test_real_child2_and_child3_ldr_zero_and_precise_allocation_delta(self):
        for three in (False, True):
            with self.subTest(three=three):
                k, runner, report, captures, reads, transactions = integration_fixture(three=three)
                assert k.thread_manager is not None and k.thread_state is not None
                m = k.thread_manager
                self.assertEqual(report['stop_category'], 'svc_unhandled')
                self.assertEqual([r['owner'] for r in reads], [2, 3] if three else [2])
                self.assertTrue(all(r['value'] == 0 for r in reads))
                self.assertTrue(all(r['tpidruro'] == m.threads[r['owner']].slot_base for r in reads))
                self.assertEqual(len(captures), 2 if three else 1)
                self.assertTrue(all(tx.committed for tx in transactions))
                for before, transition in captures:
                    tid = transition['to_thread_id']
                    record = transition['tls_allocation']
                    self.assertEqual((record['policy'], record['address'], record['size']),
                                     ('azahar-zero-slot', m.threads[tid].slot_base, 512))
                    self.assertEqual(record['source'], tls.SOURCE)
                    self.assertEqual(record['source_file_sha256'], tls.SOURCE_FILE_SHA256)
                    self.assertTrue(record['write_completed'] and record['readback_verified'] and record['before_child_entry'])
                    self.assertEqual(record['before_sha256'], hashlib.sha256(bytes([0xA0 + tid - 1]) * 512).hexdigest())
                    self.assertEqual(record['after_sha256'], hashlib.sha256(bytes(512)).hexdigest())
                    self.assertEqual(record['zero_sha256'], record['after_sha256'])
                    self.assertEqual(transition['child_tls_at_creation']['known_bytes'], 512)
                    self.assertEqual(hashlib.sha256(bytes(m.creation_context_archives_by_child[tid])).hexdigest(),
                                     transition['parent_saved_context']['unicorn_context_sha256'])
                    self.assertEqual(sum(m.threads[tid].initialized), 4)
                    self.assertEqual(sum(m.threads[tid].kernel_written), 512)
                    self.assertEqual(m.threads[tid].kernel_writes, [tls.provenance(record['address'])])
                    samples = report['threading']['native_tls_write_samples'][tid]
                    self.assertEqual(len(samples), 1)
                    self.assertEqual((samples[0]['thread_id'], samples[0]['address'], samples[0]['value']),
                                     (tid, record['address'], 0x66 if tid == 3 else 0x55))
                    self.assertEqual(bytes(runner.uc.mem_read(record['address'] + 0x184, 4)), bytes(4))
                    self.assertEqual(transition['parent_saved_context']['architecture']['gpr']['r1'], transition['handle'])
                    self.assertNotEqual(before, bytes(0x1000))
                self.assertTrue(all(t['parent_saved_context_still_held'] for t in report['threading']['transitions']))
                self.assertEqual(bytes(runner.uc.mem_read(m.primary.slot_base, 4)), b'\x44\0\0\0')
                self.assertEqual((sum(m.primary.initialized), sum(m.primary.kernel_written)), (4, 0))
                self.assertFalse(runner._guest_byte_readable(m.primary.slot_base + 0x184)[0])
                self.assertEqual(bytes(runner.uc.mem_read(m.primary.page_start + 0xE00, 512)), b'\xa7' * 512)
                if three:
                    self.assertEqual(m.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
                    self.assertIs(m.waits[2].context, m.contexts[2])
                    self.assertIs(m.backing_waiters[m.waits[2].backing][2], m.waits[2])
                    self.assertEqual(m.waits[2].backing.count, 0)
                    self.assertEqual(bytes(runner.uc.mem_read(m.threads[2].slot_base, 4)), b'\x55\0\0\0')
                    self.assertTrue(report['threading']['blocked_wait_evidence'][0]['saved_blocked_context_unchanged'])
                    self.assertTrue(report['threading']['blocked_wait_evidence'][0]['tls_bytes_unchanged_while_blocked'])
                    self.assertIsNot(m.creation_context_archives_by_child[2], m.creation_context_archives_by_child[3])

    def test_default_none_keeps_same_unknown_ldr_failclosed_and_no_record(self):
        for three in (False, True):
            with self.subTest(three=three):
                k, _, report, captures, reads, _ = integration_fixture(policy='none', three=three)
                assert k.thread_state is not None
                self.assertEqual(report['stop_category'], 'tls_uninitialized_read')
                self.assertEqual(report['stop_detail']['addr'], k.thread_state.slot_base + 0x184)
                self.assertEqual(report['pc_at_stop'], 0x100624 if three else 0x100604)
                self.assertEqual(reads, [])
                self.assertEqual(sum(k.thread_state.kernel_written), 0)
                self.assertTrue(all('tls_allocation' not in t for _, t in captures))

    def test_after_zero_creation_failures_restore_nonzero_slot_and_full_graph(self):
        faults = ('restore2', 'handle_before', 'handle_after', 'tid_before', 'tid_after',
                  'handle_allocation', 'tid_allocation', 'before_publication', 'model_published',
                  'owner_published', 'before_observers', 'observers_prepared', 'transition_recorded',
                  'event_recorded', 'commit_verification', 'bind_after', 'close_after', 'thread_record',
                  'context_record', 'conserved_after', 'primary_report', 'exclusive_after', 'observer_read',
                  'tls_zero_completed')
        for second in (False, True):
            for fault in faults:
                with self.subTest(second=second, fault=fault):
                    seen, candidates = [], {}
                    checkpoint = creation.checkpoint
                    def checked(tx, stage, checkpoint=checkpoint, seen=seen, candidates=candidates):
                        checkpoint(tx, stage)
                        if stage == 'candidate_reserved':
                            c = tx.candidate
                            candidates[c.thread_id] = (c.initialized, c.kernel_written, c.kernel_writes)
                        if stage == 'tls_zero_completed':
                            seen.append(tx)
                            self.assertEqual(bytes(tx.uc.mem_read(tx.candidate.slot_base, 512)), bytes(512))
                    with mock.patch.object(creation, 'checkpoint', side_effect=checked):
                        creation_tests.CreationTransactionTests().exercise(fault, second, tls_allocation='azahar-zero-slot')
                    self.assertEqual([tx.candidate.thread_id for tx in seen], [3 if second else 2])
                    tx, = seen
                    c = tx.candidate
                    self.assertTrue(tx.closed)
                    self.assertFalse(tx.committed)
                    for current, original in zip((c.initialized, c.kernel_written, c.kernel_writes),
                                                 candidates[c.thread_id], strict=True):
                        self.assertIs(current, original)
                    self.assertFalse(any(c.initialized) or any(c.kernel_written) or c.kernel_writes)
                    self.assertEqual(bytes(tx.uc.mem_read(c.slot_base, 512)), b'\xa7' * 512)

    def zero_fault(self, fault, second):
        apply, checkpoint = thread_boot.apply_transition, creation.checkpoint
        hits = []

        def intercepted(runner, uc):
            pending = runner.pending_thread_transition
            if (pending['plan']['thread_id'] == 3) != second:
                return apply(runner, uc)
            k, m, address = runner.kernel, runner.kernel.thread_manager, pending['plan']['tls_base']
            uc.mem_write(address, b'\xb6' * 512)
            uc.mem_write(m.primary.page_start + 0xE00, b'\xd9' * 512)
            arch = thread_boot.snapshot(uc)
            before = creation_tests.witness(runner, uc)
            candidate = []
            with contextlib.ExitStack() as stack:
                write, read, mark = uc.mem_write, uc.mem_read, kernel_3ds.ThreadState.record_kernel_write
                zero_written = False
                failed = False

                def write_slot(addr, data):
                    nonlocal zero_written, failed
                    if addr == address and data == bytes(512) and not failed:
                        zero_written = True
                        if fault in ('partial_write', 'partial_silent', 'unrecoverable'):
                            write(addr, bytes(data[:17]))
                            failed = True
                            if fault != 'partial_silent':
                                raise RuntimeError('partial zero write')
                            return
                    if fault == 'unrecoverable' and failed:
                        raise RuntimeError('slot recovery unavailable')
                    return write(addr, data)

                def read_slot(addr, size):
                    nonlocal failed
                    data = read(addr, size)
                    if (addr == address and size == 512 and zero_written and not failed
                            and fault in ('readback', 'readback_mismatch')):
                        failed = True
                        if fault == 'readback':
                            raise RuntimeError('fresh zero readback unavailable')
                        return b'X' + bytes(data[1:])
                    return data

                def mark_slot(thread, *args, **kwargs):
                    if thread.slot_base == address and fault.startswith('mask'):
                        thread.initialized[3] = 1
                        thread.kernel_written[9] = 1
                        thread.kernel_writes.append({'partial': True})
                        if fault == 'mask_throw':
                            raise RuntimeError('partial mask failure')
                        return 512
                    return mark(thread, *args, **kwargs)

                def checked(tx, stage):
                    checkpoint(tx, stage)
                    if stage == 'candidate_reserved':
                        candidate.append((tx.candidate, tx.candidate.initialized, tx.candidate.kernel_written,
                                          tx.candidate.kernel_writes))
                stack.enter_context(mock.patch.object(uc, 'mem_write', side_effect=write_slot))
                stack.enter_context(mock.patch.object(uc, 'mem_read', side_effect=read_slot))
                stack.enter_context(mock.patch.object(kernel_3ds.ThreadState, 'record_kernel_write', mark_slot))
                stack.enter_context(mock.patch.object(creation, 'checkpoint', side_effect=checked))
                apply(runner, uc, tls_allocation='azahar-zero-slot')
            self.assertTrue(zero_written)
            self.assertEqual(thread_boot.snapshot(uc), arch)
            if fault == 'unrecoverable':
                self.assertEqual(runner.stop_category, 'context_rollback_failed')
                self.assertIsNone(runner.stop_detail['transaction_committed'])
                self.assertFalse(runner.stop_detail['restoration_confirmed'])
                actual = creation_tests.witness(runner, uc)
                self.assertEqual(actual[:-1], before[:-1])
                offset = address - m.primary.page_start
                expected = before[-1][:offset] + bytes(17) + b'\xb6' * (512 - 17) + before[-1][offset + 512:]
                self.assertEqual(actual[-1], expected)
                self.assertEqual(bytes(uc.mem_read(address, 512)), bytes(17) + b'\xb6' * (512 - 17))
            else:
                self.assertEqual(runner.stop_category, 'thread_context_prepare_failed', runner.stop_detail)
                self.assertIs(runner.stop_detail['transaction_committed'], False)
                self.assertTrue(runner.stop_detail['restoration_confirmed'])
                self.assertEqual(creation_tests.witness(runner, uc), before)
            child, guest, kernel, writes = candidate[0]
            self.assertIs(child.initialized, guest)
            self.assertIs(child.kernel_written, kernel)
            self.assertIs(child.kernel_writes, writes)
            self.assertFalse(any(guest) or any(kernel) or writes)
            self.assertNotIn(child.thread_id, m.threads)
            self.assertEqual(k.thread_id_allocator.issued, [1, 2] if second else [1])
            hits.append(True)

        with mock.patch.object(thread_boot, 'apply_transition', side_effect=intercepted):
            fixture(policy='create-preempt-core0-page8', poison=True, waiting=second,
                    wait_policy='notification-infinite' if second else 'none', three=second)
        self.assertEqual(hits, [True])

    def test_zero_write_readback_mark_failures_and_terminal_recovery(self):
        for second in (False, True):
            for fault in ('partial_write', 'partial_silent', 'readback', 'readback_mismatch',
                          'mask_throw', 'mask_silent', 'unrecoverable'):
                with self.subTest(second=second, fault=fault):
                    self.zero_fault(fault, second)

    def test_unrecoverable_child_restore_after_zero_is_terminal(self):
        for second in (False, True):
            with self.subTest(second=second):
                creation_tests.CreationTransactionTests().exercise(
                    'restore2', second, recovery_fails=True, tls_allocation='azahar-zero-slot')

    def test_unknown_policy_is_rejected_not_none_fallback(self):
        for second in (False, True):
            for policy in ('bad-policy', None):
                with self.subTest(second=second, policy=policy):
                    with mock.patch.object(tls, 'write_zero_slot', wraps=tls.write_zero_slot) as write:
                        _, _, report = creation_tests.CreationTransactionTests().exercise(
                            'unused_fault', second, tls_allocation=policy)
                        write.assert_not_called()
                    self.assertEqual(report['stop_detail']['error'], 'unknown_child_tls_allocation_policy')

    def test_published_or_duplicate_initialization_never_overwrites_guest_data(self):
        _, runner, _, _, _, transactions = integration_fixture(three=True)
        for tx in transactions:
            before = bytes(runner.uc.mem_read(tx.candidate.slot_base, 512))
            with mock.patch.object(runner.uc, 'mem_write', wraps=runner.uc.mem_write) as write:
                with self.assertRaisesRegex(RuntimeError, 'invalid_or_repeated'):
                    tx.initialize_tls('azahar-zero-slot')
                with self.assertRaises(RuntimeError):
                    tx.reserve_candidate(tx.candidate)
                with self.assertRaisesRegex(RuntimeError, 'no longer reversible'):
                    tx.rollback()
                write.assert_not_called()
            self.assertEqual(bytes(runner.uc.mem_read(tx.candidate.slot_base, 512)), before)

    def test_initialization_and_reservation_are_one_shot_including_failed_transactions(self):
        checkpoint = creation.checkpoint
        transactions = []
        def checked(tx, stage):
            checkpoint(tx, stage)
            if stage == 'tls_zero_completed':
                transactions.append(tx)
                with mock.patch.object(tx.uc, 'mem_write', wraps=tx.uc.mem_write) as write:
                    with self.assertRaisesRegex(RuntimeError, 'invalid_or_repeated'):
                        tx.initialize_tls('azahar-zero-slot')
                    with self.assertRaises(RuntimeError):
                        tx.reserve_candidate(tx.candidate)
                    write.assert_not_called()
        with mock.patch.object(creation, 'checkpoint', side_effect=checked):
            creation_tests.CreationTransactionTests().exercise('commit_verification', tls_allocation='azahar-zero-slot')
        tx, = transactions
        self.assertTrue(tx.closed)
        self.assertFalse(tx.committed)
        before = creation_tests.witness(tx.runner, tx.uc)
        with mock.patch.object(tx.uc, 'mem_write', wraps=tx.uc.mem_write) as write:
            with self.assertRaisesRegex(RuntimeError, 'invalid_or_repeated'):
                tx.initialize_tls('azahar-zero-slot')
            with self.assertRaises(RuntimeError):
                tx.reserve_candidate(tx.candidate)
            with self.assertRaisesRegex(RuntimeError, 'no longer reversible'):
                tx.rollback()
            write.assert_not_called()
        self.assertEqual(creation_tests.witness(tx.runner, tx.uc), before)

    def test_unverified_reuse_history_or_other_reservation_refused_before_zero(self):
        apply, checkpoint = thread_boot.apply_transition, creation.checkpoint
        for fault in ('issued_history', 'slot_history', 'other_reservation'):
            with self.subTest(fault=fault):
                hits = []
                def intercepted(r, uc, fault=fault, hits=hits):
                    before, arch = creation_tests.witness(r, uc), thread_boot.snapshot(uc)
                    def invalidate(tx, stage):
                        checkpoint(tx, stage)
                        if stage == 'candidate_reserved':
                            if fault == 'issued_history':
                                tx.allocator.issued.append(999)
                            elif fault == 'slot_history':
                                tx.manager.transitions.append({'plan': {'slot_index': tx.candidate.slot_index}})
                            else:
                                tx.manager._tls_zero_candidate = object()
                    with (mock.patch.object(creation, 'checkpoint', side_effect=invalidate),
                          mock.patch.object(tls, 'write_zero_slot', wraps=tls.write_zero_slot) as write):
                        apply(r, uc, tls_allocation='azahar-zero-slot')
                        write.assert_not_called()
                    self.assertEqual(r.stop_detail['error'], 'unverified_or_reserved_tls_slot_history')
                    self.assertIs(r.stop_detail['transaction_committed'], False)
                    self.assertEqual(creation_tests.witness(r, uc), before)
                    self.assertEqual(thread_boot.snapshot(uc), arch)
                    hits.append(True)
                with mock.patch.object(thread_boot, 'apply_transition', side_effect=intercepted):
                    fixture()
                self.assertEqual(hits, [True])

    def test_unexpected_neighbour_bytes_are_rejected_and_unconfirmed_terminal(self):
        apply, checkpoint = thread_boot.apply_transition, creation.checkpoint
        hits = []
        def intercepted(r, uc):
            m = r.kernel.thread_manager
            address = r.pending_thread_transition['plan']['tls_base']
            uc.mem_write(address, b'\xb6' * 512)
            neighbour = m.primary.page_start + 0xE00
            uc.mem_write(neighbour, b'\xa7' * 512)
            before, arch = creation_tests.witness(r, uc), thread_boot.snapshot(uc)
            def corrupt(tx, stage):
                checkpoint(tx, stage)
                if stage == 'commit_verification':
                    uc.mem_write(neighbour, bytes(512))
            with mock.patch.object(creation, 'checkpoint', side_effect=corrupt):
                apply(r, uc, tls_allocation='azahar-zero-slot')
            self.assertEqual(r.stop_category, 'context_rollback_failed')
            self.assertEqual(r.stop_detail['error'], 'creation unexpectedly modified opaque TLS')
            self.assertIsNone(r.stop_detail['transaction_committed'])
            self.assertFalse(r.stop_detail['restoration_confirmed'])
            self.assertEqual(thread_boot.snapshot(uc), arch)
            actual = creation_tests.witness(r, uc)
            self.assertEqual(actual[:-1], before[:-1])
            self.assertEqual(actual[-1], before[-1][:-512] + bytes(512))
            self.assertEqual(bytes(uc.mem_read(address, 512)), b'\xb6' * 512)
            hits.append(True)
        with mock.patch.object(thread_boot, 'apply_transition', side_effect=intercepted):
            fixture()
        self.assertEqual(hits, [True])

    def test_commit_rejects_every_out_of_policy_delta(self):
        apply, checkpoint = thread_boot.apply_transition, creation.checkpoint
        for corruption in ('guest_mask', 'kernel_mask', 'provenance', 'mask_identity', 'extra_provenance',
                           'slot_byte', 'other_slot', 'blocked_mask', 'blocked_context', 'report', 'wait_map'):
            with self.subTest(corruption=corruption):
                hit = []
                def intercepted(r, uc, corruption=corruption, hit=hit):
                    if r.pending_thread_transition['plan']['thread_id'] != 3:
                        return apply(r, uc)
                    uc.mem_write(r.pending_thread_transition['plan']['tls_base'], b'\xc4' * 512)
                    before, arch = creation_tests.witness(r, uc), thread_boot.snapshot(uc)
                    def corrupt(tx, stage):
                        checkpoint(tx, stage)
                        if stage != 'commit_verification':
                            return
                        c = tx.candidate
                        if corruption == 'guest_mask':
                            c.initialized[5] = 1
                        elif corruption == 'kernel_mask':
                            c.kernel_written[6] = 0
                        elif corruption == 'provenance':
                            c.kernel_writes[0]['reason'] = 'not allocation'
                        elif corruption == 'mask_identity':
                            c.kernel_written = bytearray(b'\1' * 512)
                        elif corruption == 'extra_provenance':
                            c.kernel_writes.append(tls.provenance(c.slot_base))
                        elif corruption == 'slot_byte':
                            uc.mem_write(c.slot_base + 7, b'X')
                        elif corruption == 'blocked_mask':
                            tx.manager.threads[2].initialized[12] = 1
                        elif corruption == 'blocked_context':
                            tx.manager.contexts[2] = copy.copy(tx.manager.contexts[2])
                        elif corruption == 'other_slot':
                            # Model provenance alone must not license an old slot.
                            tx.manager.primary.kernel_written[0] = 1
                        elif corruption == 'report':
                            tx.manager.transitions[-1]['tls_allocation']['address'] += 512
                        else:
                            tx.manager.backing_waiters = dict(tx.manager.backing_waiters)
                    with mock.patch.object(creation, 'checkpoint', side_effect=corrupt):
                        apply(r, uc, tls_allocation='azahar-zero-slot')
                    self.assertEqual(creation_tests.witness(r, uc), before)
                    self.assertEqual(thread_boot.snapshot(uc), arch)
                    self.assertIs(r.stop_detail['transaction_committed'], False)
                    hit.append(True)
                with mock.patch.object(thread_boot, 'apply_transition', side_effect=intercepted):
                    fixture(policy='create-preempt-core0-page8', waiting=True,
                            wait_policy='notification-infinite', three=True)
                self.assertEqual(hit, [True])


if __name__ == '__main__':
    unittest.main()
