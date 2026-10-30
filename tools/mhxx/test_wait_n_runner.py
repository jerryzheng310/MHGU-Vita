"""Synthetic wrapper executed by real Runner and three real Unicorn contexts."""
import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import apt_init_3ds
import apt_mutex_3ds
import code_boot
import event_3ds
import kernel_3ds
import test_create_thread
import thread_boot
import wait_n_boot
import watch_boot
from test_apt_lock import acquire_ref, apt_session, backend
from test_event_watch import fixture_files
from test_service_handles import EXHEADER
from unicorn import arm_const as arm
from unicorn.unicorn import UcError

WRAPPER = bytes.fromhex('11002de908009de50c409de5250000ef00209de5001082e504d08de204409de41eff2fe1')


def run_fixture(winner=1, policy='event-any-signaled', bad=False, rollback_fault=False):
    real_kernel, real_runner, observe = kernel_3ds.Kernel3DS, code_boot.Runner, thread_boot.observe
    captured = {}

    class AptKernel(real_kernel):
        def __init__(self, *args, **kwargs):
            kwargs.update(process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
                          service_handles='apt-a', apt_lock='get-lock-attr0',
                          sync_objects='mutex-create-unlocked', mutex_waits='apt-unlocked',
                          apt_init='application-first', sync_events='event-create-oneshot')
            super().__init__(*args, **kwargs)

        def allocate_main_thread(self, *args, **kwargs):
            result = super().allocate_main_thread(*args, **kwargs)
            assert self.handles is not None
            for _ in range(5):
                self.handles.allocate('AddressArbiter', 0, 0)
            return result

    class Runner(real_runner):
        def __init__(self, layout, code, *args, **kwargs):
            body = bytearray(code)
            struct.pack_into('<I', body, 0x28C, 0xEA00005B)
            body[0x400:0x400 + len(WRAPPER)] = WRAPPER
            struct.pack_into('<I', body, 0x430, 0xEF00007F)
            super().__init__(layout, bytes(body), *args, **kwargs)
            self.wait_n_policy = policy
            self.diagnose_wait_n = True

    def setup(runner, uc):
        k = runner.kernel
        session = apt_session(k)
        handle = acquire_ref(k, session)[1]['handle']
        apt_mutex_3ds.publish(apt_mutex_3ds.prepare(k, handle, 0xFFFFFFFF, 0xFFFFFFFF))
        slot = backend(k).application
        assert slot is not None
        slot.initialize(0x300, 0, k.process_state.program_id)
        refs = []
        for event in (slot.notification_event, slot.parameter_event):
            ref = apt_init_3ds.ServiceEventRef(event, k.process_identity.pid, 0, 0)
            k.handles.allocate('ServiceEventRef', 0, 0, session=ref)
            refs.append(ref)
        event = event_3ds.ApplicationEventBacking(k.event_registry, 1)
        ref = event_3ds.EventRef(event, 0, 0)
        k.handles.allocate('ApplicationEventRef', 0, 0, session=ref)
        k.event_registry.publish(event)
        refs.append(ref)
        events = [r.backing for r in refs]
        for i, backing in enumerate(events):
            backing.signaled = i == winner
        captured.update(refs=refs, events=events, slot=slot)

    def on_instruction(runner, uc, pc):
        observe(runner, uc, pc)
        if pc == 0x100400:
            values = [r.handle for r in captured['refs']]
            if bad:
                values[2] = 0xABCDEF
            uc.mem_write(0x102080, struct.pack('<III', *values))
            sp = uc.reg_read(arm.UC_ARM_REG_SP)
            uc.mem_write(sp, struct.pack('<II', 0xFFFFFFFF, 0xFFFFFFFF))
            for reg, val in ((arm.UC_ARM_REG_R0, 0x102090), (arm.UC_ARM_REG_R1, 0x102080),
                             (arm.UC_ARM_REG_R2, 3), (arm.UC_ARM_REG_R3, 0),
                             (arm.UC_ARM_REG_R5, 0xCAFEBABE), (arm.UC_ARM_REG_LR, 0x100430)):
                uc.reg_write(reg, val)

    real_execute = wait_n_boot.execute
    def execute(runner, uc, pc, plan):
        if not rollback_fault:
            captured['data_before_hle'] = bytes(uc.mem_read(0x102000, 0x1000))
            result = real_execute(runner, uc, pc, plan)
            captured['data_after_hle'] = bytes(uc.mem_read(0x102000, 0x1000))
            return result
        real_write = uc.reg_write
        def failed(reg, value):
            if reg == arm.UC_ARM_REG_R1:
                raise UcError(1)
            return real_write(reg, value)
        with mock.patch.object(uc, 'reg_write', side_effect=failed):
            return real_execute(runner, uc, pc, plan)

    with (mock.patch.object(test_create_thread.kernel, 'Kernel3DS', AptKernel),
          mock.patch.object(code_boot, 'Runner', Runner), mock.patch.object(thread_boot, 'observe', on_instruction),
          mock.patch.object(wait_n_boot, 'execute', execute)):
        k, runner, report = test_create_thread.fixture(policy='create-preempt-core0-page8', waiting=True,
            wait_policy='notification-infinite', three=True, before_second_request=setup,
            program_id=0x4000000000001, diagnose_wait_n=True)
    return k, runner, report, captured


