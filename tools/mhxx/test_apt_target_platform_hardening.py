"""Focused interface-abnormal / recovery hardening for the APT:A 0x101 layer.

Everything here exercises the REAL kernel, the REAL Unicorn engine and the REAL
deferred transaction: the only test-side objects are provider *subclasses* of the
documented public interface (a provider is the replaceable seam, so a provider
that lies or faults is exactly the case this round must contain) and the disclosed
``staged_pending`` pause helper of the accepted runner test.

Covered, one failure per test:

* the substitute provider consumes exactly one ``restore`` per rollback and ZERO
  on a clean commit (opaque contract != idempotent);
* a provider whose ``query``/``expected_post`` mutates its own state or a peer
  graph container and then raises is rolled back like any other fault;
* a genuinely read-only refusal (unknown value, disagreement, ``False`` value)
  leaves no state, no counter, no record and no reply;
* a corrupted declared value (``1``) applied during ``apply`` is rejected by the
  independent boundary and the WHOLE provider snapshot (value AND count) plus the
  12 reply bytes, the CPU and the roots are restored;
* ``restore`` returning ``ok=False`` / raising makes the rollback unconfirmed
  (``transaction_committed = None``), never ``False``;
* the exclusive-monitor trust claim is read from the ACTUAL model state: a revoke
  hook that raises while the monitor is still trusted is reported ``False`` /
  unconfirmed, and a hook that raises AFTER the real mutation is confirmed by the
  real read, not by a boolean constant;
* a provider replaced mid-transaction cannot be "restored" and no restore is
  issued to the impostor.
"""
from __future__ import annotations

import unittest
from unittest import mock

import apt_target_platform_3ds as model
import apt_target_platform_boot as boot
import exclusive_boot
import kernel_3ds as k3
from test_apt_target_platform_runner import boundary_state, make_runner, staged_pending


class OpaqueProvider(model.DeclaredOld3dsEffectiveTargetProvider):
    """Declared provider with observable call counts and injectable faults."""

    def __init__(self, *, query_hook=None, expected_hook=None, apply_hook=None,
                 restore_hook=None, restore_raises: bool = False):
        super().__init__()
        self.restore_invocations = 0
        self.hook_calls = 0
        self.query_invocations = 0
        self.expected_invocations = 0
        self.apply_invocations = 0
        self._query_hook = query_hook
        self._expected_hook = expected_hook
        self._apply_hook = apply_hook
        self._restore_hook = restore_hook
        self.restore_raises = restore_raises

    def query(self):
        self.query_invocations += 1
        result = super().query()
        if self._query_hook is None:
            return result
        self.hook_calls += 1
        return self._query_hook(self, result)

    def expected_post(self, query, before):
        self.expected_invocations += 1
        result = super().expected_post(query, before)
        if self._expected_hook is not None:
            return self._expected_hook(self, result)
        return result

    def apply(self, query):
        self.apply_invocations += 1
        result = super().apply(query)
        if self._apply_hook is not None:
            return self._apply_hook(self, result)
        return result

    def restore(self, snapshot):
        self.restore_invocations += 1
        if self._restore_hook is not None:
            return self._restore_hook(self, snapshot)
        if self.restore_raises:
            raise RuntimeError('injected provider restore failure')
        return super().restore(snapshot)


def _provider_state(provider) -> dict:
    return {'value': provider.declared_effective_target,
            'queries': provider.queries,
            'snapshot': provider.snapshot()}


