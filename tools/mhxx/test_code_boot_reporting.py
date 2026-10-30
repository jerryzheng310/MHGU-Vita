"""Synthetic regression for the tool's stdout IPC summary and expected-stop logic.

Two defects were exposed by the ONE authorized APT Glance capture
(`docs/evidence/runtime/code-boot-apt-glance`). Both are reproduced here with
GENERATED guest bytes only; the original MHXX image is never run.

1. The unified IPC printer indexed ``ipc['bound_pid_before']`` /
   ``ipc['bound_pid_after']`` for EVERY service, but the GlanceParameter record
   carries no server PID binding (the APT model never binds one). The KeyError
   happened after ``trace.json``/``report.json`` had been written, so the real
   run exited 1 although both artifacts existed. The summary is now driven by
   FIELD PRESENCE, the reply state distinguishes True/False/unknown(None), and
   no PID/0/placeholder is invented for a service that records none.
2. ``release_request_refused`` + ``stop_detail.reason == 'invalid_release_plan'``
   is a valid fail-closed refusal of an only partly implemented platform
   feature, but the stop was not in ``PLATFORM_STOPS``, so a crash-free run
   could not report the expected-stop exit. ONE helper
   (:func:`code_boot.stop_is_expected_platform_stop`) now feeds BOTH the report
   flag and ``main()``'s exit code, and it accepts exactly that stop+reason
   pair: every other release reason and every unknown stop stays a tool error.

Evidence boundaries in this module:

* ``RealCli*`` cases call ``code_boot.main`` with generated ``.code``/
  ``exheader``/``.crs`` files and a REAL ``Kernel3DS``/``ThreadManager``/
  ``Unicorn`` Runner, so real SVC hooks and the real commit run. Only the APT
  application slot and the ``srv:`` client session of the Glance case are
  arranged by the test in the same kernel (the guest of that fixture does not
  execute Initialize/RegisterClient itself); everything the assertion is about
  (the request capture, the commit, the printer, the exit code) is real.
* ``*ReporterUnitTests`` / ``*ClassificationUnitTests`` use hand-built schemas
  and are NOT CPU/CLI execution evidence.
"""
import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import apt_glance_boot
import apt_init_3ds
import apt_release_3ds
import code_boot
import test_apt_glance_runner as glance
from test_apt_lock import apt_session

TEXT_BASE = 0x100000
THUMB_BASE = 0x100100
OUTVAR = 0x2E5000            # writable word in the generated RW data segment
SENTINEL_ADDR = 0x2E7000     # bss byte the generated guest writes before stopping
NAME_ADDR = 0x100200         # NUL-terminated port name inside the text segment
BODY_SIZE = glance.BODY_SIZE

KERNEL_CLI = [
    '--max-instructions', '2000', '--cpu', 'arm11mpcore',
    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
    '--thread-context', 'kernel-tls', '--fp-context', 'kernel-enabled-vfp',
    '--system-profile', 'old3ds-exheader', '--resource-limits', 'application-commit',
]
RELEASE_CLI = KERNEL_CLI + [
    '--threading', 'create-preempt-core0-page8', '--srv-protocol', 'app-notifications',
    '--service-handles', 'apt-a', '--apt-lock', 'get-lock-attr0',
    '--mutex-waits', 'apt-unlocked-and-contended', '--mutex-release', 'apt-single-waiter',
]
PINNED_PLATFORM_STOPS = frozenset({
    'svc_unhandled', 'wait_n_failclosed', 'system_clock_failclosed',
    'handle_op_failclosed', 'memory_control_failclosed', 'memory_query_failclosed',
    'process_info_failclosed', 'thread_id_failclosed', 'srv_connect_failclosed',
    'srv_ipc_failclosed', 'srv_ipc_unimplemented', 'thread_wait_failclosed',
    'apt_mutex_failclosed', 'apt_mutex_reacquire_failclosed',
    'apt_mutex_reacquire_observer_record_capacity',
    'apt_mutex_reacquire_observer_identity_mismatch',
    'apt_screen_capture_failclosed',
    'apt_screen_capture_observer_record_capacity',
    'apt_screen_capture_observer_identity_mismatch',
    'apt_screen_capture_postcommit_publish_failed',
    'resource_limit_failclosed', 'cp15_coproc_access',
    'cp15_tpidruro_unexpected', 'cp15_native_mismatch', 'tls_uninitialized_read',
    'tls_unallocated_slot_read', 'tls_unallocated_slot_write',
    'config_memory_unknown_read', 'unmapped_access', 'permission_violation',
    'invalid_instruction', 'unsupported_platform_instruction', 'kernel_limit',
    'apt_glance_postcommit_observation_failed',
})


