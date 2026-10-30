"""Synthetic wrapper executed by real Runner and three real Unicorn contexts."""
import contextlib
import io
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import apt_init_3ds
import apt_mutex_3ds
import clear_event_boot
import clear_event_runner
import code_boot
import event_3ds
import kernel_3ds
import notification_boot
import test_create_thread
import thread_boot
import wait_n_runner
from test_apt_lock import acquire_ref, apt_session, backend
from test_event_watch import fixture_files
from test_service_handles import EXHEADER
from unicorn import arm_const as arm
from unicorn.unicorn import UcError

WRAPPER = bytes.fromhex('190000ef7f0000ef')


def run_fixture(winner=1, enabled=True, bad=False, rollback_fault=False, closed=False,
                foreign=False, unconfirmed=False, postcommit_fault=False):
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
            self.event_ops = 'clear-owned-oneshot' if enabled else 'none'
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
        if foreign:
            foreign_backing = apt_init_3ds.ServiceEventBacking(slot.parameter_event.name)
            foreign_backing.signaled = True
            foreign_backing.guest_refs = 1
            foreign_ref = apt_init_3ds.ServiceEventRef(foreign_backing, k.process_identity.pid, 0, 0)
            k.handles.allocate('ServiceEventRef', 0, 0, session=foreign_ref)
            refs[1] = foreign_ref
        if closed:
            refs[1].closed = True
        captured.update(refs=refs, events=events, slot=slot)

    def on_instruction(runner, uc, pc):
        observe(runner, uc, pc)
        if pc == 0x100400:
            values = [r.handle for r in captured['refs']]
            if bad:
                values[1] = 0xABCDEF
            uc.mem_write(0x102080, struct.pack('<III', *values))
            sp = uc.reg_read(arm.UC_ARM_REG_SP)
            uc.mem_write(sp, struct.pack('<II', 0xFFFFFFFF, 0xFFFFFFFF))
            for reg, val in ((arm.UC_ARM_REG_R0, values[1]), (arm.UC_ARM_REG_R1, 0x102080),
                             (arm.UC_ARM_REG_R2, 3), (arm.UC_ARM_REG_R3, 0),
                             (arm.UC_ARM_REG_R5, 0xCAFEBABE), (arm.UC_ARM_REG_LR, 0x100430)):
                uc.reg_write(reg, val)

    real_execute = clear_event_boot.execute
    def execute(runner, uc, pc, plan):
        if not rollback_fault and not unconfirmed:
            captured['data_before_hle'] = bytes(uc.mem_read(0x102000, 0x1000))
            result = real_execute(runner, uc, pc, plan)
            captured['data_after_hle'] = bytes(uc.mem_read(0x102000, 0x1000))
            return result
        real_write = uc.reg_write
        def failed(reg, value):
            if unconfirmed:
                captured.setdefault('writes', []).append((reg, value))
                if reg == arm.UC_ARM_REG_PC:
                    raise UcError(1)
            elif reg == arm.UC_ARM_REG_R0 and value == 0:
                raise UcError(1)
            return real_write(reg, value)
        with mock.patch.object(uc, 'reg_write', side_effect=failed):
            return real_execute(runner, uc, pc, plan)

    original_request = clear_event_runner.request
    original_snapshot = notification_boot.conserved_state

    def snapshot(runner, uc):
        if captured.get('inside_boundary'):
            captured['snapshot_count'] = captured.get('snapshot_count', 0) + 1
        if postcommit_fault and captured.get('inside_boundary') and captured['snapshot_count'] == 2:
            raise RuntimeError('injected postcommit observation failure')
        return original_snapshot(runner, uc)

    def boundary(runner, uc, pc, raw, mode):
        def state():
            return {'r0': uc.reg_read(arm.UC_ARM_REG_R0), 'pc': uc.reg_read(arm.UC_ARM_REG_PC),
                    'objects': wait_n_runner.objects_snapshot(runner.kernel),
                    'shared': original_snapshot(runner, uc),
                    'pending': captured['slot'].as_record()['pending'],
                    'events': [dict(vars(event)) for event in captured['events']],
                    'target': dict(vars(captured['refs'][1].backing))}
        captured['before'] = state()
        captured['inside_boundary'] = True
        original_request(runner, uc, pc, raw, mode)
        captured['inside_boundary'] = False
        captured['after'] = state()

    with (mock.patch.object(test_create_thread.kernel, 'Kernel3DS', AptKernel),
          mock.patch.object(code_boot, 'Runner', Runner), mock.patch.object(thread_boot, 'observe', on_instruction),
          mock.patch.object(clear_event_boot, 'execute', execute),
          mock.patch.object(clear_event_runner, 'request', boundary),
          mock.patch.object(notification_boot, 'conserved_state', snapshot)):
        k, runner, report = test_create_thread.fixture(policy='create-preempt-core0-page8', waiting=True,
            wait_policy='notification-infinite', three=True, before_second_request=setup,
            program_id=0x4000000000001, diagnose_wait_n=True)
    return k, runner, report, captured