class ProviderSnapshotContractTests(unittest.TestCase):
    def test_restore_recovers_the_declared_value_and_the_count_atomically(self):
        provider = model.DeclaredOld3dsEffectiveTargetProvider()
        provider.queries = 3
        before = provider.snapshot()
        # Simulate a buggy apply that changes the DECLARED value as well as the count.
        provider.declared_effective_target = model.TARGET_NEW3DS
        provider.queries = 4
        restored = provider.restore(before)
        self.assertTrue(restored['ok'])
        self.assertTrue(restored['changed'])
        self.assertEqual(provider.declared_effective_target, model.TARGET_OLD3DS)
        self.assertEqual(provider.queries, 3)
        self.assertEqual(provider.snapshot(), before)

    def test_a_malformed_snapshot_changes_nothing(self):
        provider = model.DeclaredOld3dsEffectiveTargetProvider()
        provider.queries = 2
        before = _provider_state(provider)
        cases = [
            {'provider': 'someone-else', 'value': 0, 'queries': 2},
            {'provider': provider.name, 'value': 1, 'queries': 2},
            {'provider': provider.name, 'value': True, 'queries': 2},
            {'provider': provider.name, 'value': '0', 'queries': 2},
            {'provider': provider.name, 'value': None, 'queries': 2},
            {'provider': provider.name, 'value': 0, 'queries': -1},
            {'provider': provider.name, 'value': 0, 'queries': True},
            {'provider': provider.name, 'value': 0, 'queries': None},
            {'provider': provider.name, 'value': 0},
            {},
        ]
        for snapshot in cases:
            verdict = provider.restore(snapshot)
            self.assertFalse(verdict['ok'], snapshot)
            self.assertEqual(_provider_state(provider), before, snapshot)

    def test_the_unknown_provider_refuses_a_foreign_snapshot(self):
        provider = model.FailClosedTargetPlatformProvider()
        self.assertEqual(provider.restore({})['reason'], 'snapshot_provider_mismatch')
        self.assertFalse(provider.restore({'provider': 'x', 'value': None,
                                           'queries': 0})['ok'])
        self.assertTrue(provider.restore(provider.snapshot())['ok'])


class QueryAndExpectationFaultTests(unittest.TestCase):
    def test_a_query_that_mutates_then_raises_is_rolled_back(self):
        def hook(provider, _result):
            provider.queries += 1
            provider.declared_effective_target = model.TARGET_NEW3DS
            raise RuntimeError('injected provider query fault')

        provider = OpaqueProvider()
        _kernel, runner, _session = make_runner(provider=provider)
        _run, _pending = staged_pending(runner)
        before = _provider_state(provider)  # value 0, count 0 (query never counts)
        def armed(provider, result):
            # call 1 = the transaction's own read-only re-validation, call 2 = the
            # transaction's actual query stage.
            if provider.hook_calls < 2:
                return result
            return hook(provider, result)

        provider._query_hook = armed
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['stage'], 'query')
        self.assertEqual(outcome['failure_kind'], 'fault')
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertIs(outcome['transaction_committed'], False)
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(outcome['provider_restore_invocations'], 1)
        self.assertEqual(provider.restore_invocations, 1)
        self.assertEqual(_provider_state(provider), before)
        self.assertEqual(getattr(runner, 'apt_target_platform_calls', []), [])

    def test_an_expectation_that_mutates_a_peer_then_raises_is_rolled_back(self):
        def hook(provider, _result):
            manager = provider_manager[0]
            tid = manager.current_id
            manager.status[tid] = manager.status.get(tid)  # same value, same dict
            manager.backing_waiters['injected'] = {}
            raise RuntimeError('injected expectation fault')

        provider_manager: list = []
        provider = OpaqueProvider(expected_hook=hook)
        kernel, runner, _session = make_runner(provider=provider)
        provider_manager.append(kernel.thread_manager)
        _run, _pending = staged_pending(runner)
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['stage'], 'expected')
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(provider.restore_invocations, 1)
        manager = kernel.thread_manager
        assert manager is not None
        self.assertNotIn('injected', manager.backing_waiters)

    def test_a_read_only_unknown_refusal_has_no_side_effect(self):
        provider = OpaqueProvider()
        kernel, runner, session = make_runner(provider=provider)
        _run, _pending = staged_pending(runner)
        provider._query_hook = lambda provider, result: (
            result if provider.hook_calls < 2
            else {'ok': True, 'known': False, 'value': None})
        before = boundary_state(kernel, runner, session)
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['reason'], 'apt_target_platform_unknown')
        self.assertEqual(outcome['stage'], 'query')
        self.assertTrue(outcome['controlled_refusal'])
        self.assertEqual(outcome.get('query_known', False), False)
        self.assertNotIn('restoration_confirmed', outcome)
        self.assertEqual(boundary_state(kernel, runner, session), before)
        self.assertEqual(provider.restore_invocations, 0)

    def test_a_read_only_expectation_refusal_has_no_side_effect(self):
        provider = OpaqueProvider(expected_hook=lambda provider, _r: {'ok': False})
        kernel, runner, session = make_runner(provider=provider)
        _run, _pending = staged_pending(runner)
        before = boundary_state(kernel, runner, session)
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'], 'apt_target_platform_expected_mismatch')
        self.assertEqual(outcome['stage'], 'expected')
        self.assertTrue(outcome['controlled_refusal'])
        self.assertIs(outcome['refusal_metadata']['expected_ok'], False)
        self.assertEqual(boundary_state(kernel, runner, session), before)
        self.assertEqual(provider.restore_invocations, 0)

    def test_a_boolean_query_value_is_not_accepted_as_zero(self):
        provider = OpaqueProvider()
        _kernel, runner, _session = make_runner(provider=provider)
        _run, _pending = staged_pending(runner)
        provider._query_hook = lambda provider, result: (
            result if provider.hook_calls < 2
            else {'ok': True, 'known': True, 'value': False})
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_target_not_supported')
        self.assertTrue(outcome['controlled_refusal'])
        self.assertEqual(outcome['refusal_metadata']['query_value_type'], 'bool')
        self.assertEqual(provider.restore_invocations, 0)
        self.assertEqual(provider.queries, 0)

    def test_a_boolean_expected_value_is_not_accepted_as_zero(self):
        provider = OpaqueProvider(
            expected_hook=lambda provider, result: {**result, 'value': False})
        _kernel, runner, _session = make_runner(provider=provider)
        _run, _pending = staged_pending(runner)
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_expected_mismatch')
        self.assertEqual(outcome['refusal_metadata']['expected_value_type'], 'bool')
        self.assertEqual(provider.restore_invocations, 0)

    def test_a_boolean_query_count_from_apply_is_a_fault_not_a_count(self):
        provider = OpaqueProvider(
            apply_hook=lambda provider, result: {'ok': True, 'queries': True})
        _kernel, runner, _session = make_runner(provider=provider)
        _run, _pending = staged_pending(runner)
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['stage'], 'provider')
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(provider.queries, 0)


