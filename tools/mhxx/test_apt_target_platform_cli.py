"""Whole-CLI acceptance for the deferred APT:A GetTargetPlatform (0x101) subset.

The guest is generated (test bytes, NOT original MHXX code) and runs through the
REAL ``code_boot.main``: real argparse, real ``.code``/exheader/CrsC layout, real
``Kernel3DS``/``ThreadManager``/Unicorn runner and the real deferred transaction.

Disclosed test-only fixture: ``Runner.setup`` is wrapped so that ONE real
``APT:A`` client session is obtained through the kernel's own ``srv:`` connect +
GetServiceHandle model (``test_apt_lock.apt_session``) and its real handle value
is written into the guest's own literal word. Nothing else is fabricated: the
guest itself stores the 4-byte request, executes the SVC, reads reply word 2
(``ldrb``), stores it through its own out pointer, reads reply word 1 (``ldr``),
runs the sentinel store and stops on an independent ``svc #0x7F``.

Two cases are checked: the opt-in profile (two real queries, provider count
0 -> 1 -> 2, 12-byte reply, exit ``EXIT_EXPECTED_STOP``) and the default profile
(the accepted ``apt_command_unimplemented`` boundary, unchanged). A third case
runs the CLI's own dependency gate (missing ``--apt-init application-first`` ->
tool error exit 2).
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
from test_apt_lock import apt_session
from test_apt_screen_capture_cli_positive import BASE_FLAGS
from test_apt_screen_capture_runner import build_crs, build_exheader
from test_apt_target_platform_runner import LITERALS_HELPER, TEXT, build_body


def write_fixture(root: Path, session_handle: int = 0) -> None:
    (root / 'code').write_bytes(build_body(session_handle))
    (root / 'exheader').write_bytes(build_exheader())
    (root / 'crs').write_bytes(build_crs())


MINIMAL_FLAGS = [
    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
    '--thread-context', 'kernel-tls', '--fp-context', 'kernel-enabled-vfp',
    '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a',
    '--apt-lock', 'get-lock-attr0', '--threading', 'create-preempt-core0',
    '--apt-init', 'application-first', '--max-instructions', '6000',
]


def run_cli(root: Path, *, policy: str | None = 'old3ds-effective-target',
            drop_apt_init: bool = False, minimal: bool = False) -> dict:
    exh = build_exheader()
    (root / 'code').write_bytes(build_body(0))
    (root / 'exheader').write_bytes(exh)
    (root / 'crs').write_bytes(build_crs())
    flags = list(MINIMAL_FLAGS if minimal else BASE_FLAGS)
    if drop_apt_init:
        index = flags.index('--apt-init')
        del flags[index:index + 2]
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
    if policy is not None:
        args += ['--apt-target-platform', policy]
    captured: dict = {}

    class PreseedRunner(code_boot.Runner):
        """Disclosed fixture hook: one real APT:A ClientSession for the guest."""

        def setup(self):
            super().setup()
            kernel = self.kernel
            assert kernel is not None
            session = apt_session(kernel)
            self.apt_session = session
            self.uc.mem_write(TEXT + LITERALS_HELPER + 8 - TEXT,
                              struct.pack('<I', session.handle))
            captured['runner'] = self
            captured['session'] = session

    out, err = io.StringIO(), io.StringIO()
    with (mock.patch.object(code_boot, 'Runner', PreseedRunner),
          contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
        code = code_boot.main(args)
    report_path = root / 'out/report.json'
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': (json.loads(report_path.read_text())
                       if report_path.is_file() else None),
            'runner': captured.get('runner'),
            'session': captured.get('session')}


class GetTargetPlatformCliTests(unittest.TestCase):
    def test_the_real_cli_commits_two_get_target_platform_transactions(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td))
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        section = report['apt_target_platform']
        self.assertEqual(section['policy'], 'old3ds-effective-target')
        records = section['transactions']
        self.assertEqual(len(records), 2)
        self.assertEqual([entry['provider']['applied']['queries'] for entry in records],
                         [1, 2])
        self.assertEqual(section['provider']['queries'], 2)
        self.assertEqual(section['provider']['known'], True)
        for index, record in enumerate(records):
            self.assertEqual(record['reply']['readback_hex'],
                             '800001010000000000000000')
            self.assertEqual(record['reply']['byte_length'], 12)
            self.assertEqual(record['transport_result'], 0)
            self.assertEqual(record['service_result'], 0)
            self.assertEqual(record['effective_target'], 0)
            self.assertTrue(all(value is True for key, value in
                                record['boundary_checks'].items()
                                if key != 'stable_components'))
            native = record.get('native_consumption') or {}
            self.assertEqual(native['result_word_read_completed'], True, native)
            self.assertEqual(native['target_word_read_completed'], True)
            self.assertTrue(native['word1_and_word2_reads_are_distinct'])
            self.assertTrue(native['proves_word2_reached_guest_memory'])
            self.assertEqual(len(native['stores']), 1)
            self.assertEqual(native['stores'][0]['value'], 0)
            self.assertEqual(native['stores'][0]['state'], 'completed')
            self.assertEqual(record['operation_index'], index)
        # The sentinel store after the second query really executed.
        self.assertEqual(report['execution']['stop_category'], 'svc_unhandled')
        self.assertEqual(len(json.dumps(records[0]).encode()) < 65536, True)
        self.assertEqual(report['execution']['stop_is_expected_platform_stop'], True)

    def test_the_default_profile_keeps_the_published_boundary(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), policy=None)
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        self.assertEqual(report['execution']['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(report['execution']['stop_detail']['reason'],
                         'apt_command_unimplemented')
        self.assertIsNone(report['apt_target_platform'])
        self.assertFalse(report['execution']['stop_detail']['reply_sent'])

    def test_the_cli_gate_refuses_a_missing_prerequisite(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), drop_apt_init=True, minimal=True)
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertIn('--apt-target-platform', result['stderr'])
        self.assertIn('--apt-init application-first', result['stderr'])


if __name__ == '__main__':
    unittest.main()
