"""Real-CLI zero-ready WaitN block: the two original acceptance contracts.

This module reuses the accepted generated-guest harness of
``test_wait_n_block_cli_positive`` (real ``code_boot.main``, real
Kernel3DS/ThreadManager/Unicorn Runner, generated guest bytes, test-only APT
mutex/SM fixture pre-seed) and checks the two contracts the earlier hand-built
srv/GetLock reconstruction could not: (1) the zero-ready plural block is reported
and the run exits cleanly; (2) main's own SVC14 staged R0=0 is NOT a child WaitN
completion -- the child's trap inputs, trap PC and out-index word stay untouched.

The abandoned prelude source is preserved in the evidence pre-edit copy with its
failure logs; it is no longer a skipped test in the source tree.
"""
from __future__ import annotations

import tempfile
import unittest
from pathlib import Path

import code_boot
from test_wait_n_block_cli_positive import MAIN_CALLER, MAIN_RESUME, TRAP_WN, run_cli

_EVENT_BACKING_TYPES = ('ApplicationEventBacking', 'ServiceEventBacking')


class WaitNBlockCliContractTests(unittest.TestCase):
    def test_real_cli_zero_ready_block_reports_plural_and_exits_cleanly(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td))
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report, trace = result['report'], result['trace']
        self.assertIsNotNone(report)
        self.assertIsNotNone(trace)
        block = report['wait_n_block']
        self.assertEqual(block['kind'], 'wait_n_block_zero_ready')
        record, = block['transactions']
        self.assertEqual([member['member_index'] for member in record['members']], [0, 1, 2])
        self.assertTrue(all(member['backing']['type'] in _EVENT_BACKING_TYPES
                            for member in record['members']))
        self.assertEqual(record['ready_main']['origin'], 'apt_mutex_release_transfer')
        self.assertTrue(record['ready_main']['restored_architecture_is_binding'])
        self.assertFalse(record['result_ready'] or record['svc_complete'])
        self.assertFalse(record['timer_scheduled'] or record['wake_implemented'])
        self.assertTrue(record['linearization']['binding_consumed_verified'])
        self.assertEqual(len(record['observers']), 1)
        self.assertTrue(record['observers'][0]['native_guest_executed_by_owner'])
        self.assertEqual(report['wait_n'], [])
        self.assertIn('wait-n block wait_n_block_zero_ready', result['stdout'])
        self.assertIn('plural=True', result['stdout'])
        self.assertIn('binding_consumed=True', result['stdout'])
        self.assertEqual(report['execution']['stop_category'], 'svc_unhandled')
        self.assertEqual(report['execution']['stop_detail']['svc_immediate'], 0x7F)
        self.assertEqual(report['execution']['stop_detail']['pc'], MAIN_CALLER + 4)
        self.assertEqual(report['threading']['current_thread_id'],
                         report['threading']['primary_thread_id'])
        self.assertTrue(result['trace_sha256'])

    def test_main_own_svc14_result_is_not_a_child_waitn_result(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td))
        report = result['report']
        self.assertIsNotNone(report)
        record, = report['wait_n_block']['transactions']
        self.assertEqual(record['child']['saved_r0'], 0xFFFFFFFF)
        self.assertEqual(record['child']['saved_pc'], TRAP_WN)
        self.assertFalse(record['child_out_index_written'])
        self.assertFalse(record['events_consumed'])
        self.assertFalse(record['pending_consumed'])
        self.assertTrue(all(not member['backing']['signaled'] for member in record['members']))
        self.assertEqual(record['ready_main']['restored_architecture']['gpr']['r0'], 0)
        self.assertEqual(record['ready_main']['restored_architecture']['gpr']['pc'], MAIN_RESUME)
        self.assertNotEqual(record['ready_main']['creation_archive_pc'], MAIN_RESUME)
        self.assertEqual(record['ready_main']['origin'], 'apt_mutex_release_transfer')
        self.assertEqual(report['execution']['stop_detail']['pc'], MAIN_CALLER + 4)


if __name__ == '__main__':
    unittest.main()