class ApplyAndRestoreFaultTests(unittest.TestCase):
    def test_apply_corrupting_the_declared_value_is_rejected_and_fully_restored(self):
        def hook(provider, result):
            provider.declared_effective_target = model.TARGET_NEW3DS
            return result

        provider = OpaqueProvider(apply_hook=hook)
        kernel, runner, session = make_runner(provider=provider)
        _run, _pending = staged_pending(runner)
        before = boundary_state(kernel, runner, session)
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['stage'], 'post_observe')
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertTrue(outcome['provider_state_restored'])
        self.assertEqual(provider.restore_invocations, 1)
        self.assertEqual(provider.snapshot(), before['provider'])
        self.assertEqual(boundary_state(kernel, runner, session)['reply_bytes'],
                         before['reply_bytes'])
        self.assertEqual(boundary_state(kernel, runner, session)['cpu'],
                         before['cpu'])
        self.assertEqual(getattr(runner, 'apt_target_platform_calls', []), [])

    def test_a_restore_that_reports_failure_makes_the_rollback_unknown(self):
        provider = OpaqueProvider(
            restore_hook=lambda provider, snapshot: {'ok': False, 'changed': False})
        _kernel, runner, _session = make_runner(provider=provider)

        def boom(stage):
            if stage == 'mask_mark':
                raise RuntimeError('injected failure after the reply write')

        _run, _pending = staged_pending(runner)
        with mock.patch.object(boot, '_checkpoint', side_effect=boom):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rollback_failed')
        self.assertIsNone(outcome['transaction_committed'])
        self.assertFalse(outcome['provider_state_restored'])
        self.assertEqual(outcome['provider_restore_invocations'], 1)
        self.assertEqual(provider.restore_invocations, 1)

    def test_a_restore_that_raises_makes_the_rollback_unknown(self):
        provider = OpaqueProvider(restore_raises=True)
        _kernel, runner, _session = make_runner(provider=provider)

        def boom(stage):
            if stage == 'mask_mark':
                raise RuntimeError('injected failure after the reply write')

        _run, _pending = staged_pending(runner)
        with mock.patch.object(boot, '_checkpoint', side_effect=boom):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertIsNone(outcome['transaction_committed'])
        self.assertFalse(outcome['provider_state_restored'])
        self.assertEqual(provider.restore_invocations, 1)

    def test_a_clean_commit_never_calls_restore(self):
        provider = OpaqueProvider()
        _kernel, runner, _session = make_runner(provider=provider)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'svc_unhandled')
        self.assertEqual(len(run['apt_target_platform']['transactions']), 2)
        self.assertEqual(provider.restore_invocations, 0)
        self.assertEqual(provider.queries, 2)

    def test_a_replaced_provider_is_never_restored_by_the_rollback(self):
        provider = OpaqueProvider()
        impostor = OpaqueProvider()
        kernel, runner, _session = make_runner(provider=provider)
        _run, _pending = staged_pending(runner)

        def boom(stage):
            if stage == 'mask_mark':
                # A same-value clone replaces the live provider mid-transaction.
                backend = kernel.service_registry['APT:A'].transport.server_backend
                assert isinstance(backend, k3.APTServerService)
                backend.target_platform_provider = impostor

        with mock.patch.object(boot, '_checkpoint', side_effect=boom):
            outcome = boot.apply_transition(runner, runner.uc)
        # The REAL provider (whose own state the apply already changed) is restored
        # exactly once; the impostor is never asked to restore anything, and the
        # live binding itself is put back and verified.
        self.assertIs(outcome['transaction_committed'], False)
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(outcome['provider_restore_invocations'], 1)
        self.assertEqual(provider.restore_invocations, 1)
        self.assertEqual(impostor.restore_invocations, 0)
        self.assertTrue(outcome['provider_state_restored'])
        live_backend = kernel.service_registry['APT:A'].transport.server_backend
        assert isinstance(live_backend, k3.APTServerService)
        self.assertIs(live_backend.target_platform_provider, provider)


