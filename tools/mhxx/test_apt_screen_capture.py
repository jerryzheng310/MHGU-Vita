"""Opt-in APT:A SetScreenCapturePostPermission (command 0x55, input 0 only).

Pure model + kernel dispatch + CLI gating. The real-engine transaction lives in
``test_apt_screen_capture_runner``; no original game code is executed here.
"""
from __future__ import annotations

import copy
import io
import json
import struct
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from dataclasses import replace
from pathlib import Path

import apt_screen_capture_3ds as model
import apt_screen_capture_record as record_bound
import code_boot
import kernel_3ds
import resource_3ds
import srv_ipc
from test_apt_lock import apt_session, backend
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER


def make_capture_kernel(policy: str = 'set-zero'):
    k = kernel_3ds.Kernel3DS(
        'minimal-srv-connect', process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
        thread_context='kernel-tls', srv_protocol='app-notifications', service_handles='apt-a',
        apt_lock='get-lock-attr0', sync_objects='mutex-create-unlocked',
        threading='create-preempt-core0', fp_context='kernel-enabled-vfp',
        resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
        apt_screen_capture=policy)
    k.allocate_main_thread([])
    return k


def capture_snapshot(k, header: int = model.REQUEST_HEADER, parameter: int = 0, *,
                     known: bool = True, address: int | None = None):
    assert k.thread_state is not None
    buffer = k.thread_state.slot_base + 0x80 if address is None else address
    return srv_ipc.RequestSnapshot(
        buffer, 256, srv_ipc.IpcWord('header', 0, buffer, known, header),
        (srv_ipc.IpcWord('normal', 0, buffer + 4, known, parameter),))


def mark_request(k, size: int = 8, offset: int = 0x80):
    assert k.thread_state is not None
    k.thread_state.record_write(k.thread_state.slot_base + offset, size)


