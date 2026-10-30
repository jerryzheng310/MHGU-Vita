"""The five NDM-internal failure categories are TOOL ERRORS, never platform stops.

Reproduced defect (branch ``work/original-engine-startup`` at
``4cb953997d716eb3d8dd5b8fbb0832c88f545d84``): the NDM round added
``ndm_service_failclosed``, ``ndm_transaction_rolled_back``,
``ndm_transaction_rollback_failed``, ``stale_ndm_transaction_plan`` and
``ndm_postcommit_observation_failed`` to ``code_boot.PLATFORM_STOPS`` without
widening the independent pin. ``python -m unittest discover -p 'test_*.py'``
therefore reported ``Ran 1039 tests ... FAILED (failures=1)`` in
``ExpectedStopClassificationUnitTests.test_platform_stops_set_is_not_widened``:
``code_boot.PLATFORM_STOPS`` had exactly those five extra members and nothing
else. The pin (``test_code_boot_reporting.PINNED_PLATFORM_STOPS``) is the
published contract and is NOT changed here.

Those five categories are failures/refusals of ONE deferred ``ndm:u``
transaction -- a defect of this tool -- so they are removed from the published
set. They now reach the SAME judgement that feeds the report flag and
``main()``'s exit code and become ``EXIT_TOOL_ERROR``. What stays untouched:

* the genuinely unimplemented ``ndm:u`` business RPC keeps its own published
  boundary ``srv_ipc_failclosed`` (reason ``ndm_command_unimplemented``, exit 0);
* the normal GetServiceHandle / guest handle store / Close paths keep exit 0;
* the producer's own verdicts are never rewritten for the exit code:
  ``transaction_committed`` stays True (post-commit observation failed), False
  (contained rollback, or a stale plan refused before any write) or None (the
  restore could not be attested), ``reply_sent`` keeps False/True/absent and
  ``guest_resumed`` keeps False wherever no guest step ran.

Evidence boundary: every ``*CliTests`` case below runs the real
``code_boot.main`` -> real ``Runner`` -> real Unicorn CPU over GENERATED guest
bytes, and the failure is a REAL one: an exception raised inside one real
deferred-transaction checkpoint, a real live peer root replaced by an
equal-valued clone, or a generated guest that itself passes a NULL
``GetServiceHandle`` out pointer. Nothing mocks ``Runner.run`` and no
production test flag was added; ``*UnitTests`` are hand-built classification
units, not execution evidence.
"""
from __future__ import annotations

import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import code_boot
import ndm_service_boot
import test_apt_primary_cycle_cli_positive as base
import test_code_boot_reporting as reporting
import test_ndm_service_cli_positive as cli
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER

TEXT, RODATA, DATA = cli.TEXT, cli.RODATA, cli.DATA

NDM_INTERNAL_FAILURES = (
    'ndm_service_failclosed',
    'ndm_transaction_rolled_back',
    'ndm_transaction_rollback_failed',
    'stale_ndm_transaction_plan',
    'ndm_postcommit_observation_failed',
)


def run_main(root: Path, body: bytes, *, fault: str | None = None,
             stage: str | None = None) -> dict:
    """REAL ``code_boot.main`` over ``body`` with ONE real injected fault.

    The ``Runner`` is a real subclass (the disclosed pre-seed of the accepted
    NDM fixture: one real bound ``srv:`` session handle, exactly like
    ``test_ndm_service_cli_positive.run_cli``); ``run()`` is the real one.
    ``fault='raise'`` raises inside the requested real checkpoint (the
    transaction's own rollback path then runs); any other fault replaces one
    real live root with an equal-valued clone through ``cli._peer_fault``.
    """
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                 data=(DATA, 1, 0x1000), bss=0x60,
                                 kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    (root / 'code').write_bytes(body)
    (root / 'exheader').write_bytes(bytes(exh))
    (root / 'crs').write_bytes(make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1),
                                        (DATA, 0x1060, 2)], bss_size=0x60))
    flags = list(base.BASE_FLAGS)
    flags[flags.index('--service-handles') + 1] = cli.SUPERSET
    flags[flags.index('--srv-protocol') + 1] = 'app-notifications'
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
    out, err = io.StringIO(), io.StringIO()
    captured: dict = {}

    class Capturing(cli.NdmPreseedRunner):
        def setup(self):
            super().setup()
            captured['runner'] = self
            captured['manager'] = self.kernel.thread_manager if self.kernel else None

    applied: dict = {'fault': None, 'stage': None}

    def checkpoint(name: str) -> None:
        if fault is not None and stage == name:
            if fault == 'raise':
                raise RuntimeError('injected checkpoint failure: ' + name)
            manager = captured.get('manager') or getattr(captured.get('runner'), 'kernel', None)
            manager = getattr(manager, 'thread_manager', manager)
            if manager is not None:
                applied['fault'] = cli._peer_fault(manager, fault)
                applied['stage'] = name

    with (mock.patch.object(code_boot, 'Runner', Capturing),
          mock.patch.object(ndm_service_boot, '_checkpoint', side_effect=checkpoint),
          contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
        code = code_boot.main(args)
    report_path, trace_path = root / 'out/report.json', root / 'out/trace.json'
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': json.loads(report_path.read_text()) if report_path.is_file() else None,
            'trace': json.loads(trace_path.read_text()) if trace_path.is_file() else None,
            'runner': captured.get('runner'), 'fault_applied': applied}