class ExclusiveTrustTruthTests(unittest.TestCase):
    def _failing_run(self, kernel, runner, *, already_trusted: bool):
        if already_trusted:
            manager = kernel.thread_manager
            manager.exclusive = {'thread_id': manager.current_id,
                                 'generation': manager.exclusive_generation,
                                 'trusted': True,
                                 'reason': 'test_native_exclusive_completion',
                                 'backend_monitor_clear_verified': True}
        _run, _pending = staged_pending(runner)

        def boom(stage):
            if stage == 'mask_mark':
                raise RuntimeError('injected failure after the reply write')

        with mock.patch.object(boot, '_checkpoint', side_effect=boom):
            return boot.apply_transition(runner, runner.uc)

    def test_a_revoke_hook_that_raises_before_the_real_mutation_is_not_claimed(self):
        kernel, runner, _session = make_runner()
        with mock.patch.object(exclusive_boot, 'context_loaded',
                               side_effect=RuntimeError('injected revoke failure')):
            outcome = self._failing_run(kernel, runner, already_trusted=True)
        self.assertIs(outcome['exclusive_trust_revoked'], False)
        self.assertIs(outcome['exclusive_revoke_attempted'], True)
        self.assertEqual(outcome['exclusive_monitor']['trusted'], True)
        self.assertFalse(outcome['restoration_confirmed'])
        self.assertIsNone(outcome['transaction_committed'])
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rollback_failed')

    def test_a_revoke_hook_that_raises_after_the_real_mutation_is_confirmed(self):
        kernel, runner, _session = make_runner()
        real = exclusive_boot.context_loaded

        def mutate_then_raise(manager, thread_id, reason):
            real(manager, thread_id, reason)
            raise RuntimeError('injected revoke failure after the real mutation')

        with mock.patch.object(exclusive_boot, 'context_loaded',
                               side_effect=mutate_then_raise):
            outcome = self._failing_run(kernel, runner, already_trusted=True)
        self.assertIs(outcome['exclusive_trust_revoked'], True)
        self.assertEqual(outcome['exclusive_monitor']['trusted'], False)
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertIs(outcome['transaction_committed'], False)

    def test_the_trust_claim_is_the_actual_model_state_on_a_plain_rollback(self):
        kernel, runner, _session = make_runner()
        outcome = self._failing_run(kernel, runner, already_trusted=False)
        manager = kernel.thread_manager
        assert manager is not None
        self.assertIs(outcome['exclusive_trust_revoked'],
                      manager.exclusive.get('trusted') is False)
        self.assertTrue(outcome['restoration_confirmed'])


if __name__ == '__main__':
    unittest.main()