class _Arm:
    """Two-pass encoder for the generated guest bodies (no original bytes)."""

    def __init__(self, base: int):
        self.base = base
        self.words: list[int] = []
        self.literals: list[int] = []
        self.fixups: list[tuple[int, int, int]] = []

    def _emit(self, word: int) -> int:
        self.words.append(word)
        return len(self.words) - 1

    def ldr_literal(self, rd: int, value: int) -> None:
        index = self._emit(0)
        self.literals.append(value & 0xFFFFFFFF)
        self.fixups.append((index, len(self.literals) - 1, rd))

    def store(self, rt: int, rn: int, offset: int) -> None:
        self._emit(0xE5800000 | (rn << 16) | (rt << 12) | offset)

    def load(self, rt: int, rn: int, offset: int) -> None:
        self._emit(0xE5900000 | (rn << 16) | (rt << 12) | offset)

    def mov_reg(self, rd: int, rm: int) -> None:
        self._emit(0xE1A00000 | (rd << 12) | rm)

    def mov_imm(self, rd: int, imm: int) -> None:
        self._emit(0xE3A00000 | (rd << 12) | imm)

    def svc(self, number: int) -> None:
        self._emit(0xEF000000 | number)

    def assemble(self) -> list[int]:
        pool_addr = self.base + 4 * len(self.words)
        for index, literal_index, rd in self.fixups:
            offset = pool_addr + 4 * literal_index - (self.base + 4 * index + 8)
            assert 0 <= offset < 4096 and offset % 4 == 0, offset
            self.words[index] = 0xE59F0000 | (rd << 12) | offset
        return list(self.words) + list(self.literals)


def _body(words: list[int], name: bytes, name_addr: int = NAME_ADDR) -> bytes:
    body = bytearray(BODY_SIZE)
    for index, word in enumerate(words):
        struct.pack_into('<I', body, index * 4, word)
    body[name_addr - TEXT_BASE:name_addr - TEXT_BASE + len(name)] = name
    struct.pack_into('<I', body, OUTVAR - TEXT_BASE, 0)
    return bytes(body)


def register_client_body(name: bytes = b'srv:\0') -> bytes:
    """Generated guest: ConnectToPort(name) then srv: RegisterClient (SVC 0x32).

    The register-client request (header 0x00010002, CallingPid descriptor 0x20)
    is written by the GUEST into its own TLS command buffer, so the record the
    printer reads is a real capture of this run.
    """
    arm = _Arm(TEXT_BASE)
    arm.ldr_literal(0, OUTVAR)
    arm.ldr_literal(1, NAME_ADDR)
    arm.svc(0x2D)                       # ConnectToPort: R0=Result, R1=handle
    arm.mov_reg(6, 1)
    arm._emit(0xEE1D4F70)               # mrc p15,0,r4,c13,c0,3  (TLS base)
    arm._emit(0xE2844080)               # add r4,r4,#0x80        (command buffer)
    arm.ldr_literal(5, 0x10002)
    arm.store(5, 4, 0)
    arm.ldr_literal(5, 0x20)
    arm.store(5, 4, 4)
    arm.mov_reg(0, 6)
    arm.svc(0x32)
    arm.load(1, 4, 0)                   # original guest reads the reply Result
    arm.mov_imm(0, 0x5A)
    arm.ldr_literal(3, SENTINEL_ADDR)
    arm.store(0, 3, 0)
    arm.svc(0x7F)
    return _body(arm.assemble(), name)