class ModelTests(unittest.TestCase):
    def test_policy_and_reply_payload(self):
        self.assertEqual(model.POLICIES, ('none', 'set-zero'))
        self.assertEqual(model.REQUEST_HEADER, 0x00550040)
        self.assertEqual(model.REPLY_HEADER, 0x00550040)
        self.assertEqual(model.DECLARED_SPAN, 8)
        self.assertEqual(model.SUPPORTED_INPUT, 0)
        self.assertEqual(struct.pack('<II', model.REPLY_HEADER, 0), bytes.fromhex('4000550000000000'))

    def test_prepare_accepts_only_the_full_guest_known_zero_request(self):
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k)
        checked = model.prepare(k, session, capture_snapshot(k))
        self.assertTrue(checked['ok'], checked)
        plan = checked['plan']
        self.assertEqual(plan.payload, bytes.fromhex('4000550000000000'))
        self.assertIsNone(plan.old_value)
        self.assertEqual(plan.new_value, 0)
        self.assertFalse(plan.committed)

    def test_prepare_rejects_disabled_policy_and_foreign_session(self):
        k = make_capture_kernel('none')
        session = apt_session(k)
        mark_request(k)
        self.assertEqual(model.prepare(k, session, capture_snapshot(k))['reason'],
                         'apt_screen_capture_policy_disabled')
        k2 = make_capture_kernel()
        mark_request(k2)
        self.assertEqual(model.prepare(k2, None, capture_snapshot(k2))['reason'],
                         'foreign_apt_session')

    def test_prepare_rejects_every_shape_variant(self):
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k)
        good = capture_snapshot(k)
        bad_snapshots = (
            None,
            replace(good, span_limit=4),
            replace(good, header=replace(good.header, value=0x00550041)),   # translate=1
            replace(good, header=replace(good.header, value=0x00550080)),   # normal=2
            replace(good, header=replace(good.header, value=0x00540040)),   # command 0x54
            replace(good, header=replace(good.header, known=False)),
            replace(good, normal_words=()),
            replace(good, normal_words=(good.normal_words[0], good.normal_words[0])),
            replace(good, normal_words=(replace(good.normal_words[0], known=False),)),
            replace(good, translate_words=(good.normal_words[0],)),
            replace(good, normal_words=(replace(good.normal_words[0], address=good.command_buffer + 8),)),
        )
        for bad in bad_snapshots:
            result = model.prepare(k, session, bad)
            self.assertFalse(result['ok'], bad)
            self.assertEqual(result['reason'], 'apt_screen_capture_request_shape_invalid', bad)

    def test_prepare_rejects_a_partially_guest_known_request_byte_by_byte(self):
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k, 5)  # header + byte 0 of the parameter only
        checked = model.prepare(k, session, capture_snapshot(k))
        self.assertFalse(checked['ok'])
        self.assertEqual(checked['reason'], 'apt_screen_capture_request_not_fully_guest_known')
        self.assertEqual(checked['unknown_bytes'], ['0x1ff82085', '0x1ff82086', '0x1ff82087'])
        self.assertIn('guest TLS initialized mask per byte', checked['known_rule'])
        # Even a forged "known" snapshot cannot pass: the live mask is authoritative.
        forged = capture_snapshot(k, known=True)
        self.assertEqual(model.prepare(k, session, forged)['reason'],
                         'apt_screen_capture_request_not_fully_guest_known')

    def test_prepare_rejects_nonzero_parameter_and_unsupported_prior_state(self):
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k)
        for value in (1, 2, 0xF, 0x100):
            checked = model.prepare(k, session, capture_snapshot(k, parameter=value))
            self.assertEqual(checked['reason'], 'apt_screen_capture_parameter_not_supported', value)
        self.assertIsNone(backend(k).screen_capture_post_permission)
        backend(k).screen_capture_post_permission = 2
        checked = model.prepare(k, session, capture_snapshot(k))
        self.assertEqual(checked['reason'], 'apt_screen_capture_state_not_supported')
        self.assertEqual(checked['value'], '0x2')

    def test_prepare_accepts_none_and_known_zero_prior_value(self):
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k)
        for prior in (None, 0, 0):
            backend(k).screen_capture_post_permission = prior
            checked = model.prepare(k, session, capture_snapshot(k))
            self.assertTrue(checked['ok'], (prior, checked))
            self.assertEqual(checked['plan'].old_value, prior)
            self.assertEqual(checked['plan'].new_value, 0)

    def test_prepare_enforces_the_commit_limit(self):
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k)
        backend(k).screen_capture_commits = backend(k).screen_capture_call_limit
        self.assertEqual(model.prepare(k, session, capture_snapshot(k))['reason'],
                         'apt_screen_capture_commit_limit')


    def test_typed_malformed_prior_state_is_rejected_without_hex_crash(self):
        for stored in (False, 0.0, '0', [0], {'field': 0}):
            with self.subTest(stored=repr(stored)):
                k = make_capture_kernel()
                session = apt_session(k)
                mark_request(k)
                backend(k).screen_capture_post_permission = stored  # type: ignore[assignment]
                checked = model.prepare(k, session, capture_snapshot(k))
                self.assertFalse(checked['ok'])
                self.assertEqual(checked['reason'], 'apt_screen_capture_state_not_typed')
                self.assertEqual(checked['stored_type'], type(stored).__name__)
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k)
        backend(k).screen_capture_post_permission = None
        self.assertTrue(model.prepare(k, session, capture_snapshot(k))['ok'])


class StrongRootModelTests(unittest.TestCase):
    def test_plan_binds_the_actual_objects_and_refuses_same_valued_clones(self):
        import kernel_3ds

        def fresh():
            k = make_capture_kernel()
            session = apt_session(k)
            mark_request(k)
            plan = model.prepare(k, session, capture_snapshot(k))['plan']
            return k, session, plan

        k, session, plan = fresh()
        self.assertEqual(model.root_mismatches(plan.bindings, model.roots(k, session)), [])

        def clone_kernel(k, session):
            k = copy.copy(k)
            return k, session

        def clone_handles(k, session):
            k.handles = copy.copy(k.handles)
            return k, session

        def clone_handle_map(k, session):
            assert k.handles is not None
            k.handles.objects = dict(k.handles.objects)
            return k, session

        def clone_registry(k, session):
            k.service_registry = dict(k.service_registry)
            return k, session

        def clone_backend(k, session):
            entry = k.service_registry['APT:A']
            entry.transport.server_backend = copy.copy(entry.transport.server_backend)
            return k, session

        def clone_manager(k, session):
            k.thread_manager = copy.copy(k.thread_manager)
            return k, session

        def clone_manager_map(k, session):
            assert k.thread_manager is not None
            k.thread_manager.status = dict(k.thread_manager.status)
            return k, session

        def clone_session(k, session):
            return k, copy.copy(session)

        def clone_slot(k, session):
            assert k.thread_manager is not None and k.thread_state is not None
            clone = kernel_3ds.ThreadState(k.thread_state.slot_base, k.thread_state.thread_id,
                                           k.thread_state.slot_index)
            k.thread_manager.threads[clone.thread_id] = clone
            return k, session

        for name, mutate in {
            'kernel': clone_kernel, 'handles': clone_handles,
            'handles_objects': clone_handle_map, 'service_registry': clone_registry,
            'backend': clone_backend, 'manager': clone_manager,
            'manager_map': clone_manager_map, 'session': clone_session,
            'slot': clone_slot,
        }.items():
            with self.subTest(name=name):
                k, session, plan = fresh()
                self.assertEqual(model.root_mismatches(plan.bindings,
                                                       model.roots(k, session)), [])
                k, session = mutate(k, session)
                failures = model.root_mismatches(plan.bindings, model.roots(k, session))
                self.assertTrue(failures, name)