class WaitNBlockCliGateTests(unittest.TestCase):
    def test_new_profile_refuses_incomplete_prerequisites_before_running(self):
        code, raw_exh, crs = fixture_files()
        exh = bytearray(raw_exh)
        struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', code), ('exheader', exh), ('crs', crs)):
                (root / name).write_bytes(data)
            base = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out'), '--max-instructions', '30',
                    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
                    '--fp-context', 'kernel-enabled-vfp']
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                rc = code_boot.main(base + ['--wait-n', 'event-any-signaled-or-block'])
            self.assertEqual(rc, code_boot.EXIT_TOOL_ERROR)
            self.assertIn('--wait-n', stderr.getvalue())
            self.assertFalse((root / 'out/report.json').exists())
            full = ['--threading', 'create-preempt-core0-page8', '--srv-protocol', 'app-notifications',
                    '--service-handles', 'apt-a', '--apt-lock', 'get-lock-attr0',
                    '--sync-objects', 'mutex-create-unlocked', '--mutex-waits', 'apt-unlocked-and-contended',
                    '--apt-init', 'application-first', '--sync-events', 'event-create-oneshot']
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                rc = code_boot.main(base + full + ['--wait-n', 'event-any-signaled-or-block'])
            self.assertEqual(rc, code_boot.EXIT_TOOL_ERROR)
            self.assertIn('--mutex-release apt-transfer-and-owner-release', stderr.getvalue())
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                rc = code_boot.main(base + full + ['--mutex-release', 'apt-transfer-and-owner-release',
                                                   '--wait-n', 'event-any-signaled-or-block'])
            self.assertEqual(rc, code_boot.EXIT_EXPECTED_STOP, stderr.getvalue())
            self.assertEqual(stderr.getvalue(), '')
            report = json.loads((root / 'out/report.json').read_text())
            self.assertEqual(report['wait_n'], [])
            self.assertEqual(report['wait_n_block']['kind'], 'wait_n_block_zero_ready')
            self.assertEqual(report['wait_n_block']['transactions'], [])
            self.assertIsNotNone(root / 'out/trace.json')

    def test_old_flag_and_default_are_unchanged(self):
        code, raw_exh, crs = fixture_files()
        exh = bytearray(raw_exh)
        struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', code), ('exheader', exh), ('crs', crs)):
                (root / name).write_bytes(data)
            base = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out'), '--max-instructions', '30',
                    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
                    '--fp-context', 'kernel-enabled-vfp', '--threading', 'create-preempt-core0-page8',
                    '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a',
                    '--apt-lock', 'get-lock-attr0', '--sync-objects', 'mutex-create-unlocked',
                    '--mutex-waits', 'apt-unlocked', '--apt-init', 'application-first',
                    '--sync-events', 'event-create-oneshot']
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(code_boot.main(base + ['--wait-n', 'event-any-signaled']),
                                 code_boot.EXIT_EXPECTED_STOP)
                self.assertEqual(code_boot.main(base), code_boot.EXIT_EXPECTED_STOP)
            report = json.loads((root / 'out/report.json').read_text())
            self.assertEqual(report['wait_n'], [])
            self.assertEqual(report['wait_n_block'], {'kind': 'wait_n_block_zero_ready', 'transactions': []})