def release_body(thumb_trap: bool = False) -> bytes:
    """Generated guest that issues SVC 0x14 (ReleaseMutex) in the chosen mode."""
    if not thumb_trap:
        arm = _Arm(TEXT_BASE)
        arm.mov_imm(0, 0)               # R0 = 0: not a mutex handle -> refused plan
        arm.svc(0x14)
        arm.svc(0x7F)
        return _body(arm.assemble(), b'srv:\0')
    arm = _Arm(TEXT_BASE)
    arm.ldr_literal(3, THUMB_BASE | 1)
    arm._emit(0xE12FFF13)               # bx r3
    body = bytearray(_body(arm.assemble(), b'srv:\0'))
    struct.pack_into('<HH', body, THUMB_BASE - TEXT_BASE, 0xDF14, 0xDF7F)
    return bytes(body)


def write_inputs(root: Path, body: bytes) -> dict:
    exheader, crs = glance.build_exheader(), glance.build_crs()
    (root / 'code').write_bytes(body)
    (root / 'exheader').write_bytes(exheader)
    (root / 'crs').write_bytes(crs)
    return {'--code': str(root / 'code'), '--exheader': str(root / 'exheader'),
            '--crs': str(root / 'crs'), '--out': str(root / 'out')}


def run_cli(root: Path, body: bytes, flags: list[str], extra=()) -> dict:
    """The REAL CLI entry point (report/trace/printer/exit code unchanged)."""
    paths = write_inputs(root, body)
    args = ['--code', paths['--code'], '--exheader', paths['--exheader'],
            '--crs', paths['--crs'], '--out', paths['--out']] + flags + list(extra)
    out, err = io.StringIO(), io.StringIO()
    seen: dict = {}
    real_build_report = code_boot.build_report

    def spy(args, layout, run, *rest, **kwargs):
        seen['run'] = run
        return real_build_report(args, layout, run, *rest, **kwargs)

    with (mock.patch.object(code_boot, 'build_report', side_effect=spy),
          contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
        code = code_boot.main(args)
    report_path = root / 'out/report.json'
    report = json.loads(report_path.read_text()) if report_path.exists() else None
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': report, 'run': seen.get('run'),
            'report_exists': report_path.exists(),
            'trace_exists': (root / 'out/trace.json').exists()}


def run_glance_cli(root: Path, *, rollback: bool = False) -> dict:
    """Real CLI run of the existing Glance Kernel/Runner fixture body.

    The only harness work is the APT first-application slot and the ``srv:``
    client session in the CLI-built kernel (that fixture's guest program does
    not execute Initialize/RegisterClient itself); the SVC 0x32 trap, the
    three-stage commit, the native reply consumption and the whole printer/exit
    path are the real ones.
    """
    real_runner = code_boot.Runner
    seen: dict = {}

    class GlanceCliRunner(real_runner):
        def __init__(self, layout, code, *args, **kwargs):
            kernel = kwargs['kernel'] if 'kernel' in kwargs else args[3]
            assert kernel is not None
            assert kernel.process_state is not None and kernel.process_identity is not None
            assert kernel.handles is not None
            backend = kernel.service_registry['APT:A'].transport.server_backend
            slot = backend.application
            assert slot is not None
            slot.initialize(0x300, 0, kernel.process_state.program_id)
            for event in (slot.notification_event, slot.parameter_event):
                ref = apt_init_3ds.ServiceEventRef(event, kernel.process_identity.pid, 0, 0)
                kernel.handles.allocate('ServiceEventRef', 0, 0, session=ref)
                event.guest_refs += 1
            session = apt_session(kernel)
            seen['handle'] = session.handle
            super().__init__(layout, glance.build_body(session.handle), *args, **kwargs)

    def checkpoint(name):
        if rollback and name == 'payload_written':
            raise RuntimeError('injected payload checkpoint')

    with (mock.patch.object(code_boot, 'Runner', GlanceCliRunner),
          mock.patch.object(apt_glance_boot, '_checkpoint', side_effect=checkpoint)):
        # The file on disk is the SAME generated program with an unused handle
        # literal; the executed body only differs in the runtime session handle.
        result = run_cli(root, glance.build_body(0), KERNEL_CLI + [
            '--threading', 'create-preempt-core0', '--srv-protocol', 'app-notifications',
            '--service-handles', 'apt-a', '--apt-lock', 'get-lock-attr0',
            '--sync-objects', 'mutex-create-unlocked', '--mutex-waits', 'apt-unlocked',
            '--apt-init', 'application-first', '--apt-parameters', 'glance-wakeup'])
    result['handle'] = seen.get('handle')
    return result