class ClearEventRunnerTests(unittest.TestCase):
    def test_cli_profile_gate(self):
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
                self.assertEqual(code_boot.main(base + ['--event-ops', 'clear-owned-oneshot']), code_boot.EXIT_TOOL_ERROR)
                self.assertEqual(code_boot.main(base + full + ['--event-ops', 'clear-owned-oneshot']), code_boot.EXIT_EXPECTED_STOP)

    def test_real_three_contexts(self):
        for signaled in (False, True):
            with self.subTest(signaled=signaled):
                k, runner, report, _ = run_fixture(winner=1 if signaled else 0)
                self.assertEqual(report['stop_category'], 'svc_unhandled')
                self.assertEqual(len(runner.clear_event_calls), 1)
                rec = runner.clear_event_calls[0]
                self.assertEqual(rec['signaled_before'], signaled)
                self.assertFalse(rec['signaled_after'])
                self.assertEqual(rec['before']['pending'], rec['after']['pending'])
                self.assertEqual(rec['before']['shared'], rec['after']['shared'])
                self.assertEqual(rec['before']['blocked'], rec['after']['blocked'])
                for key in ('apt_lock', 'thread_status', 'current_id', 'blocked_semaphores'):
                    self.assertEqual(rec['before']['objects'][key], rec['after']['objects'][key])
                self.assertFalse(rec['native_return']['verified'])
                self.assertEqual(rec['architecture_after']['gpr']['r0'], 0)
                self.assertEqual(rec['architecture_after']['gpr']['pc'], rec['pc'] + 4)
                assert k.thread_manager is not None
                self.assertEqual(k.thread_manager.current_id, rec['owner_thread_id'])

    def test_disabled_and_invalid(self):
        _, runner, report, _ = run_fixture(enabled=False)
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(runner.clear_event_calls, [])
        _, runner, report, _ = run_fixture(bad=True)
        self.assertEqual(report['stop_category'], 'clear_event_failclosed')
        self.assertEqual(runner.clear_event_calls, [])

    def test_closed_and_transaction_rollback(self):
        _, runner, report, _ = run_fixture(closed=True)
        self.assertEqual(report['stop_category'], 'clear_event_failclosed')
        self.assertEqual(runner.clear_event_calls, [])
        _, runner, report, _ = run_fixture(rollback_fault=True)
        self.assertEqual(report['stop_category'], 'clear_event_failclosed')
        self.assertEqual(runner.clear_event_calls, [])

    def test_foreign_ref_fails_closed_at_runner(self):
        _, runner, report, state = run_fixture(foreign=True)
        self.assertEqual(report['stop_category'], 'clear_event_failclosed')
        self.assertEqual(runner.stop_detail['detail'], 'foreign_service_event')
        self.assertEqual(runner.clear_event_calls, [])
        self.assertEqual(state['before'], state['after'])
        self.assertTrue(state['refs'][1].backing.signaled)
        self.assertIsNot(state['refs'][1].backing, state['slot'].parameter_event)
        assert runner.kernel is not None and runner.kernel.process_identity is not None
        self.assertEqual(state['refs'][1].owner_pid, runner.kernel.process_identity.pid)

    def test_unconfirmed_cpu_rollback_is_terminal(self):
        _, runner, report, state = run_fixture(unconfirmed=True)
        self.assertEqual(report['stop_category'], 'clear_event_rollback_failed')
        self.assertFalse(runner.stop_detail['transaction']['restoration_confirmed'])
        self.assertEqual(runner.clear_event_calls, [])
        self.assertTrue(state['refs'][1].backing.signaled)
        self.assertEqual(state['writes'][0], (arm.UC_ARM_REG_R0, 0))
        self.assertEqual(state['writes'][1][0], arm.UC_ARM_REG_PC)
        self.assertEqual(state['before']['pending'], state['after']['pending'])
        self.assertEqual(state['before']['objects'], state['after']['objects'])

    def test_postcommit_snapshot_failure_reports_published_result(self):
        _, runner, report, state = run_fixture(postcommit_fault=True)
        self.assertEqual(report['stop_category'], 'clear_event_postcommit_observation_failed')
        for key in ('transaction_committed', 'cpu_result_published', 'event_effect_committed'):
            self.assertIs(runner.stop_detail[key], True)
        self.assertEqual(runner.clear_event_calls, [])
        self.assertTrue(state['before']['target']['signaled'])
        self.assertFalse(state['after']['target']['signaled'])
        self.assertEqual(state['after']['r0'], 0)
        self.assertEqual(state['after']['pc'], state['before']['pc'] + 4)
        self.assertEqual(state['before']['pending'], state['after']['pending'])
        self.assertEqual(state['before']['shared'], state['after']['shared'])
        self.assertEqual(state['before']['objects']['thread_status'], state['after']['objects']['thread_status'])
        self.assertEqual(state['before']['objects']['current_id'], state['after']['objects']['current_id'])
        self.assertEqual(state['before']['objects']['apt_lock'], state['after']['objects']['apt_lock'])
        self.assertEqual(state['before']['objects']['blocked_semaphores'],
                         state['after']['objects']['blocked_semaphores'])
        self.assertEqual(state['before']['events'][0], state['after']['events'][0])
        self.assertEqual(state['before']['events'][2], state['after']['events'][2])


