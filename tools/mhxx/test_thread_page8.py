"""Public page8 policy gates and synthetic three-context resource conservation."""
import contextlib
import copy
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import apt_init_3ds
import apt_mutex_3ds
import code_boot
import event_3ds
import kernel_3ds
import notification_boot
import thread_boot
from test_apt_lock import acquire_ref, apt_session, backend, lock_backing
from test_create_thread import fixture
from test_event_watch import fixture_files
from test_service_handles import EXHEADER


class Page8CliTests(unittest.TestCase):
    def test_cli_policy_and_prerequisites(self):
        code, exheader, crs = fixture_files()
        exheader = bytearray(exheader)
        struct.pack_into('<Q', exheader, 0x200, 0x4000000000001)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', code), ('exheader', exheader), ('crs', crs)):
                (root / name).write_bytes(data)
            base = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out'), '--max-instructions', '30',
                    '--kernel', 'minimal-srv-connect', '--thread-context', 'kernel-tls',
                    '--process-context', 'ctr-exheader', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
                    '--fp-context', 'kernel-enabled-vfp']
            for policy, cap in (('none', None), ('create-preempt-core0', 2), ('create-preempt-core0-page8', 8)):
                with self.subTest(policy=policy), contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(code_boot.main(base + ['--threading', policy]), code_boot.EXIT_EXPECTED_STOP)
                    report = json.loads((root / 'out/report.json').read_text())
                    record = report['threading']
                    if cap is None:
                        self.assertIsNone(record)
                    else:
                        self.assertEqual((record['policy'], record['resource']['implementation_capacity'],
                                          record['resource']['maximum']), (policy, cap, 32))
            # Exercise the real CLI's complete prerequisite validation, not just Kernel3DS.
            full = ['--threading', 'create-preempt-core0-page8', '--srv-protocol', 'app-notifications',
                    '--thread-waits', 'notification-infinite', '--service-handles', 'apt-a',
                    '--apt-lock', 'get-lock-attr0', '--mutex-waits', 'apt-unlocked']
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(code_boot.main(base + full), code_boot.EXIT_EXPECTED_STOP)
            report = json.loads((root / 'out/report.json').read_text())
            self.assertEqual(report['threading']['policy'], 'create-preempt-core0-page8')
            combined = full[:-1] + ['apt-unlocked-and-contended', '--apt-init', 'application-first']
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(code_boot.main(base + combined), code_boot.EXIT_EXPECTED_STOP)
            for bad in (['--threading', 'create-preempt-core0-page8', '--thread-waits', 'notification-infinite'],
                        ['--threading', 'none', '--mutex-waits', 'apt-unlocked'],
                        ['--threading', 'create-preempt-core0-page8', '--fp-context', 'none']):
                with self.subTest(bad=bad), contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(code_boot.main(base + bad), code_boot.EXIT_TOOL_ERROR)
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                code_boot.main(base + ['--threading', 'unknown-policy'])


