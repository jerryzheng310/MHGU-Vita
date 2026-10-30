"""Opt-in release through real synthetic Runner hooks and shared emulation budget."""
import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import apt_release_3ds
import apt_release_boot
import code_boot
import thread_boot
from test_apt_contended_runner import ContendedRunnerTests
from test_apt_lock import lock_backing
from test_wait_n_runner import fixture_files
from unicorn import arm_const as arm
from unicorn.unicorn import UcError


def fixture(profile='apt-single-waiter', budget=None, after_setup=None):
    captured = {}
    base_runner = code_boot.Runner
    class SyntheticRunner(base_runner):
        def __init__(self, layout, code, *args, **kwargs):
            body = bytearray(code)
            for offset, word in ((0x6c, 0xe59f01cc), (0x70, 0xef000014),
                                 (0x284, 0xe28fe034), (0x288, 0xe1a00000),
                                 (0x29c, 0xe12fff1e), (0x2c0, 0xe5840000),
                                 (0x2c4, 0xef00007f)):
                struct.pack_into('<I', body, offset, word)
            super().__init__(layout, bytes(body), *args, **kwargs)
            self.mutex_release = profile
    old_request = apt_release_boot.request
    def request(runner, uc, pc, raw, mode, size):
        sem_thread = runner.kernel.thread_manager.threads[2]
        captured['sem_masks'] = (bytes(sem_thread.initialized), bytes(sem_thread.kernel_written))
        if after_setup is not None:
            after_setup(runner, uc, pc)
        outcome = old_request(runner, uc, pc, raw, mode, size)
        if getattr(runner, '_test_stale', False) and outcome['ok']:
            runner.kernel.thread_manager.waits[3].timeout_s64 = 0
        return outcome
    with (mock.patch.object(code_boot, 'Runner', SyntheticRunner),
          mock.patch.object(apt_release_boot, 'request', side_effect=request)):
        result = ContendedRunnerTests()._contended_fixture(captured, budget=budget)
    return (*result, captured)