class NativeReturnObserverTests(unittest.TestCase):
    def test_real_unicorn_hooks(self):
        from types import SimpleNamespace

        from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_ARM
        from unicorn.unicorn import Uc

        for scenario in ('verified', 'wrong_owner_bx', 'wrong_owner_target', 'wrong_raw',
                         'target_not_executed', 'arm_target', 'nonzero_r0'):
            with self.subTest(scenario=scenario):
                uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
                uc.mem_map(0x12d000, 0x1000)
                uc.mem_map(0x130000, 0x1000)
                raw = bytes.fromhex('0000a0e1') if scenario == 'wrong_raw' else bytes.fromhex('1eff2fe1')
                uc.mem_write(0x12d698, raw)
                uc.mem_write(0x130000, bytes.fromhex('00bf00bf'))
                uc.reg_write(arm.UC_ARM_REG_R0, 7 if scenario == 'nonzero_r0' else 0)
                uc.reg_write(arm.UC_ARM_REG_LR, 0x130000 if scenario == 'arm_target' else 0x130001)
                manager = SimpleNamespace(current_id=2 if scenario == 'wrong_owner_bx' else 1)
                rec = {'pc': 0x12d694, 'owner_thread_id': 1,
                       'native_return': {'verified': False, 'awaiting_bx': True}}
                runner = SimpleNamespace(kernel=SimpleNamespace(thread_manager=manager), clear_event_calls=[rec])
                hooks = []

                def observe_hook(cpu, pc, size, user_data, hooks=hooks, scenario=scenario,
                                 manager=manager, runner=runner):
                    hooks.append((pc, size, cpu.reg_read(arm.UC_ARM_REG_CPSR)))
                    if scenario == 'wrong_owner_target' and pc == 0x130000:
                        manager.current_id = 2
                    clear_event_runner._observe(runner, cpu, pc)

                uc.hook_add(UC_HOOK_CODE, observe_hook)
                count = 1 if scenario in ('target_not_executed', 'wrong_raw') else 2
                uc.emu_start(0x12d698, 0, count=count)
                self.assertEqual(rec['native_return']['verified'], scenario == 'verified')
                if scenario == 'verified':
                    self.assertEqual([entry[0] for entry in hooks], [0x12d698, 0x130000])
                    self.assertTrue(hooks[1][2] & 0x20)
                    self.assertEqual(rec['native_return']['pc'], 0x130000)
                    self.assertEqual(rec['native_return']['bytes'], '00bf')
                    self.assertEqual(rec['native_return']['r0'], 0)
                if scenario == 'target_not_executed':
                    self.assertEqual([entry[0] for entry in hooks], [0x12d698])
                    self.assertIn('target', rec['native_return'])