def ipc_lines(stdout: str) -> list[str]:
    return [line for line in stdout.splitlines()
            if line.startswith('code_boot: ipc reply_sent')]


class IpcReplySummaryReporterUnitTests(unittest.TestCase):
    """Pure printer helper on hand-built schemas: reporter unit, NOT CPU/CLI proof."""

    def test_reply_state_distinguishes_true_false_and_unknown(self):
        for state in (True, False):
            with self.subTest(state=state):
                line = code_boot.ipc_reply_summary({'reply_sent': state, 'reason': None})
                self.assertIn(f'ipc reply_sent={state}', line)
        for ipc in ({'reply_sent': None}, {}, {'reply_sent': 1}, {'reply_sent': 0}):
            with self.subTest(ipc=ipc):
                self.assertIsNone(code_boot.ipc_reply_sent_state(ipc))
                line = code_boot.ipc_reply_summary({**ipc, 'reason': 'unknown_state'})
                self.assertIn('ipc reply_sent=unknown', line)
                self.assertIn('reason=unknown_state', line)
                self.assertNotIn('reply_sent=False', line)
                self.assertNotIn('no reply', line)

    def test_false_keeps_the_original_refusal_wording(self):
        line = code_boot.ipc_reply_summary({'reply_sent': False, 'reason': 'unknown_session_handle'})
        self.assertEqual(line, 'code_boot: ipc reply_sent=False '
                               'reason=unknown_session_handle (no reply, no implicit success)')

    def test_pid_summary_is_driven_by_field_presence_only(self):
        cases = (
            ({'bound_pid_before': '0xffffffff', 'bound_pid_after': '0x10'},
             'bound_pid=0xffffffff->0x10'),
            ({'bound_pid_before': '0xffffffff'},
             'bound_pid=0xffffffff->unrecorded (this service records no post-request binding)'),
            ({'bound_pid_after': '0x10'},
             'bound_pid=unrecorded->0x10 (this service records no pre-request binding)'),
            ({}, 'bound_pid=n/a (no server PID binding is recorded for this service)'),
        )
        for ipc, expected in cases:
            with self.subTest(ipc=ipc):
                self.assertEqual(code_boot.ipc_bound_pid_summary(ipc), expected)

    def test_glance_shaped_record_needs_no_invented_pid(self):
        # The shape of the real Glance record: reply_sent True, a 36-byte reply,
        # bound_pid_before only, no header/service_result keys.
        ipc = {'reply_sent': True, 'transport_result': 0,
               'reply': {'address': '0x1ff82080', 'byte_length': 36,
                         'wire_words': ['0xe0104']},
               'bound_pid_before': '0xffffffff', 'apt_glance': {'ok': True}}
        line = code_boot.ipc_reply_summary(ipc)
        self.assertIn('ipc reply_sent=True', line)
        self.assertIn('bytes=36', line)
        self.assertIn('bound_pid=0xffffffff->unrecorded', line)
        self.assertNotIn('header=None', line)
        self.assertNotIn('service_result=None', line)
        self.assertNotIn('translated=', line)