class RecordBoundTests(unittest.TestCase):
    def _snapshots(self):
        post = {'stable': {'a': 1}, 'scheduler': {'b': 2},
                'observations': {'records': 0}, 'cpu_architecture': {'gpr': {'r0': 0}}}
        final = {'stable': {'a': 1}, 'scheduler': {'b': 2},
                 'observations': {'records': 1}, 'cpu_architecture': {'gpr': {'r0': 0}}}
        return post, final

    def test_final_readback_roundtrip_and_tamper_rejection(self):
        post, final = self._snapshots()
        readback = record_bound.final_readback(final, post, appended_index=0, hook_count=9)
        record = {'boundary_post': post, 'boundary_final': readback, 'final_cpu': final['cpu_architecture']}
        expanded = record_bound.expand_final(record)
        self.assertTrue(expanded['ok'], expanded)
        self.assertEqual(expanded['final'], final)
        for mutate in (lambda r: r['boundary_final'].update(sha256='0' * 64),
                       lambda r: r['boundary_final']['delta']['observations'].update(records=2),
                       lambda r: r['boundary_final']['provenance'].update(
                           reconstructed_from_post=True),
                       lambda r: r['boundary_final'].update(schema='other/1'),
                       lambda r: r['boundary_final'].update(base='not_post')):
            broken = copy.deepcopy(record)
            mutate(broken)
            self.assertFalse(record_bound.expand_final(broken)['ok'])

    def test_bounded_error_is_a_json_byte_budget(self):
        text = '漢' * 500
        bounded = record_bound.bounded_text(text)
        self.assertLessEqual(record_bound.json_text_bytes(bounded), 400)
        self.assertLess(len(bounded), len(text))
        self.assertLessEqual(record_bound.json_text_bytes(record_bound.bounded_error(
            RuntimeError('漢' * 500))), 400)
        record = {'payload': 'x' * 1000}
        self.assertTrue(record_bound.error_metadata_fits(record, bounded))
        record = {'payload': 'x' * (64 * 1024 - 10)}
        self.assertFalse(record_bound.error_metadata_fits(record, bounded))