def null_out_pointer_body() -> bytes:
    """The accepted guest, but the Get out pointer the helper receives is NULL.

    Only the fixture literal ``SETUP+0x1C`` (the helper's ``r0``) changes: the
    real helper still writes its 20-byte request and issues the real ``svc
    #0x32``. The host must refuse with ``ndm_get_out_pointer_unknown`` because a
    NULL caller out pointer cannot receive a reply word.
    """
    body = bytearray(cli.generated_body())
    struct.pack_into('<I', body, cli.SETUP - TEXT + 0x1C, 0)
    return bytes(body)


class NdmInternalStopPinningUnitTests(unittest.TestCase):
    """Hand-built classification units: NOT a Runner execution."""

    def test_the_five_internal_failures_are_not_platform_stops(self):
        for stop in NDM_INTERNAL_FAILURES:
            with self.subTest(stop=stop):
                self.assertNotIn(stop, code_boot.PLATFORM_STOPS)
                for detail in (None, {}, {'reason': 'invalid_release_plan'},
                               {'transaction_committed': True, 'guest_resumed': True}):
                    self.assertFalse(code_boot.stop_is_expected_platform_stop(stop, detail))

    def test_published_set_still_equals_the_independent_pin(self):
        # The pin is the contract: this round removes members from the published
        # set and never edits the expected set.
        self.assertEqual(frozenset(code_boot.PLATFORM_STOPS),
                         frozenset(reporting.PINNED_PLATFORM_STOPS))
        self.assertEqual(len(code_boot.PLATFORM_STOPS), 34)
        for stop in reporting.PINNED_PLATFORM_STOPS:
            self.assertTrue(code_boot.stop_is_expected_platform_stop(stop, {'reason': None}))

    def test_release_and_unknown_stop_semantics_are_unchanged(self):
        self.assertTrue(code_boot.stop_is_expected_platform_stop(
            'release_request_refused', {'reason': 'invalid_release_plan'}))
        self.assertFalse(code_boot.stop_is_expected_platform_stop(
            'release_request_refused', {'reason': 'release_request_failed'}))
        for stop in ('release_transaction_rolled_back', 'stale_plan',
                     'release_post_commit_observer_failed', 'ndm_service_rolled_back'):
            with self.subTest(stop=stop):
                self.assertFalse(code_boot.stop_is_expected_platform_stop(
                    stop, {'reason': 'invalid_release_plan'}))