class ExpectedStopClassificationUnitTests(unittest.TestCase):
    """Hand-built stop details: classification unit, NOT a Runner execution."""

    def test_platform_stops_set_is_not_widened(self):
        self.assertEqual(code_boot.PLATFORM_STOPS, PINNED_PLATFORM_STOPS)
        self.assertNotIn('release_request_refused', code_boot.PLATFORM_STOPS)
        self.assertEqual(code_boot.RELEASE_PLATFORM_REFUSAL_REASONS,
                         frozenset({'invalid_release_plan'}))
        self.assertIn('thread_wait_failclosed', code_boot.PLATFORM_STOPS)

    def test_release_plan_refusal_is_the_only_expected_release_subset(self):
        self.assertTrue(code_boot.stop_is_expected_platform_stop(
            'release_request_refused', {'reason': 'invalid_release_plan'}))
        for reason in ('invalid_release_trap', 'release_request_failed',
                       'release_profile_mismatch', 'release_request_pending',
                       'never_seen_future_reason', '', None, 7):
            with self.subTest(reason=reason):
                self.assertFalse(code_boot.stop_is_expected_platform_stop(
                    'release_request_refused', {'reason': reason}))
        for detail in (None, {}, 'invalid_release_plan', ['invalid_release_plan']):
            with self.subTest(detail=detail):
                self.assertFalse(code_boot.stop_is_expected_platform_stop(
                    'release_request_refused', detail))

    def test_unknown_stops_stay_tool_errors(self):
        for stop in ('apt_glance_rolled_back', 'stale_plan', 'release_transaction_rolled_back',
                     'release_post_commit_observer_failed', 'never_seen_future_stop'):
            with self.subTest(stop=stop):
                self.assertFalse(code_boot.stop_is_expected_platform_stop(
                    stop, {'reason': 'invalid_release_plan'}))

    def test_platform_stop_members_are_still_expected(self):
        for stop in PINNED_PLATFORM_STOPS:
            with self.subTest(stop=stop):
                self.assertTrue(code_boot.stop_is_expected_platform_stop(stop, {'reason': None}))


