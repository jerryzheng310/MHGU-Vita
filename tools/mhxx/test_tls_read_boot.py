"""Actual ARM/Thumb read hooks, bounded ownership and honest incomplete evidence."""
import contextlib
import copy
import json
import struct
import unittest
from collections import deque
from unittest import mock

from unicorn import arm_const as arm

import code_boot
import kernel_3ds
import thread_boot
import tls_allocation_3ds as tls
import tls_init_boot
import tls_read_boot as observer
from test_create_thread import fixture
from test_tls_init_runner import profile_fixture


def read_fixture(mode='arm', *, nonzero=False, budget=1000, profile='azahar-zero-slot', trap=False, fault=None):
    base = code_boot.Runner

    class ReadRunner(base):
        def __init__(self, *args, **kwargs):
            # Construct generated input bytes before loading, not a runtime
            # instruction patch or any modification of original-game images.
            args = list(args)
            code = bytearray(args[1])
            if mode == 'thumb':
                words = [0xEE1D7F70, 0xE2877D06, 0xE3A06055, 0xE59F0000, 0xE12FFF10, 0x100801]
                code[0x800:0x806] = bytes.fromhex('7e6833217fdf')
            elif mode == 'loop':
                words = loop_words(100)
            else:
                words = [0xEE1D4F70]
                if nonzero:
                    words.extend((0xE3A05066, 0xE5845184))
                words.extend((0xE3A06055, 0xE5946184, 0xE3A01033, 0xEF00007F))
            code[:len(words) * 4] = struct.pack('<' + 'I' * len(words), *words)
            args[1] = bytes(code)
            super().__init__(*args, **kwargs, tls_init=profile)

        def setup(self):
            super().setup()
            self.ring = deque(maxlen=64)

        def on_mem(self, uc, access, addr, size, value, ud):
            assert self.kernel is not None and self.kernel.thread_state is not None
            ts = self.kernel.thread_state
            watched = access == code_boot.ACC_READ_VALID and addr == ts.slot_base + 0x184
            with contextlib.ExitStack() as stack:
                if watched and fault == 'pre_snapshot':
                    stack.enter_context(mock.patch.object(thread_boot, 'snapshot', side_effect=RuntimeError('pre snapshot unavailable')))
                elif watched and fault == 'memory_read':
                    read = uc.mem_read
                    def fail(address, length):
                        if address == addr and length == size:
                            raise RuntimeError('actual readback unavailable')
                        return read(address, length)
                    stack.enter_context(mock.patch.object(uc, 'mem_read', side_effect=fail))
                super().on_mem(uc, access, addr, size, value, ud)
            if watched and trap and not self.stopped:
                self.stop('fixture_read_trap', {'fixture_only': True})

        def on_code(self, uc, addr, size, ud):
            state = self._tls_read_observer
            if fault == 'post_snapshot' and state is not None and state.pending:
                with mock.patch.object(thread_boot, 'snapshot', side_effect=RuntimeError('post snapshot unavailable')):
                    return super().on_code(uc, addr, size, ud)
            return super().on_code(uc, addr, size, ud)

    with mock.patch.object(code_boot, 'Runner', ReadRunner):
        return fixture(policy='create-preempt-core0-page8', budget=budget)


def loop_words(count):
    # MRC, counter, poison r6, LDR r6, SUBS, BNE LDR, SVC.
    return [0xEE1D4F70, 0xE3A02000 | count, 0xE3A06055, 0xE5946184, 0xE2522001, 0x1AFFFFFC, 0xEF00007F]


def owners_fixture(count):
    """Test-model ownership setup, NOT a new scheduler/8-child runtime profile.

    All objects/allocators/contexts and native accesses are real. Fresh child
    slots are initialized before test publication; tests explicitly select live
    contexts to isolate this observer's same-owner rules without faking reads.
    """
    k, r, _, _ = profile_fixture(prepare=True, budget=3000000)
    uc, m = r.uc, k.thread_manager
    assert m is not None and k.thread_state is not None and k.thread_id_allocator is not None
    r.ring = deque(maxlen=64)
    uc.mem_write(0x100000, struct.pack('<7I', *loop_words(10)))
    assert tls_init_boot.initialize_main(r, uc)['ok']
    for slot in range(1, count):
        tid = k.thread_id_allocator.allocate()
        ts = kernel_3ds.ThreadState(m.primary.page_start + slot * 512, tid, slot)
        tls.write_zero_slot(uc, ts)
        m.threads[tid] = ts
        m.priorities[tid] = m.nominal_priorities[tid] = 24
        m.status[tid] = 'Ready'
    base = uc.context_save()
    for tid, ts in m.threads.items():
        uc.context_restore(base)
        uc.cpr_write(15, 0, 13, 0, 3, 0, False, ts.slot_base)
        uc.cpr_write(15, 0, 13, 0, 2, 0, False, tid)
        m.contexts[tid] = uc.context_save()
    return k, r