class KernelDispatchTests(unittest.TestCase):
    def test_backend_implements_the_command_and_labels_it(self):
        k = make_capture_kernel()
        session = apt_session(k)
        b = backend(k)
        self.assertIn(0x55, b.commands_implemented)
        self.assertEqual(b.known_command_labels['85'], 'SetScreenCapturePostPermission zero-input subset')
        identity = k.service_endpoint_identity(session)
        self.assertEqual(identity['service_name'], 'APT:A')
        self.assertIn(0x55, identity['implemented_commands'])
        self.assertEqual(identity['known_command_labels']['85'],
                         'SetScreenCapturePostPermission zero-input subset')
        # The口径 fix: command 2 (Initialize) is listed when the backend really answers it.
        init_kernel = kernel_3ds.Kernel3DS(
            'minimal-srv-connect',
            process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
            thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
            srv_protocol='app-notifications',
            service_handles='apt-a', apt_lock='get-lock-attr0',
            sync_objects='mutex-create-unlocked', mutex_waits='apt-unlocked',
            threading='create-preempt-core0', apt_init='application-first',
            resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'))
        init_kernel.allocate_main_thread([])
        init_session = apt_session(init_kernel)
        self.assertIn(2, init_kernel.service_endpoint_identity(init_session)['implemented_commands'])
        record = b.screen_capture_record()
        self.assertIsNone(record['value'])
        self.assertFalse(record['known'])
        self.assertIn('never seeded', record['provenance'])
        self.assertEqual(record['module_field'], 'screen_capture_post_permission')

    def test_dispatch_returns_the_typed_plan_then_the_runner_commits(self):
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k)
        answer = k.answer_send_sync_request(session, capture_snapshot(k))
        self.assertTrue(answer.ok, answer.reason)
        plan = answer.apt_screen_capture
        self.assertIsInstance(plan, model.ScreenCapturePlan)
        assert plan is not None
        self.assertIs(plan.committed, False)
        self.assertIsNone(backend(k).screen_capture_post_permission)

    def test_refusal_keeps_the_none_boundary_and_labels_the_command(self):
        k = make_capture_kernel()
        session = apt_session(k)
        mark_request(k)
        answer = k.answer_send_sync_request(session, capture_snapshot(k, parameter=1))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'apt_screen_capture_parameter_not_supported')
        failclosed = answer.failclosed or {}
        self.assertEqual(failclosed['known_command_label'], 'SetScreenCapturePostPermission')
        self.assertEqual(failclosed['screen_capture_prepare_reason'],
                         'apt_screen_capture_parameter_not_supported')
        self.assertIn(0x55, failclosed['implemented_commands'])
        self.assertIsNone(backend(k).screen_capture_post_permission)
        none_kernel = make_capture_kernel('none')
        none_session = apt_session(none_kernel)
        mark_request(none_kernel)
        refused = none_kernel.answer_send_sync_request(none_session, capture_snapshot(none_kernel))
        self.assertFalse(refused.ok)
        self.assertEqual(refused.reason, 'apt_command_unimplemented')
        self.assertNotIn(0x55, none_kernel.service_endpoint_identity(none_session)['implemented_commands'])
        # The Azahar command NAME is documentation, never enablement: the label names
        # the command while implemented_commands proves the policy did not enable it.
        self.assertEqual((refused.failclosed or {}).get('known_command_label'),
                         'SetScreenCapturePostPermission')
        self.assertNotIn(0x55, (refused.failclosed or {}).get('implemented_commands', []))


class CliGatingTests(unittest.TestCase):
    def make_inputs(self, root: Path) -> list[str]:
        exh = bytearray(make_exheader(text=(0x100000, 1, 0x1000), rodata=(0x101000, 1, 0x40),
                                     data=(0x102000, 1, 0x1000), bss=0x60,
                                     kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
        exh[0x20E], exh[0x20F] = 0x34, 0x30
        struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
        code = bytearray(0x3100)
        struct.pack_into('<I', code, 0, 0xEF00007F)
        (root / 'code').write_bytes(bytes(code))
        (root / 'exheader').write_bytes(bytes(exh))
        (root / 'crs').write_bytes(make_crs([(0x100000, 0x1000, 0), (0x101000, 0x40, 1),
                                             (0x102000, 0x1060, 2)], bss_size=0x60))
        return ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                '--crs', str(root / 'crs'), '--out', str(root / 'out')]

    def run_cli(self, args: list[str]) -> tuple[int, str, str]:
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            try:
                code = code_boot.main(args)
            except SystemExit as exit_signal:  # argparse usage errors exit 2 directly
                code = int(exit_signal.code or 0)
        return code, out.getvalue(), err.getvalue()

    def test_missing_dependencies_exit_2_without_a_report(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            args = self.make_inputs(root) + [
                '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                '--thread-context', 'kernel-tls', '--srv-protocol', 'app-notifications',
                '--apt-screen-capture', 'set-zero']
            code, _, err = self.run_cli(args)
            self.assertEqual(code, code_boot.EXIT_TOOL_ERROR)
            self.assertIn('--apt-screen-capture set-zero requires', err)
            self.assertFalse((root / 'out' / 'report.json').is_file())

    def test_policy_choices_are_exactly_none_and_set_zero(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            args = self.make_inputs(root) + ['--apt-screen-capture', 'other']
            code, _, err = self.run_cli(args)
            self.assertEqual(code, code_boot.EXIT_TOOL_ERROR)
            self.assertIn('invalid choice', err)
            self.assertFalse((root / 'out' / 'report.json').is_file())

    def test_none_is_the_default_and_the_flag_is_absent_from_a_default_run(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            args = self.make_inputs(root) + [
                '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                '--thread-context', 'kernel-tls', '--srv-protocol', 'app-notifications',
                '--service-handles', 'apt-a', '--max-instructions', '40']
            code, out, err = self.run_cli(args)
            self.assertEqual(err, '')
            self.assertEqual(code, code_boot.EXIT_EXPECTED_STOP)
            report = json.loads((root / 'out' / 'report.json').read_text())
            self.assertIsNone(report['apt_screen_capture'])
            self.assertNotIn('apt-screen-capture', out)


if __name__ == '__main__':
    unittest.main()