class ReleaseRunnerTests(unittest.TestCase):
    def test_cli_profile_dependencies(self):
        code, exh, crs = fixture_files()
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', code), ('exheader', exh), ('crs', crs)):
                (root / name).write_bytes(data)
            args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out'),
                    '--mutex-release', 'apt-single-waiter']
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                rc = code_boot.main(args)
            self.assertEqual(rc, code_boot.EXIT_TOOL_ERROR)
            self.assertIn('--mutex-release requires', stderr.getvalue())
            full = ['--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
                    '--fp-context', 'kernel-enabled-vfp', '--threading', 'create-preempt-core0-page8',
                    '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a', '--apt-lock', 'get-lock-attr0',
                    '--mutex-waits', 'apt-unlocked-and-contended', '--max-instructions', '30']
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                rc = code_boot.main(args + full)
            self.assertEqual(rc, code_boot.EXIT_EXPECTED_STOP, stderr.getvalue())
            report = json.loads((root / 'out/report.json').read_text())
            self.assertEqual(report['mutex_release']['profile'], 'apt-single-waiter')
            self.assertEqual(report['mutex_release']['transactions'], [])

    def test_actual_svc_bx_and_guest_store(self):
        k, runner, report, saved = fixture()
        m = k.thread_manager
        assert m is not None
        b = lock_backing(k)
        self.assertEqual(report['stop_category'], 'svc_unhandled')  # synthetic SVC7F after store
        self.assertEqual(m.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        self.assertIs(b.holding_owner, m.threads[3])
        self.assertEqual((b.priority, b.recursion, m.priorities[1], m.priorities[3]), (63, 1, 48, 47))
        self.assertIs(m.waits[2], saved['old_wait'])
        self.assertEqual(bytes(m.contexts[2]), saved['old_context'])
        self.assertEqual(bytes(runner.uc.mem_read(m.threads[2].slot_base, 512)), saved['old_tls'])
        self.assertEqual((bytes(m.threads[2].initialized), bytes(m.threads[2].kernel_written)), saved['sem_masks'])
        self.assertEqual(int.from_bytes(runner.uc.mem_read(m.threads[3].slot_base, 4), 'little'), 0)
        self.assertEqual(m.contexts[1].reg_read(arm.UC_ARM_REG_PC), 0x100074)
        self.assertEqual(m.contexts[1].reg_read(arm.UC_ARM_REG_R0), 0)
        rec, = report['mutex_release']['transactions']
        owner, child = rec['observers']
        self.assertEqual(owner['instructions'], [])
        bx, store = child['instructions']
        self.assertEqual((bx['thread_id'], bx['pc'], bx['raw_hex'], bx['next_pc']),
                         (3, 0x10029c, '1eff2fe1', 0x1002c0))
        self.assertEqual((store['pc'], store['raw_hex'], store['next_pc']), (0x1002c0, '000084e5', 0x1002c4))
        self.assertEqual(bx['before']['gpr']['r0'], 0)
        self.assertEqual(bx['before']['tpidruro'], m.threads[3].slot_base)
        self.assertEqual(rec['history']['owner_live_trap']['gpr']['pc'], 0x100070)
        self.assertTrue(rec['history']['context_loaded'])
        pre, post, checks = (rec['history'][key] for key in ('boundary_pre', 'boundary_post', 'boundary_checks'))
        self.assertEqual((pre['phase'], post['phase']), ('pre_release_owner_trap', 'post_release_waiter_loaded_before_guest'))
        self.assertIsNot(pre, post)
        self.assertTrue(all(checks['stable_components'].values()))
        self.assertTrue(all(value for key, value in checks.items() if key != 'stable_components'))
        a, z = pre['stable']['mutex'], post['stable']['mutex']
        self.assertEqual((a['owner_thread_id'], z['owner_thread_id'], a['recursion'], z['recursion']), (1, 3, 1, 1))
        self.assertEqual((pre['scheduler']['mutex_priority'], post['scheduler']['mutex_priority']), (47, 63))
        self.assertEqual((pre['scheduler']['waiter_result_ready'], post['scheduler']['waiter_result_ready']), (False, None))
        self.assertEqual((pre['scheduler']['current_id'], post['scheduler']['current_id']), (1, 3))
        self.assertEqual((pre['scheduler']['priorities'][1], post['scheduler']['priorities'][1]), (47, 48))
        self.assertEqual((pre['mutex_relation']['old_owner_held'], post['mutex_relation']['old_owner_held']), (True, False))
        self.assertEqual((pre['mutex_relation']['waiter_held'], post['mutex_relation']['waiter_held']), (False, True))
        self.assertIsNotNone(pre['stable']['apt_application']['pending'])
        self.assertTrue(pre['stable']['apt_application']['parameter_event']['signaled'])
        self.assertFalse(pre['stable']['apt_application']['notification_event']['signaled'])
        self.assertEqual(pre['stable']['event_registry']['current'], 1)
        self.assertEqual(pre['stable']['sm_registry']['records'][0]['notification_semaphore']['count'], 0)
        for key in ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                    'resource_backing_sha256', 'physical_pool_sha256', 'mutex_registry_sha256'):
            self.assertIsNotNone(pre['stable']['conserved'][key], key)
        self.assertEqual(pre['stable']['blocked_peers']['2'], post['stable']['blocked_peers']['2'])
        self.assertEqual(pre['stable']['blocked_peers']['2']['guest_known_mask_hex'], saved['sem_masks'][0].hex())
        self.assertEqual(pre['stable']['blocked_peers']['2']['kernel_known_mask_hex'], saved['sem_masks'][1].hex())
        self.assertFalse(m.exclusive['backend_monitor_clear_verified'])
        self.assertEqual(pre['cpu_architecture'], rec['history']['owner_live_trap'])
        self.assertEqual(post['cpu_architecture'], rec['history']['waiter_actual_architecture'])
        self.assertFalse(rec['guest_resumed_at_commit'])
        json.dumps(report)

    def test_live_boundary_observer_failure_semantics(self):
        original = apt_release_boot.boundary_snapshot
        for phase in ('pre_release_owner_trap', 'post_release_waiter_loaded_before_guest', 'post_invariant'):
            with self.subTest(phase=phase):
                captured = {}
                def faulty(runner, uc, plan, actual_phase, target=phase, result_capture=captured):
                    observed = original(runner, uc, plan, actual_phase)
                    if actual_phase == target or (target == 'post_invariant' and actual_phase.startswith('post_')):
                        result_capture['snapshot'] = observed
                        result_capture['architecture'] = thread_boot.snapshot(uc)
                        result_capture['current'] = runner.kernel.thread_state
                        if target == 'post_invariant':
                            observed['scheduler']['mutex_priority'] = -1
                            return observed
                        raise RuntimeError('injected live boundary failure')
                    return observed
                with mock.patch.object(apt_release_boot, 'boundary_snapshot', side_effect=faulty):
                    k, runner, report, saved = fixture()
                m = k.thread_manager
                assert m is not None
                is_pre = phase.startswith('pre_')
                self.assertEqual(report['stop_category'], 'release_precommit_observation_failed' if is_pre
                                 else 'release_postcommit_observation_failed')
                self.assertIs(report['stop_detail']['transaction_committed'], not is_pre)
                self.assertTrue(report['stop_detail']['terminal'])
                self.assertEqual(thread_boot.snapshot(runner.uc), captured['architecture'])
                self.assertIs(k.thread_state, captured['current'])
                self.assertEqual(m.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'} if is_pre
                                 else {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
                self.assertEqual(m.current_id, 1 if is_pre else 3)
                self.assertIs(lock_backing(k).holding_owner, m.threads[1 if is_pre else 3])
                self.assertIs(m.waits[2], saved['old_wait'])
                self.assertEqual(sorted(m.waits), [2, 3] if is_pre else [2])
                self.assertEqual(report['mutex_release']['transactions'], [])
                if not is_pre:
                    self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), 0x10029c)
                    self.assertNotIn('restoration_confirmed', report['stop_detail'])
                    self.assertTrue(report['stop_detail']['context_loaded'])
                if phase == 'post_invariant':
                    self.assertFalse(report['stop_detail']['boundary_checks']['scheduler_exact_release_delta'])
                    self.assertEqual(report['stop_detail']['boundary_post']['scheduler']['mutex_priority'], -1)

    def test_default_and_budget(self):
        k, _, report, _ = fixture(profile='none')
        assert k.thread_manager is not None
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(report['pc_at_stop'], 0x100070)
        self.assertEqual(k.thread_manager.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
        k, _, report, _ = fixture(budget=62)
        assert k.thread_manager is not None
        self.assertEqual(report['instruction_count'], 62)
        self.assertEqual(report['stop_category'], 'stopped_budget')
        self.assertEqual(len(report['mutex_release']['transactions']), 1)
        self.assertEqual(k.thread_manager.current_id, 3)
        self.assertEqual(report['pc_at_stop'], 0x10029c)

    def test_unsupported_and_failure_paths(self):
        for variant in ('wrongref', 'recursive', 'no_waiter', 'profile', 'ready', 'timeout', 'stale',
                        'restore', 'readback', 'scheduler', 'unrecoverable', 'post_commit'):
            with self.subTest(variant=variant):
                patcher = None
                def inject(runner, uc, pc, v=variant):
                    nonlocal patcher
                    m, b = runner.kernel.thread_manager, lock_backing(runner.kernel)
                    if v == 'wrongref': uc.reg_write(arm.UC_ARM_REG_R0, 0)
                    elif v == 'recursive': b.recursion = 2
                    elif v == 'no_waiter': b.waiters = ()
                    elif v == 'profile': runner.kernel.threading = 'create-preempt-core0'
                    elif v == 'ready': m.status[2] = 'Ready'
                    elif v == 'timeout': m.waits[3].timeout_s64 = 0
                    elif v == 'stale': runner._test_stale = True
                    elif v == 'post_commit': runner.release_transactions.extend([{}] * 8)  # capacity guard raises inside record_success
                    elif v == 'scheduler':
                        def checkpoint(name):
                            if name == 'scheduler': raise RuntimeError('injected')
                        patcher = mock.patch.object(apt_release_3ds, '_model_checkpoint', side_effect=checkpoint)
                        patcher.start()
                    elif v in ('restore', 'readback', 'unrecoverable'):
                        restore = uc.context_restore
                        calls = 0
                        def fail(ctx):
                            nonlocal calls
                            calls += 1
                            restore(ctx)
                            if (v == 'restore' and calls == 3) or (v == 'unrecoverable' and calls >= 3):
                                raise UcError(7)
                            if v == 'readback' and calls == 3:
                                uc.reg_write(arm.UC_ARM_REG_R7, 0xbad)
                        patcher = mock.patch.object(uc, 'context_restore', side_effect=fail)
                        patcher.start()
                    assert m is not None
                try:
                    k, _, report, _ = fixture(after_setup=inject)
                finally:
                    if patcher is not None:
                        patcher.stop()
                expected = ('release_request_refused' if variant in ('wrongref', 'recursive', 'no_waiter', 'profile', 'ready', 'timeout')
                            else 'stale_plan' if variant == 'stale'
                            else 'release_transaction_rollback_failed' if variant == 'unrecoverable'
                            else 'release_transaction_rolled_back' if variant in ('restore', 'readback', 'scheduler')
                            else 'release_post_commit_observer_failed')
                self.assertEqual(report['stop_category'], expected, report['stop_detail'])
                self.assertTrue(report['stop_detail']['terminal'])
                if variant in ('restore', 'readback', 'scheduler'):
                    assert k.thread_manager is not None
                    self.assertTrue(report['stop_detail']['restoration_confirmed'])
                    self.assertIs(report['stop_detail']['transaction_committed'], False)  # verified full rollback
                    self.assertEqual(k.thread_manager.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
                if variant == 'unrecoverable':
                    self.assertIs(report['stop_detail']['restoration_confirmed'], False)
                    self.assertIs(report['stop_detail']['transaction_committed'], None)  # commit status unknown, fail closed
                if variant == 'post_commit':
                    self.assertIs(report['stop_detail']['transaction_committed'], True)  # commit completed before observer fault
                    self.assertIn('release evidence capacity exceeded after commit', report['stop_detail']['error'])
                if variant == 'stale':
                    self.assertIs(report['stop_detail']['transaction_committed'], False)  # refusal before model commit started


class ReleaseCommitStatusMappingTests(unittest.TestCase):
    """Pure metadata mapping of failed release outcomes; no Runner executes here, so these are not real-Runner evidence."""

    def test_explicit_commit_status_is_preserved_verbatim(self):
        for value in (True, False, None):
            with self.subTest(explicit=value):
                outcome = {'ok': False, 'reason': 'release_transaction_rollback_failed',
                           'restoration_confirmed': False, 'transaction_committed': value}
                self.assertIs(thread_boot.release_commit_status(outcome), value)

    def test_missing_key_verified_full_rollback_is_false(self):
        outcome = {'ok': False, 'reason': 'release_transaction_rolled_back', 'restoration_confirmed': True}
        self.assertIs(thread_boot.release_commit_status(outcome), False)

    def test_missing_key_known_precommit_reasons_are_false(self):
        for reason in ('stale_plan', 'missing_release_request', 'release_recovery_capture_failed',
                       'invalid_live_trap', 'invalid_model_input', 'invalid_stage_receipt',
                       'model_snapshot_failed', 'release_request_refused'):
            with self.subTest(reason=reason):
                outcome = {'ok': False, 'reason': reason, 'restoration_confirmed': False}
                self.assertIs(thread_boot.release_commit_status(outcome), False)

    def test_missing_key_unknown_or_unconfirmed_reasons_are_none(self):
        for reason in ('release_transaction_rollback_failed', 'release_context_rollback_failed',
                       'release_model_rollback_failed', 'never_seen_future_reason'):
            with self.subTest(reason=reason):
                outcome = {'ok': False, 'reason': reason, 'restoration_confirmed': False}
                self.assertIs(thread_boot.release_commit_status(outcome), None)


if __name__ == '__main__':
    unittest.main()