class WaitNRunnerTests(unittest.TestCase):
    def test_cli_gate_and_opt_in(self):
        code, raw_exh, crs = fixture_files()
        exh = bytearray(raw_exh)
        struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', code), ('exheader', exh), ('crs', crs)):
                (root / name).write_bytes(data)
            base = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out'), '--max-instructions', '30',
                    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
                    '--fp-context', 'kernel-enabled-vfp']
            full = ['--threading', 'create-preempt-core0-page8', '--srv-protocol', 'app-notifications',
                    '--service-handles', 'apt-a', '--apt-lock', 'get-lock-attr0',
                    '--sync-objects', 'mutex-create-unlocked', '--mutex-waits', 'apt-unlocked',
                    '--apt-init', 'application-first', '--sync-events', 'event-create-oneshot']
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(code_boot.main(base + ['--wait-n', 'event-any-signaled']), code_boot.EXIT_TOOL_ERROR)
                self.assertEqual(code_boot.main(base + full + ['--wait-n', 'event-any-signaled']), code_boot.EXIT_EXPECTED_STOP)
            report = json.loads((root / 'out/report.json').read_text())
            self.assertEqual(report['wait_n'], [])

    def test_three_real_contexts_and_native_store(self):
        for winner in range(3):
            with self.subTest(winner=winner):
                k, runner, report, state = run_fixture(winner)
                self.assertEqual(report['stop_category'], 'svc_unhandled')
                assert k.thread_manager is not None
                self.assertEqual(k.thread_manager.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
                rec, = runner.wait_n_calls
                self.assertEqual(rec['index'], winner)
                self.assertTrue(rec['observation']['ok'])
                self.assertEqual([e.signaled for e in state['events']], [False, False, False])
                self.assertEqual(rec['pending_before'], rec['pending_after'])
                self.assertEqual(rec['blocked_before'], rec['blocked_after'])
                self.assertEqual(rec['shared_before'], rec['shared_after'])
                for key in ('apt_lock', 'thread_status', 'current_id', 'blocked_semaphores'):
                    self.assertEqual(rec['objects_before'][key], rec['objects_after'][key])
                before_handles = rec['objects_before']['handles']
                after_handles = rec['objects_after']['handles']
                for key in ('capacity', 'created', 'closed', 'open', 'next_handle'):
                    self.assertEqual(before_handles[key], after_handles[key])
                for before_obj, after_obj in zip(before_handles['objects'], after_handles['objects'], strict=True):
                    if before_obj['handle'] != rec['selected_handle']:
                        self.assertEqual(before_obj, after_obj)
                self.assertEqual(state['data_before_hle'], state['data_after_hle'])
                after_guest = bytearray(state['data_after_hle'])
                after_guest[0x90:0x94] = struct.pack('<I', winner)
                self.assertEqual(bytes(runner.uc.mem_read(0x102000, 0x1000)), bytes(after_guest))
                self.assertEqual(rec['architecture_before']['gpr']['r5'], 0xCAFEBABE)
                self.assertEqual(rec['architecture_after']['gpr']['r5'], 0xCAFEBABE)
                self.assertEqual(rec['native_readback']['value'], winner)
                self.assertTrue(rec['native_store']['captures'][0]['matches_expected'])
                self.assertEqual(int.from_bytes(runner.uc.mem_read(0x102090, 4), 'little'), winner)

    def test_cross_thread_same_store_is_not_observed(self):
        _, runner, _, _ = run_fixture()
        scope = watch_boot.Scope()
        scope.owner_thread_id = 3
        watch = {'address': 0x102090, 'expected_value': 1, 'captures': [], 'expected_mode': 'arm'}
        scope.bind(watch, 0, (0x100414, bytes.fromhex('001082e5')), (0x100410, 0x100428))
        scope.owner_thread_id = 2
        runner.uc.reg_write(arm.UC_ARM_REG_PC, 0x100414)
        watch_boot.capture_stores(SimpleNamespace(watch_scope=scope), runner.uc, 0x102090, 4, 1, 'data')
        self.assertEqual(watch['captures'], [])

    def test_rollback_failure_is_terminal(self):
        _, runner, report, state = run_fixture(rollback_fault=True)
        self.assertEqual(report['stop_category'], 'wait_n_rollback_failed')
        self.assertFalse(report['stop_detail']['transaction']['restoration_confirmed'])
        self.assertTrue(state['events'][1].signaled)
        self.assertEqual(runner.wait_n_calls, [])

    def test_default_off_and_bad_array(self):
        _, runner, report, _ = run_fixture(policy='none')
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(report['stop_detail']['svc_immediate'], 0x25)
        self.assertEqual(runner.wait_n_calls, [])
        _, runner, report, state = run_fixture(bad=True)
        self.assertEqual(report['stop_category'], 'wait_n_failclosed')
        self.assertEqual(report['pc_at_stop'], 0x10040C)
        self.assertTrue(state['events'][1].signaled)
        self.assertEqual(runner.wait_n_calls, [])


if __name__ == '__main__':
    unittest.main()