def select(k, runner, tid):
    m = k.thread_manager
    for owner in m.threads:
        m.status[owner] = 'Running' if owner == tid else 'Ready'
    m.current_id, k.thread_state = tid, m.threads[tid]
    runner.uc.context_restore(m.contexts[tid])


class TLSReadObserverTests(unittest.TestCase):
    def test_actual_arm_and_original_shape_thumb_ldr_r6_next_hook(self):
        for mode, raw, pc, after in (('arm', '846194e5', 0x100008, 0x10000C),
                                     ('thumb', '7e68', 0x100800, 0x100802)):
            with self.subTest(mode=mode):
                k, r, report = read_fixture(mode)
                self.assertEqual(report['stop_category'], 'svc_unhandled')
                data = report['tls_initialization']['read_observations']
                event, = data['observations']
                self.assertEqual((event['thread_id'], event['tls_owner_thread_id']), (1, 1))
                self.assertEqual((event['pc'], event['mode'], event['instruction_bytes']), (pc, mode, raw))
                offset = pc - 0x100000
                self.assertEqual(r.code[offset:offset + event['instruction_size']].hex(), raw)
                self.assertEqual((event['slot_offset'], event['size'], event['actual_bytes_hex']), (0x184, 4, '00000000'))
                self.assertEqual(event['pre_architecture']['gpr']['r6'], 0x55)
                self.assertEqual(event['destination_register'], 'r6')
                self.assertEqual(event['destination_value_after'], 0)
                self.assertTrue(event['load_completion_witnessed'] and event['destination_matches_read_value'])
                self.assertEqual(event['next_hook']['pc'], after)
                self.assertEqual(event['next_hook']['mode'], mode)
                self.assertEqual(event['next_hook']['architecture']['gpr']['r6'], 0)
                assert k.thread_manager is not None
                self.assertEqual(event['next_hook']['current_tls_base'], k.thread_manager.primary.slot_base)
                self.assertGreater(event['next_hook']['observation'], event['read_observation'])
                self.assertEqual((event['known_count'], event['kernel_known_count'], event['guest_known_count']), (4, 4, 0))
                self.assertEqual(data['pending_count'], 0)
                self.assertIsNone(data['failure'])
                self.assertEqual(r.uc.reg_read(arm.UC_ARM_REG_R1), 0x33)
                json.dumps(report['tls_initialization'])  # no thread/UC/token cycles

    def test_guest_nonzero_actual_bytes_not_zero_assumption(self):
        _, _, report = read_fixture(nonzero=True)
        event, = report['tls_initialization']['read_observations']['observations']
        self.assertEqual(event['actual_bytes_hex'], '66000000')
        self.assertEqual((event['value_little_endian'], event['destination_value_after']), (0x66, 0x66))
        self.assertEqual((event['known_count'], event['kernel_known_count'], event['guest_known_count'], event['both_known_count']), (4, 4, 4, 4))
        self.assertEqual(event['guest_mask'], [1] * 4)
        self.assertTrue(event['load_completion_witnessed'])

    def test_two_pending_owners_same_pc_and_value_do_not_cross_close(self):
        k, r = owners_fixture(2)
        m, uc = k.thread_manager, r.uc
        assert m is not None
        for tid in (1, 2):
            select(k, r, tid)
            uc.emu_start(0x100000, 0, 0, 4)  # LDR completes, no following code hook yet
            m.contexts[tid] = uc.context_save()
        events = r.tls_initialization['read_observations']['observations']
        self.assertEqual([e['thread_id'] for e in events], [1, 2])
        self.assertEqual([e['pc'] for e in events], [0x10000C] * 2)
        self.assertTrue(all(e['next_hook'] is None for e in events))
        select(k, r, 1)
        uc.emu_start(0x100010, 0, 0, 1)
        self.assertTrue(events[0]['load_completion_witnessed'])
        self.assertIsNone(events[1]['next_hook'])
        select(k, r, 2)
        uc.emu_start(0x100010, 0, 0, 1)
        self.assertTrue(events[1]['load_completion_witnessed'])
        for event in events:
            self.assertEqual(event['next_hook']['thread_id'], event['thread_id'])
            self.assertEqual(event['next_hook']['architecture']['tpidruro'], event['current_tls_base'])
            self.assertEqual(event['pre_architecture']['gpr']['r6'], 0x55)

    def test_all_eight_owner_caps_survive_ring64_eviction(self):
        k, r = owners_fixture(8)
        for tid in range(1, 9):
            select(k, r, tid)
            r.uc.emu_start(0x100000, 0x100018)
        observer.finish(r)
        data = r.tls_initialization['read_observations']
        self.assertEqual(len(data['observations']), 32)
        self.assertEqual(data['sampled_by_owner'], dict.fromkeys(range(1, 9), 4))
        self.assertEqual(data['suppressed_reads'], 48)
        self.assertTrue(all(e['load_completion_witnessed'] for e in data['observations']))
        self.assertEqual(data['pending_count'], 0)
        self.assertEqual(len(r.ring), 64)
        self.assertGreater(r.count, 64)
        json.dumps(copy.deepcopy(r.tls_initialization))

    def test_no_next_hook_budget_or_read_trap_stays_incomplete(self):
        for budget, trap in ((3, False), (1000, True)):
            with self.subTest(budget=budget, trap=trap):
                _, _, report = read_fixture(budget=budget, trap=trap)
                event, = report['tls_initialization']['read_observations']['observations']
                self.assertEqual(event['status'], 'incomplete_no_next_owner_hook')
                self.assertIsNone(event['next_hook'])
                self.assertIsNone(event['destination_value_after'])
                self.assertFalse(event['load_completion_witnessed'])
                self.assertEqual(event['pre_architecture']['gpr']['r6'], 0x55)

    def test_default_none_unknown_read_guard_precedes_observer(self):
        _, _, report = read_fixture(profile='none', fault='pre_snapshot')
        self.assertEqual(report['stop_category'], 'tls_uninitialized_read')
        self.assertEqual(report['tls_initialization'], {'profile': 'none', 'source': None, 'main': None})
        self.assertEqual(report['registers_at_stop']['r6'], 0x55)

    def test_real_three_thread_epochs_and_child_observer_failure_keep_initialization(self):
        k, _, report, _ = profile_fixture(three=True)
        data = report['tls_initialization']['read_observations']
        self.assertEqual([e['thread_id'] for e in data['observations']], [1, 2, 3])
        self.assertTrue(all(e['load_completion_witnessed'] for e in data['observations']))
        self.assertTrue(all(e['next_hook']['thread_id'] == e['thread_id'] for e in data['observations']))
        self.assertTrue(all(t['parent_saved_context_still_held'] for t in report['threading']['transitions']))
        read = observer.Observer.read
        def failed_child(state, runner, uc, slot, address, size):
            if runner.kernel.thread_state.thread_id == 3:
                with mock.patch.object(thread_boot, 'snapshot', side_effect=RuntimeError('child read observer unavailable')):
                    return read(state, runner, uc, slot, address, size)
            return read(state, runner, uc, slot, address, size)
        with mock.patch.object(observer.Observer, 'read', failed_child):
            k, _, report, _ = profile_fixture(three=True)
        assert k.thread_manager is not None
        self.assertEqual(report['stop_category'], 'tls_read_observer_failure')
        self.assertIs(report['stop_detail']['transaction_committed'], True)
        status = report['stop_detail']['tls_initialization_status']
        self.assertEqual(status['current_thread_id'], 3)
        self.assertTrue(status['current_child_allocation_recorded'])
        self.assertEqual([sum(t.kernel_written) for t in k.thread_manager.threads.values()], [512, 512, 512])
        self.assertEqual([e['thread_id'] for e in report['tls_initialization']['read_observations']['observations']], [1, 2])
        self.assertTrue(all(t['parent_saved_context_still_held'] for t in report['threading']['transitions']))

    def test_observer_failure_preserves_committed_initialization_not_rollback(self):
        for fault in ('memory_read', 'pre_snapshot', 'post_snapshot'):
            with self.subTest(fault=fault):
                k, r, report = read_fixture(fault=fault)
                self.assertEqual(report['stop_category'], 'tls_read_observer_failure')
                self.assertIs(report['stop_detail']['transaction_committed'], True)
                self.assertFalse(report['stop_detail']['rollback_attempted'])
                self.assertEqual(report['stop_detail']['tls_initialization_status']['main_allocation_state'], 'committed')
                assert r._main_tls_allocation is not None and k.thread_manager is not None
                self.assertEqual(r._main_tls_allocation.state, 'committed')
                ts = k.thread_manager.primary
                self.assertEqual(sum(ts.kernel_written), 512)
                self.assertEqual(ts.kernel_writes, [tls.provenance(ts.slot_base)])
                self.assertTrue(report['tls_initialization']['main']['write_completed'])
                data = report['tls_initialization']['read_observations']
                self.assertIsNotNone(data['failure'])
                self.assertTrue(all(not e['load_completion_witnessed'] for e in data['observations']))
                if fault == 'post_snapshot':
                    event, = data['observations']
                    self.assertEqual(event['status'], 'incomplete_observer_failure')
                    self.assertIsNone(event['next_hook'])