class Page8AptConservationTests(unittest.TestCase):
    def test_real_three_contexts_preserve_held_mutex_and_service_state(self):
        import test_create_thread
        real_kernel = kernel_3ds.Kernel3DS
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

        def setup(runner, uc):
            k = runner.kernel
            assert k is not None and k.thread_manager is not None and k.process_state is not None
            session = apt_session(k)
            lock_handle = acquire_ref(k, session)[1]['handle']
            plan = apt_mutex_3ds.prepare(k, lock_handle, 0xFFFFFFFF, 0xFFFFFFFF)
            self.assertTrue(plan['ok'])
            apt_mutex_3ds.publish(plan)
            slot = backend(k).application
            assert slot is not None and k.process_state.program_id
            slot.initialize(0x300, 0, k.process_state.program_id)
            assert k.handles is not None and k.process_identity is not None and k.event_registry is not None
            for service_event in (slot.notification_event, slot.parameter_event):
                ref = apt_init_3ds.ServiceEventRef(service_event, k.process_identity.pid, 0, 0)
                k.handles.allocate('ServiceEventRef', 0, 0, session=ref)
            app_event = event_3ds.ApplicationEventBacking(k.event_registry, 1)
            k.handles.allocate('ApplicationEventRef', 0, 0, session=event_3ds.EventRef(app_event, 0, 0))
            k.event_registry.publish(app_event)
            m = k.thread_manager
            wait = m.waits[2]
            self.assertEqual(wait.original_handle, 6)
            captured.update(k=k, slot=slot, lock=lock_backing(k), wait=wait,
                            shared=notification_boot.conserved_state(runner, uc),
                            slot_record=copy.deepcopy(slot.as_record()),
                            child_context=bytes(m.contexts[2]),
                            child_tls=bytes(uc.mem_read(m.threads[2].slot_base, 512)),
                            child_guest=bytes(m.threads[2].initialized),
                            child_kernel=bytes(m.threads[2].kernel_written),
                            events=copy.deepcopy(k.event_registry.as_record()))

        original_apply = thread_boot.apply_transition
        def apply(runner, uc):
            original_apply(runner, uc)
            if len(runner.kernel.thread_manager.transitions) == 2:
                captured['after_shared'] = notification_boot.conserved_state(runner, uc)
                captured['after_slot'] = copy.deepcopy(captured['slot'].as_record())
                captured['after_events'] = copy.deepcopy(runner.kernel.event_registry.as_record())

        with (mock.patch.object(test_create_thread.kernel, 'Kernel3DS', AptKernel),
              mock.patch.object(thread_boot, 'apply_transition', side_effect=apply)):
            k, runner, report = fixture(policy='create-preempt-core0-page8', waiting=True,
                                        wait_policy='notification-infinite', three=True,
                                        before_second_request=setup, program_id=0x4000000000001, three_wait=True)
        m = k.thread_manager
        assert m is not None and k.handles is not None
        self.assertEqual(report['threading']['policy'], 'create-preempt-core0-page8')
        self.assertEqual((report['stop_category'], report['pc_at_stop']), ('thread_wait_failclosed', 0x100298))
        self.assertEqual(report['stop_detail']['reason'], 'unsupported_notification_wait_creation_epoch')
        self.assertEqual(report['stop_detail']['handle_r0'], 6)
        self.assertEqual(m.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        lock = captured['lock']
        self.assertIs(lock.holding_owner, m.primary)
        self.assertEqual(lock.recursion, 1)
        self.assertIn(lock, m.primary.held_mutexes)
        self.assertEqual(captured['slot_record'], captured['after_slot'])
        self.assertEqual(captured['slot'].notification_event.guest_refs, 1)
        self.assertEqual(captured['slot'].parameter_event.guest_refs, 1)
        self.assertFalse(captured['slot'].notification_event.signaled)
        self.assertTrue(captured['slot'].parameter_event.signaled)
        self.assertIsNotNone(captured['slot'].pending)
        self.assertEqual(captured['events']['current'], 1)
        self.assertEqual(captured['events'], captured['after_events'])
        for key in ('app_commit', 'physical_used', 'resource_backing_sha256', 'physical_pool_sha256', 'mutex_registry_sha256'):
            self.assertEqual(captured['shared'][key], captured['after_shared'][key])
        self.assertEqual(bytes(m.contexts[2]), captured['child_context'])
        self.assertEqual(bytes(runner.uc.mem_read(m.threads[2].slot_base, 512)), captured['child_tls'])
        self.assertEqual(bytes(m.threads[2].initialized), captured['child_guest'])
        self.assertEqual(bytes(m.threads[2].kernel_written), captured['child_kernel'])
        self.assertIs(m.waits[2], captured['wait'])
        self.assertEqual(m.waits[2].backing.count, 0)
        transitions = report['threading']['transitions']
        self.assertTrue(all(t['parent_saved_context_still_held'] for t in transitions))
        self.assertNotEqual(transitions[0]['parent_saved_context']['unicorn_context_sha256'],
                            transitions[1]['parent_saved_context']['unicorn_context_sha256'])
        parent = transitions[1]['parent_saved_context']['architecture']['gpr']
        self.assertEqual((parent['r0'], parent['r1'], parent['pc']), (0, transitions[1]['handle'], 0x100110))
        self.assertEqual(transitions[1]['parent_output']['status'], 'NativeOutStorePending')
        self.assertFalse(transitions[1]['parent_output']['hle_wrote_output'])
        self.assertEqual(transitions[1]['parent_output']['run_end_bytes_hex'], '00000000')
        entry = report['threading']['entries_observed'][-1]
        self.assertEqual((entry['thread_id'], entry['pc'], entry['tpidruro']), (3, 0x100280, 0x1FF82400))
        self.assertEqual(report['threading']['native_mrc_observations'][-1]['value_after'], 0x1FF82400)
        self.assertEqual(report['threading']['native_tls_write_samples'][3][0]['value'], 0x66)


if __name__ == '__main__':
    unittest.main()
