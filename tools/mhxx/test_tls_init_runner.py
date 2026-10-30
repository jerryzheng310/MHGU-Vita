"""Public opt-in startup, real generated ARM, no original-game boot/capture."""
import contextlib
import copy
import hashlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc

import code_boot
import kernel_3ds
import test_thread_creation_transaction as creation_tests
import thread_boot
import thread_creation_transaction as creation
import tls_allocation_3ds as tls
import tls_init_boot as startup
from test_create_thread import fixture
from test_event_watch import fixture_files


def profile_fixture(profile='azahar-zero-slot', three=False, prepare=False, budget=200,
                    threading='create-preempt-core0-page8'):
    base, observe = code_boot.Runner, thread_boot.observe
    completions = []

    class StartupRunner(base):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, **kwargs, tls_init=profile)

        def setup(self):
            super().setup()
            assert self.kernel is not None and self.kernel.thread_state is not None
            uc, ts = self.uc, self.kernel.thread_state
            for slot in range(8):
                uc.mem_write(ts.page_start + slot * 512, bytes([0xA0 + slot]) * 512)
            for entry, cave, mrc, load in ((0x100000, 0x100700, 0xEE1D6F70, 0xE5969184),
                                           (0x100200, 0x100740, 0xEE1D4F70, 0xE594A184),
                                           (0x100280, 0x100780, 0xEE1D4F70, 0xE594A184)):
                branch = 0xEA000000 | (((cave - entry - 8) // 4) & 0xFFFFFF)
                back = 0xEA000000 | (((entry + 4 - cave - 16) // 4) & 0xFFFFFF)
                uc.mem_write(entry, struct.pack('<I', branch))
                uc.mem_write(cave, struct.pack('<III', mrc, load, back))

        def run(self):
            if prepare:
                self.setup()
                return {}
            return super().run()

    def observed(runner, uc, pc):
        observe(runner, uc, pc)
        if pc in (0x100708, 0x100748, 0x100788):
            reg = arm.UC_ARM_REG_R9 if pc == 0x100708 else arm.UC_ARM_REG_R10
            completions.append((runner.kernel.thread_state.thread_id, pc, uc.reg_read(reg)))

    with (mock.patch.object(code_boot, 'Runner', StartupRunner),
          mock.patch.object(thread_boot, 'observe', side_effect=observed)):
        k, r, report = fixture(policy=threading, waiting=three, three=three, budget=budget,
                                wait_policy='notification-infinite' if three else 'none')
    return k, r, report, completions


class StartupRunnerTests(unittest.TestCase):
    def test_default_and_real_main_child2_child3_reads_provenance_and_budget(self):
        _, _, default, reads = profile_fixture('none', three=True)
        self.assertEqual((default['stop_category'], default['pc_at_stop']), ('tls_uninitialized_read', 0x100704))
        self.assertEqual(reads, [])
        self.assertEqual(default['tls_initialization'], {'profile': 'none', 'source': None, 'main': None})
        k, r, report, reads = profile_fixture(three=True, budget=3_000_000)
        self.assertEqual(report['budget'], 3_000_000)
        m = k.thread_manager
        assert m is not None
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(reads, [(1, 0x100708, 0), (2, 0x100748, 0), (3, 0x100788, 0)])
        main = report['tls_initialization']['main']
        self.assertEqual((main['allocation_kind'], main['allocation_epoch'], main['observation_count']),
                         ('main_initial', 'initial-main', 0))
        self.assertTrue(main['before_first_guest'] and main['write_completed'] and main['readback_verified'])
        self.assertNotIn('before_child_entry', main)
        self.assertEqual((main['address'], main['size'], main['source']), (m.primary.slot_base, 512, tls.SOURCE))
        self.assertEqual(main['guest_written_bytes'], 0)
        self.assertEqual(main['kernel_written_bytes'], 512)
        self.assertEqual(main['before_sha256'], hashlib.sha256(b'\xa0' * 512).hexdigest())
        self.assertEqual(main['after_sha256'], hashlib.sha256(bytes(512)).hexdigest())
        for tid, ts in m.threads.items():
            self.assertEqual((sum(ts.initialized), sum(ts.kernel_written)), (4, 512))
            self.assertEqual(ts.kernel_writes, [tls.provenance(ts.slot_base)])
            self.assertEqual(bytes(r.uc.mem_read(ts.slot_base, 4)), bytes([0x44 if tid == 1 else 0x55 if tid == 2 else 0x66, 0, 0, 0]))
        self.assertEqual(bytes(r.uc.mem_read(m.primary.page_start + 0xE00, 512)), b'\xa7' * 512)
        self.assertFalse(r._guest_byte_readable(m.primary.page_start + 0xE00)[0])
        self.assertEqual(m.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertIs(m.waits[2].context, m.contexts[2])
        self.assertIs(m.backing_waiters[m.waits[2].backing][2], m.waits[2])
        self.assertTrue(all(t['parent_saved_context_still_held'] for t in report['threading']['transitions']))
        self.assertTrue(all(t['tls_allocation']['allocation_kind'] == 'child_creation' for t in m.transitions))
        self.assertEqual([len(v) for v in report['threading']['native_tls_write_samples'].values()], [1, 1, 1])
        _, _, limited, _ = profile_fixture(three=True, budget=25)
        self.assertEqual((limited['stop_category'], limited['instruction_count']), ('stopped_budget', 25))
        self.assertEqual(limited['budget'], 25)
        first, _, first_report, first_reads = profile_fixture(threading='create-preempt-core0')
        assert first.thread_manager is not None
        self.assertEqual(first.thread_manager.implementation_capacity, 2)
        self.assertEqual(first_report['stop_category'], 'svc_unhandled')
        self.assertEqual(first_reads, [(1, 0x100708, 0), (2, 0x100748, 0)])
        self.assertEqual([sum(t.kernel_written) for t in first.thread_manager.threads.values()], [512, 512])

    def test_startup_refuses_foreign_stale_known_pending_and_bad_mapping_without_writes(self):
        for fault in ('count', 'guest_known', 'kernel_known', 'foreign_main', 'foreign_uc',
                      'pending', 'read_only', 'unknown', 'binding', 'slot_geometry'):
            with self.subTest(fault=fault):
                k, r, _, _ = profile_fixture(prepare=True)
                ts, uc = k.thread_state, r.uc
                assert ts is not None
                passed_uc = uc
                if fault == 'count':
                    uc.emu_start(0x100000, 0, 0, 1)  # real guest instruction before allocation init
                    self.assertEqual(r.count, 1)
                elif fault == 'guest_known':
                    ts.initialized[7] = 1
                elif fault == 'kernel_known':
                    ts.kernel_written[7] = 1
                elif fault == 'foreign_main':
                    k.thread_state = copy.copy(ts)
                elif fault == 'foreign_uc':
                    passed_uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
                    passed_uc.mem_map(ts.page_start, 0x1000)
                    passed_uc.mem_write(ts.page_start, b'\xe7' * 0x1000)
                elif fault == 'pending':
                    r.pending_thread_transition = {'stale': True}
                elif fault == 'read_only':
                    uc.mem_protect(ts.page_start, 0x1000, 1)
                elif fault == 'unknown':
                    r.tls_init = 'not-a-policy'
                elif fault == 'slot_geometry':
                    ts.slot_base += 512
                    assert r._main_tls_allocation is not None
                    r._main_tls_allocation.address += 512
                    uc.cpr_write(15, 0, 13, 0, 3, 0, False, ts.slot_base)
                else:
                    r._main_tls_allocation = copy.copy(r._main_tls_allocation)
                before = bytes(uc.mem_read(ts.page_start, 0x1000)), bytes(ts.initialized), bytes(ts.kernel_written)
                with mock.patch.object(passed_uc, 'mem_write', wraps=passed_uc.mem_write) as write:
                    result = startup.initialize_main(r, passed_uc)
                    write.assert_not_called()
                self.assertFalse(result['ok'])
                self.assertEqual(result['reason'], 'tls_initialization_refused')
                self.assertEqual(before, (bytes(uc.mem_read(ts.page_start, 0x1000)), bytes(ts.initialized), bytes(ts.kernel_written)))
                if fault == 'foreign_uc':
                    self.assertEqual(bytes(passed_uc.mem_read(ts.page_start, 0x1000)), b'\xe7' * 0x1000)

    def test_unallocated_slot_read_remains_native_failclosed(self):
        initialize = startup.initialize_main
        def probe_neighbour(r, uc):
            uc.mem_write(0x100704, struct.pack('<I', 0xE5969384))
            return initialize(r, uc)
        with mock.patch.object(startup, 'initialize_main', side_effect=probe_neighbour):
            k, r, report, reads = profile_fixture()
        assert k.thread_state is not None
        self.assertEqual(report['stop_category'], 'tls_unallocated_slot_read')
        self.assertEqual(report['stop_detail']['addr'], k.thread_state.slot_base + 0x384)
        self.assertEqual(reads, [])
        self.assertEqual(bytes(r.uc.mem_read(k.thread_state.slot_base + 512, 512)), b'\xa1' * 512)

    def test_duplicates_and_runner_remap_are_refused_without_clearing_guest_data(self):
        k, r, _, _ = profile_fixture()
        assert k.thread_manager is not None
        ts = k.thread_manager.primary
        before = bytes(r.uc.mem_read(ts.page_start, 0x1000)), bytes(ts.initialized), bytes(ts.kernel_written)
        uc = r.uc
        with mock.patch.object(uc, 'mem_write', wraps=uc.mem_write) as write:
            self.assertFalse(startup.initialize_main(r, uc)['ok'])
            with self.assertRaisesRegex(ValueError, 'single-start'):
                r.setup()
            with self.assertRaisesRegex(ValueError, 'already bound|requires real threading'):
                code_boot.Runner(r.layout, r.code, 200, 128, 128, k, cpu='arm11mpcore',
                                 fp_context='kernel-enabled-vfp', tls_init='azahar-zero-slot')
            write.assert_not_called()
        self.assertIs(r.uc, uc)
        self.assertEqual(before, (bytes(uc.mem_read(ts.page_start, 0x1000)), bytes(ts.initialized), bytes(ts.kernel_written)))

    def test_launch_service_handles_are_legal_not_guest_execution(self):
        k, r, _, _ = profile_fixture(prepare=True)
        assert k.handles is not None
        handle = k.handles.allocate('AddressArbiter', 0, 0)
        self.assertTrue(startup.initialize_main(r, r.uc)['ok'])
        self.assertIs(k.handles.lookup(handle.handle), handle)
        self.assertEqual(r.count, 0)

    def test_main_partial_write_readback_mark_report_and_unrecoverable_failures(self):
        initialize = startup.initialize_main
        for fault in ('partial_write', 'silent_write', 'readback', 'bad_readback', 'mark',
                      'report', 'bad_report', 'published_report', 'binding_report', 'kernel_graph',
                      'report_delta', 'mutated_actual', 'write_record_identity', 'neighbour', 'unrecoverable', 'cpu_restore'):
            with self.subTest(fault=fault):
                checked = []
                def intercepted(r, uc, fault=fault, checked=checked):
                    ts = r.kernel.thread_state
                    before, arch = creation_tests.witness(r, uc), thread_boot.snapshot(uc)
                    report_before = creation_tests.frozen(r.tls_initialization)
                    original_masks = ts.initialized, ts.kernel_written, ts.kernel_writes
                    with contextlib.ExitStack() as stack:
                        write, read, mark, restore = uc.mem_write, uc.mem_read, kernel_3ds.ThreadState.record_kernel_write, uc.context_restore
                        written = failed = False
                        def write_slot(address, data):
                            nonlocal written, failed
                            if address == ts.slot_base and data == bytes(512) and not failed:
                                written = True
                                if fault in ('partial_write', 'silent_write', 'unrecoverable', 'cpu_restore'):
                                    write(address, bytes(17))
                                    failed = True
                                    if fault != 'silent_write':
                                        raise RuntimeError('partial main write')
                                    return
                            if fault == 'unrecoverable' and failed:
                                raise RuntimeError('main slot restore unavailable')
                            return write(address, data)
                        def read_slot(address, size):
                            nonlocal failed
                            data = read(address, size)
                            if address == ts.slot_base and size == 512 and written and not failed and fault in ('readback', 'bad_readback'):
                                failed = True
                                if fault == 'readback':
                                    raise RuntimeError('main fresh read unavailable')
                                return b'X' + bytes(data[1:])
                            return data
                        def mark_slot(thread, *args, **kwargs):
                            if fault == 'mark':
                                thread.initialized[2] = thread.kernel_written[3] = 1
                                thread.kernel_writes.append({'partial': True})
                                raise RuntimeError('main partial mask')
                            return mark(thread, *args, **kwargs)
                        def restore_context(context):
                            if fault == 'cpu_restore':
                                uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xBAD)
                                raise RuntimeError('main restore unavailable')
                            return restore(context)
                        stack.enter_context(mock.patch.object(uc, 'mem_write', side_effect=write_slot))
                        stack.enter_context(mock.patch.object(uc, 'mem_read', side_effect=read_slot))
                        stack.enter_context(mock.patch.object(uc, 'context_restore', side_effect=restore_context))
                        stack.enter_context(mock.patch.object(kernel_3ds.ThreadState, 'record_kernel_write', mark_slot))
                        if fault == 'report':
                            stack.enter_context(mock.patch.object(startup, 'make_record', side_effect=RuntimeError('main report unavailable')))
                        elif fault == 'bad_report':
                            make = startup.make_record
                            stack.enter_context(mock.patch.object(startup, 'make_record', side_effect=lambda *args: {**make(*args), 'address': 123}))
                        elif fault == 'mutated_actual':
                            make = startup.make_record
                            def mutate_actual(binding, actual, before):
                                actual['address'] = 123
                                return make(binding, actual, before)
                            stack.enter_context(mock.patch.object(startup, 'make_record', side_effect=mutate_actual))
                        elif fault in ('published_report', 'neighbour', 'binding_report', 'kernel_graph', 'report_delta', 'write_record_identity'):
                            def checkpoint(binding, stage):
                                if stage == 'report_published':
                                    if fault == 'neighbour':
                                        uc.mem_write(ts.page_start + 0xE00, bytes(512))
                                    elif fault == 'binding_report':
                                        binding.address += 512
                                    elif fault == 'kernel_graph':
                                        r.kernel.handles = copy.copy(r.kernel.handles)
                                        r.kernel.thread_id_allocator = copy.copy(r.kernel.thread_id_allocator)
                                    elif fault == 'report_delta':
                                        r.tls_initialization['profile'] = 'none'
                                    elif fault == 'write_record_identity':
                                        ts.kernel_writes[0] = dict(ts.kernel_writes[0])
                                    else:
                                        raise RuntimeError('report publication failure')
                            stack.enter_context(mock.patch.object(startup, 'checkpoint', side_effect=checkpoint))
                        result = initialize(r, uc)
                    self.assertFalse(result['ok'])
                    self.assertEqual(r.count, 0)
                    self.assertEqual(creation_tests.frozen(r.tls_initialization), report_before)
                    for current, old in zip((ts.initialized, ts.kernel_written, ts.kernel_writes), original_masks, strict=True):
                        self.assertIs(current, old)
                    self.assertFalse(any(ts.initialized) or any(ts.kernel_written) or ts.kernel_writes)
                    if fault in ('unrecoverable', 'cpu_restore', 'neighbour'):
                        self.assertEqual(result['reason'], 'tls_initialization_rollback_failed')
                        self.assertIsNone(result['transaction_committed'])
                        actual = creation_tests.witness(r, uc)
                        self.assertEqual(actual[:-1], before[:-1])
                        if fault == 'unrecoverable':
                            self.assertEqual(actual[-1], bytes(17) + b'\xa0' * (512 - 17) + before[-1][512:])
                            self.assertEqual(thread_boot.snapshot(uc), arch)
                        elif fault == 'neighbour':
                            self.assertEqual(actual[-1], before[-1][:-512] + bytes(512))
                            self.assertEqual(thread_boot.snapshot(uc), arch)
                        else:
                            self.assertEqual(actual[-1], before[-1])
                            self.assertNotEqual(thread_boot.snapshot(uc), arch)
                    else:
                        self.assertEqual(result['reason'], 'tls_initialization_failed', result)
                        self.assertIs(result['transaction_committed'], False)
                        self.assertTrue(result['restoration_confirmed'])
                        self.assertEqual(creation_tests.witness(r, uc), before)
                        self.assertEqual(thread_boot.snapshot(uc), arch)
                    self.assertEqual(r._main_tls_allocation.state,
                                     'rollback_failed' if fault in ('unrecoverable', 'cpu_restore', 'neighbour') else 'rolled_back')
                    self.assertIs(ts._main_tls_allocation, r._main_tls_allocation)
                    self.assertFalse(initialize(r, uc)['ok'])
                    checked.append(True)
                    return result
                with mock.patch.object(startup, 'initialize_main', side_effect=intercepted):
                    _, _, report, _ = profile_fixture()
                self.assertEqual(checked, [True])
                self.assertEqual(report['instruction_count'], 0)
                self.assertIsNone(report['tls_initialization']['main'])

    def test_child_late_failures_preserve_initialized_main_and_blocked_child(self):
        apply = thread_boot.apply_transition
        for second in (False, True):
            for fault in ('handle_after', 'tid_after', 'owner_published', 'transition_recorded', 'commit_verification', 'observer'):
                with self.subTest(second=second, fault=fault):
                    checked = []
                    def intercepted(r, uc, *, tls_allocation='none', second=second, fault=fault, checked=checked):
                        if (r.pending_thread_transition['plan']['thread_id'] == 3) != second:
                            return apply(r, uc, tls_allocation=tls_allocation)
                        self.assertEqual(tls_allocation, 'azahar-zero-slot')
                        m, k = r.kernel.thread_manager, r.kernel
                        before, arch = creation_tests.witness(r, uc), thread_boot.snapshot(uc)
                        ctx = {tid: bytes(context) for tid, context in m.contexts.items()}
                        main_record = copy.deepcopy(r.tls_initialization)
                        with contextlib.ExitStack() as stack:
                            if fault.endswith('_after'):
                                obj = k.handles if fault == 'handle_after' else k.thread_id_allocator
                                allocate = obj.allocate
                                def fail(*args, **kwargs):
                                    allocate(*args, **kwargs)
                                    raise RuntimeError('late allocation failure')
                                stack.enter_context(mock.patch.object(obj, 'allocate', side_effect=fail))
                            elif fault == 'observer':
                                stack.enter_context(mock.patch.object(thread_boot, 'context_record', side_effect=RuntimeError('late report failure')))
                            else:
                                checkpoint = creation.checkpoint
                                def fail_stage(tx, stage):
                                    checkpoint(tx, stage)
                                    if stage == fault:
                                        raise RuntimeError('late checkpoint failure')
                                stack.enter_context(mock.patch.object(creation, 'checkpoint', side_effect=fail_stage))
                            apply(r, uc, tls_allocation=tls_allocation)
                        self.assertIs(r.stop_detail['transaction_committed'], False)
                        self.assertEqual(creation_tests.witness(r, uc), before)
                        self.assertEqual(thread_boot.snapshot(uc), arch)
                        self.assertEqual({tid: bytes(context) for tid, context in m.contexts.items()}, ctx)
                        self.assertEqual(r.tls_initialization, main_record)
                        self.assertEqual(sum(m.primary.kernel_written), 512)
                        if second:
                            self.assertEqual(sum(m.threads[2].kernel_written), 512)
                            self.assertIs(m.waits[2].context, m.contexts[2])
                            self.assertIs(m.backing_waiters[m.waits[2].backing][2], m.waits[2])
                        checked.append(True)
                    with mock.patch.object(thread_boot, 'apply_transition', side_effect=intercepted):
                        profile_fixture(three=second)
                    self.assertEqual(checked, [True])


class TLSInitCliTests(unittest.TestCase):
    def test_real_cli_default_optin_and_rejected_combinations(self):
        code, exheader, crs = fixture_files()
        code = bytearray(code)
        struct.pack_into('<IIII', code, 0, 0xEE1D4F70, 0xE5940184, 0xE3A01073, 0xEF00007F)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', code), ('exheader', exheader), ('crs', crs)):
                (root / name).write_bytes(data)
            base = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'), '--crs', str(root / 'crs'),
                    '--out', str(root / 'out'), '--max-instructions', '30', '--kernel', 'minimal-srv-connect',
                    '--thread-context', 'kernel-tls', '--process-context', 'ctr-exheader', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore', '--fp-context', 'kernel-enabled-vfp']
            for threading in ('create-preempt-core0', 'create-preempt-core0-page8'):
                for tls_init in ('none', 'azahar-zero-slot'):
                    with self.subTest(threading=threading, tls_init=tls_init), contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                        args = base + ['--threading', threading] + ([] if tls_init == 'none' else ['--tls-init', tls_init])
                        self.assertEqual(code_boot.main(args), code_boot.EXIT_EXPECTED_STOP)
                        report = json.loads((root / 'out/report.json').read_text())
                        self.assertEqual(report['tls_initialization']['profile'], tls_init)
                        self.assertEqual(report['execution']['stop_category'], 'svc_unhandled' if tls_init != 'none' else 'tls_uninitialized_read')
                        if tls_init != 'none':
                            self.assertTrue(report['tls_initialization']['main']['before_first_guest'])
                            self.assertEqual(report['thread_context']['kernel_written_bytes'], 512)
            for bad in (['--threading', 'none'], ['--cpu', 'unicorn-default'], ['--thread-context', 'none'],
                        ['--fp-context', 'none'], ['--kernel', 'none'], ['--resource-limits', 'none']):
                with self.subTest(bad=bad), contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(code_boot.main(base + ['--threading', 'create-preempt-core0-page8', '--tls-init', 'azahar-zero-slot'] + bad), code_boot.EXIT_TOOL_ERROR)
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                code_boot.main(base + ['--tls-init', 'unknown'])


if __name__ == '__main__':
    unittest.main()