class NdmInternalStopCliTests(unittest.TestCase):
    """Real ``code_boot.main`` runs; every expected stop below is a TOOL ERROR."""

    def _run(self, *, fault: str | None = None, stage: str | None = None,
             body: bytes | None = None) -> dict:
        with tempfile.TemporaryDirectory() as td:
            return run_main(Path(td), cli.generated_body() if body is None else body,
                            fault=fault, stage=stage)

    def _assert_tool_error(self, result, stop: str, *, committed, reply_sent,
                           guest_resumed):
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertNotEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        execution = report['execution']
        self.assertEqual(execution['stop_category'], stop)
        self.assertIs(execution['stop_is_expected_platform_stop'], False)
        self.assertIn(f'code_boot: exit={code_boot.EXIT_TOOL_ERROR} (tool error: {stop})',
                      result['stdout'])
        detail = execution['stop_detail']
        # The producer's own verdict is reported unchanged; only the exit code and
        # the expected-stop flag are classification, not producer state.
        self.assertIs(detail['transaction_committed'], committed)
        self.assertEqual(detail.get('reply_sent'), reply_sent)
        self.assertIs(detail.get('guest_resumed'), guest_resumed)
        return report, detail

    def _ndm_transport(self, report: dict) -> dict:
        service = next(s for s in report['service_handles']['registered_services']
                       if s['service_name'] == 'ndm:u')
        return service['transport']

    def _assert_nothing_published(self, report: dict) -> None:
        # No transaction record, no session, no reply and no Moves: the failed
        # transaction published nothing at all (no fake Result anywhere).
        self.assertIsNone(report.get('ndm_service'))
        transport = self._ndm_transport(report)
        self.assertEqual((transport['active_sessions'], transport['total_connections']),
                         (0, 0))
        backend = transport['server_backend']
        self.assertEqual((backend['requests_received'], backend['refused_requests'],
                          backend['replies_sent']), (0, 0, 0))

    def test_stale_plan_is_a_tool_error_and_publishes_nothing(self):
        result = self._run(fault='peer_ctx_clone', stage='apply_entry')
        report, detail = self._assert_tool_error(
            result, 'stale_ndm_transaction_plan', committed=False, reply_sent=None,
            guest_resumed=False)
        self.assertEqual(detail['reason'], 'stale_ndm_transaction_plan')
        self.assertEqual(detail['publication'], 'none')
        failures = ' '.join(detail.get('binding_failures') or [])
        self.assertTrue('peers' in failures or 'peer_projection' in failures, failures)
        self._assert_nothing_published(report)

    def test_contained_rollback_is_a_tool_error(self):
        result = self._run(fault='raise', stage='record')
        report, detail = self._assert_tool_error(
            result, 'ndm_transaction_rolled_back', committed=False, reply_sent=None,
            guest_resumed=False)
        self.assertEqual(detail['reason'], 'ndm_transaction_rolled_back')
        self.assertIs(detail['restoration_confirmed'], True)
        self.assertIn('injected checkpoint failure: record', detail['original_error'])
        self._assert_nothing_published(report)

    def test_unconfirmed_rollback_is_a_tool_error_with_unknown_state(self):
        result = self._run(fault='peer_ctx_clone', stage='model')
        report, detail = self._assert_tool_error(
            result, 'ndm_transaction_rollback_failed', committed=None, reply_sent=None,
            guest_resumed=False)
        self.assertEqual(detail['reason'], 'ndm_transaction_rollback_failed')
        self.assertIs(detail['restoration_confirmed'], False)
        self._assert_nothing_published(report)

    def test_postcommit_observation_failure_is_a_tool_error_after_a_real_commit(self):
        result = self._run(fault='peer_ctx_clone', stage='post_record_linearization')
        report, detail = self._assert_tool_error(
            result, 'ndm_postcommit_observation_failed', committed=True, reply_sent=None,
            guest_resumed=True)
        self.assertEqual(detail['reason'], 'observer_peer_roots_changed')
        # The commit REALLY happened: the transaction record and the live session
        # are reported as committed, never downgraded to make the exit code nicer.
        txn, = report['ndm_service']['transactions']
        self.assertTrue(txn['committed'])
        self.assertEqual(self._ndm_transport(report)['active_sessions'], 1)

    def test_null_out_pointer_request_refusal_is_a_tool_error(self):
        result = self._run(body=null_out_pointer_body())
        report, detail = self._assert_tool_error(
            result, 'ndm_service_failclosed', committed=None, reply_sent=False,
            guest_resumed=False)
        self.assertEqual(detail['reason'], 'ndm_get_out_pointer_unknown')
        self.assertTrue(detail['terminal'])
        self._assert_nothing_published(report)

    def test_normal_get_and_guest_handle_store_still_exit_zero(self):
        result = self._run()
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        execution = result['report']['execution']
        self.assertEqual(execution['stop_category'], 'svc_unhandled')
        self.assertIs(execution['stop_is_expected_platform_stop'], True)
        txn, = result['report']['ndm_service']['transactions']
        self.assertTrue(txn['committed'])
        self.assertEqual(self._ndm_transport(result['report'])['active_sessions'], 1)

    def test_unimplemented_ndm_business_rpc_keeps_its_published_boundary(self):
        with tempfile.TemporaryDirectory() as td:
            result = cli.run_cli(Path(td), business=True)
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        execution = result['report']['execution']
        self.assertEqual(execution['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(execution['stop_detail']['reason'], 'ndm_command_unimplemented')
        self.assertIs(execution['stop_is_expected_platform_stop'], True)
        self.assertFalse(execution['stop_detail']['reply_sent'])
        backend = self._ndm_transport(result['report'])['server_backend']
        self.assertEqual((backend['requests_received'], backend['refused_requests'],
                          backend['replies_sent']), (1, 1, 0))


if __name__ == '__main__':
    unittest.main()