class RealCliIpcSummaryTests(unittest.TestCase):
    """Real ``code_boot.main`` runs with generated guest bytes (no original game)."""

    def test_srv_register_client_pid_binding_output_is_unchanged(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), register_client_body(), KERNEL_CLI + [
                '--srv-protocol', 'app-notifications'])
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP, result['stdout'][-2000:])
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP
                         if result['report']['execution']['stop_is_expected_platform_stop']
                         else code_boot.EXIT_TOOL_ERROR)
        lines = ipc_lines(result['stdout'])
        self.assertEqual(len(lines), 1, lines)
        # The historical normal-service line, byte for byte (both PID fields exist).
        self.assertEqual(
            lines[0],
            'code_boot: ipc reply_sent=True header=0x10040 service_result=0 bytes=8 '
            "transport_result=0 translated=['0x10002', '0x20', '0x10'] "
            'bound_pid=0xffffffff->0x10')
        ipc = result['run']['srv_connect']['ipc_request']
        self.assertIs(ipc['reply_sent'], True)
        self.assertIn('bound_pid_before', ipc)
        self.assertIn('bound_pid_after', ipc)

    def test_glance_reply_without_srv_pid_fields_does_not_interrupt_the_printer(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_glance_cli(Path(td))
        self.assertEqual(result['stderr'], '')
        self.assertTrue(result['report_exists'] and result['trace_exists'])
        # Old code raised KeyError on exactly this record shape; the same record
        # really lacks the post-request binding (no fake key was added either).
        record, = result['report']['apt_glance']['transactions']
        self.assertIs(record['apt_glance']['reply_sent'], True)
        self.assertIs(record['apt_glance']['ok'], True)
        # The record the printer read, before and after the fix: it really has no
        # post-request binding, and the fix did not add one to the record.
        ipc = result['run']['srv_connect']['ipc_request']
        self.assertIs(ipc['reply_sent'], True)
        self.assertIn('bound_pid_before', ipc)
        self.assertNotIn('bound_pid_after', ipc)
        self.assertEqual([key for key in ipc if 'bound_pid' in key or 'pid_bind' in key],
                         ['bound_pid_before'])
        with self.assertRaises(KeyError):
            ipc['bound_pid_after']
        lines = ipc_lines(result['stdout'])
        self.assertEqual(len(lines), 1, lines)
        self.assertIn('ipc reply_sent=True', lines[0])
        self.assertIn('bytes=36', lines[0])
        self.assertIn('transport_result=0', lines[0])
        self.assertIn('bound_pid=0xffffffff->unrecorded', lines[0])
        self.assertNotIn('->0', lines[0])
        self.assertNotIn('header=None', lines[0])
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP, result['stdout'][-2000:])
        self.assertIn('code_boot: report=', result['stdout'])
        self.assertEqual(result['report']['execution']['stop_category'], 'svc_unhandled')
        self.assertIs(result['report']['execution']['stop_is_expected_platform_stop'], True)

    def test_glance_rollback_prints_reply_sent_false_and_stays_a_tool_error(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_glance_cli(Path(td), rollback=True)
        self.assertTrue(result['report_exists'])
        self.assertEqual(result['report']['execution']['stop_category'], 'apt_glance_rolled_back')
        self.assertIs(result['report']['execution']['stop_is_expected_platform_stop'], False)
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertEqual(ipc_lines(result['stdout']),
                         [('code_boot: ipc reply_sent=False reason=None '
                           '(no reply, no implicit success)')])
        self.assertIn('code_boot: exit=2 (tool error: apt_glance_rolled_back)', result['stdout'])


class RealCliExpectedStopTests(unittest.TestCase):
    """Same judgement feeds the report flag and the exit code, on real runs."""

    def _assert_consistent(self, result):
        report_flag = result['report']['execution']['stop_is_expected_platform_stop']
        self.assertEqual(result['exit'],
                         code_boot.EXIT_EXPECTED_STOP if report_flag else code_boot.EXIT_TOOL_ERROR)

    def test_invalid_release_plan_is_an_expected_stop_and_not_game_completion(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), release_body(), RELEASE_CLI)
        report = result['report']
        self.assertEqual(report['execution']['stop_category'], 'release_request_refused')
        self.assertEqual(report['execution']['stop_detail']['reason'], 'invalid_release_plan')
        self.assertIs(report['execution']['stop_is_expected_platform_stop'], True)
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP, result['stdout'][-2000:])
        self._assert_consistent(result)
        self.assertIn('code_boot: exit=0 (expected platform stop: '
                      'release_request_refused/invalid_release_plan refused before any commit; '
                      'the game is NOT finished)', result['stdout'])
        self.assertEqual([value for key, value in report['claims'].items() if key != 'note'],
                         [False] * 5)
        self.assertEqual(report['exit_semantics']['0'],
                         'expected platform stop (fail-closed boundary reached and recorded)')

    def test_invalid_release_trap_stays_a_tool_error(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), release_body(thumb_trap=True), RELEASE_CLI)
        report = result['report']
        self.assertEqual(report['execution']['stop_category'], 'release_request_refused')
        self.assertEqual(report['execution']['stop_detail']['reason'], 'invalid_release_trap')
        self.assertIs(report['execution']['stop_is_expected_platform_stop'], False)
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR, result['stdout'][-2000:])
        self._assert_consistent(result)
        self.assertIn('code_boot: exit=2 (tool error: release_request_refused)', result['stdout'])

    def test_release_request_failed_stays_a_tool_error(self):
        with tempfile.TemporaryDirectory() as td, \
                mock.patch.object(apt_release_3ds, 'prepare',
                                  side_effect=RuntimeError('injected prepare fault')):
            result = run_cli(Path(td), release_body(), RELEASE_CLI)
        report = result['report']
        self.assertEqual(report['execution']['stop_category'], 'release_request_refused')
        self.assertEqual(report['execution']['stop_detail']['reason'], 'release_request_failed')
        self.assertIs(report['execution']['stop_is_expected_platform_stop'], False)
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR, result['stdout'][-2000:])
        self._assert_consistent(result)


if __name__ == '__main__':
    unittest.main()
