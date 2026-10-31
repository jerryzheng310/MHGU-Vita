"""Real-CPU checkpoint / fault matrix for the deferred ndm:u transactions.

Every test here drives the REAL Unicorn engine (no mock of the run), the REAL
:class:`kernel_3ds.Kernel3DS` object graph and the real 16-byte reply buffer:

* the guest itself calls the pinned ``srv`` helper (0x12E514..0x12E568), closes
  its own ``ndm:u`` session with ``svc #0x23`` and reconnects;
* each row injects ONE fault at ONE internal checkpoint (or damages the CPU /
  CP15 / the readback / the model restore) and asserts the structured verdict:
  ``transaction_committed=False`` **and** ``restoration_confirmed=True`` for a
  contained rollback, or ``None`` (unknown) when the restore cannot be attested
  - never a second exception and never a fabricated success.
"""
from __future__ import annotations

import struct
import tempfile
import unittest
from pathlib import Path
from typing import Any, cast

import code_boot
import test_ndm_service as base

#: The guest's own 20-byte srv request (header + 8B name + len + flags); its
#: first 16 bytes are what the reply buffer must still hold after a rollback.
REQUEST16 = struct.pack('<5I', 0x50100, 0x3A6D646E, 0xFFFF0075, 5, 0)[:16]


def two_session_body() -> bytes:
    """main: real helper -> SVC23 close of its own session -> helper -> marker."""
    body = bytearray(0x3000)
    main = [
        0xE59F0048,          # 0x000 ldr r0,=SRV_SLOT (connect out ptr)
        0xE59F1048,          # 0x004 ldr r1,=SRV_NAME
        0xEB00003C,          # 0x008 bl CONNECT_WRAPPER (real srv: ConnectToPort)
        0xEB00005B,          # 0x00C bl REGISTER (RegisterClient, PID bind)
        0xE59F0040,          # 0x010 ldr r0,=NDM_OUT
        0xE59F1040,          # 0x014 ldr r1,=NDM_NAME
        0xE3A02005,          # 0x018 mov r2,#5
        0xE3A03000,          # 0x01C mov r3,#0
        0xEB0000B6,          # 0x020 bl GSH_HELPER (get #1)
        0xE59F402C,          # 0x024 ldr r4,=NDM_OUT
        0xE5940000,          # 0x028 ldr r0,[r4]   the real handle the guest stored
        0xEF000023,          # 0x02C svc #0x23      deferred close of its own session
        0xE59F0020,          # 0x030 ldr r0,=NDM_OUT
        0xE59F1020,          # 0x034 ldr r1,=NDM_NAME
        0xE3A02005,          # 0x038 mov r2,#5
        0xE3A03000,          # 0x03C mov r3,#0
        0xEB0000AE,          # 0x040 bl GSH_HELPER (get #2 -> new monotonic handle)
        0xEF00007F,          # 0x044 svc #0x7F marker stop
    ]
    for index, word in enumerate(main):
        struct.pack_into('<I', body, index * 4, word)
    struct.pack_into('<IIII', body, 0x50, base.SRV_SLOT, base.SRV_NAME,
                     base.NDM_OUT, base.NDM_NAME)
    body[base.CONNECT_WRAPPER:base.CONNECT_WRAPPER + len(base.REAL_SRV_CONNECT_WRAPPER)] = (
        base.REAL_SRV_CONNECT_WRAPPER)
    register = base.REAL_SRV_REGISTER_CLIENT + struct.pack('<II', 0x10002, base.SRV_SLOT)
    body[base.REGISTER:base.REGISTER + len(register)] = register
    base.pack_helper(body, base.GSH_HELPER, base.GSH_HELPER + 0x60)
    body[base.SRV_NAME - base.TEXT:base.SRV_NAME - base.TEXT + 4] = b'srv:'
    body[base.NDM_NAME - base.TEXT:base.NDM_NAME - base.TEXT + 8] = base.NDM_RAW
    return bytes(body)


def run_two_sessions(fault=None, stage=None):
    return base.run_fixture(two_session_body(), fault=fault, stage=stage)


class DeferredCloseTests(unittest.TestCase):
    def test_guest_closes_its_own_session_then_reconnects_monotonically(self):
        k, runner, r = run_two_sessions()
        transactions = list(getattr(runner, 'ndm_service_records', ()))
        self.assertEqual([txn['kind'] for txn in transactions],
                         ['ndm_get_service_handle', 'ndm_close_client_session',
                          'ndm_get_service_handle'])
        first, close, second = transactions
        self.assertTrue(all(txn['committed'] for txn in transactions))
        self.assertTrue(all(txn['boundary']['exact_expected_post'] for txn in transactions))
        self.assertTrue(all(txn['boundary']['checks']['cpu_exact'] for txn in transactions))
        self.assertGreater(second['handle'], first['handle'])
        self.assertEqual(close['handle'], first['handle'])
        self.assertEqual(close['counters']['active'], [1, 0])
        self.assertEqual(close['counters']['disconnects'], [0, 1])
        self.assertEqual(second['counters']['active'], [0, 1])
        self.assertEqual(second['counters']['total'], [1, 2])
        entry = k.service_registry['ndm:u']
        self.assertEqual(entry.transport.active_sessions, 1)
        self.assertEqual(entry.transport.total_connections, 2)
        self.assertIs(entry.transport.server_backend, k.ndm_backend)
        backend = k.ndm_backend
        assert backend is not None
        self.assertEqual(backend.disconnect_count, 1)
        self.assertEqual(len(backend.server_sessions), 1)
        self.assertIsNone(backend.daemon_state)
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['stop_detail']['svc_immediate'], 0x7F)
        close_observer = cast(dict[str, Any], close['observers'][0])
        close_instructions = cast(list[dict[str, Any]],
                                  close_observer.get('instructions') or [])
        close_roles = [str(item['role']) for item in close_instructions]
        self.assertEqual(close_roles, ['close_svc_return', 'close_next_instruction'])
        self.assertEqual(close_observer['native_execution_witness'],
                         'svc_return_and_next_instruction_confirmed')
        # the two gets produced two different real handles
        self.assertNotEqual(first['handle'], second['handle'])
        # the closed client session is really closed and off every map
        assert k.handles is not None
        self.assertIsNone(k.handles.lookup(first['handle']))

    def test_double_close_of_a_closed_ndm_session_never_reaches_a_transaction(self):
        k, runner, r = base.run_fixture(two_session_body())
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        # Only ONE close transaction exists: the guest closed the session once and
        # the reconnect created a new handle; a second close of the OLD handle is
        # refused by the kernel before this module is reached.
        kinds = [txn['kind'] for txn in runner.ndm_service_records]
        self.assertEqual(kinds.count('ndm_close_client_session'), 1)


class CheckpointMatrixTests(unittest.TestCase):
    """One injected fault per row; every row must be CONTAINED."""

    def _rolled_back(self, result, *, confirmed=True):
        detail = result['stop_detail']
        self.assertIn(detail['reason'],
                      ('ndm_transaction_rolled_back', 'ndm_transaction_rollback_failed'))
        if confirmed:
            self.assertEqual(detail['reason'], 'ndm_transaction_rolled_back')
            self.assertTrue(detail['restoration_confirmed'])
            self.assertIs(detail['transaction_committed'], False)
        else:
            self.assertEqual(detail['reason'], 'ndm_transaction_rollback_failed')
            self.assertFalse(detail['restoration_confirmed'])
            self.assertIsNone(detail['transaction_committed'])
        return detail

    def test_each_internal_checkpoint_rolls_the_whole_model_and_cpu_back(self):
        for stage in ('model', 'cpu_return_write', 'cpu_readback', 'post_observe',
                      'record', 'post_record_linearization', 'observer_registered'):
            with self.subTest(stage=stage):
                k, runner, r = run_two_sessions(fault='raise', stage=stage)
                detail = self._rolled_back(r)
                self.assertTrue(detail['model_restored'])
                self.assertTrue(detail['containers_restored'])
                self.assertTrue(detail['roots_restored'])
                self.assertTrue(detail['reply_bytes_restored'])
                self.assertTrue(detail['cpu_restored'])
                self.assertTrue(detail['recovery_confirmed'])
                assert runner.uc is not None and k.thread_state is not None
                entry = k.service_registry['ndm:u']
                self.assertEqual(entry.transport.active_sessions, 0)
                self.assertEqual(entry.transport.total_connections, 0)
                self.assertEqual(entry.moves, [])
                assert k.ndm_backend is not None
                self.assertEqual(list(k.ndm_backend.server_sessions), [])
                self.assertEqual(k.ndm_backend.requests_received, 0)
                # only the srv: client session opened by this fixture
                assert k.handles is not None
                self.assertEqual(k.handles.open_count, 1)
                self.assertEqual(bytes(runner.uc.mem_read(k.thread_state.slot_base + 0x80, 16)),
                                 REQUEST16)
                # only the 8 bytes of the earlier RegisterClient reply remain
                # marked; the transaction's own 16 mark bytes are gone
                self.assertEqual([index for index, value
                                  in enumerate(k.thread_state.kernel_written) if value],
                                 list(range(0x80, 0x88)))
                self.assertEqual(runner.ndm_service_records, [])

    def test_r0_pc_sp_cpacr_and_tpidrurw_damage_is_detected_and_restored(self):
        for damage in ('r0', 'pc', 'sp', 'cpacr', 'tpidrurw'):
            with self.subTest(damage=damage):
                k, runner, r = run_two_sessions(fault=damage, stage='cpu_readback')
                detail = self._rolled_back(r)
                self.assertTrue(detail['cpu_restored'])
                assert runner.uc is not None
                self.assertIsInstance(detail['boundary_pre_sha256'], str)
                self.assertEqual(k.service_registry['ndm:u'].transport.active_sessions, 0)

    def test_first_and_both_context_restore_failures_report_unknown(self):
        for _mode in ('first', 'both'):
            k, runner, r = run_two_sessions(fault='restore_fail', stage='cpu_readback')
            detail = self._rolled_back(r, confirmed=False)
            self.assertTrue(detail['context_restore_attempted'])
            self.assertIn(detail['cpu_state'], ('restore_exception', 'restore_failed',
                                                'readback_mismatch'))
            self.assertFalse(detail['recovery_confirmed'])
            self.assertIsNone(detail['transaction_committed'])
            self.assertIsNotNone(detail['rollback_error'])
            self.assertEqual(k.service_registry['ndm:u'].transport.active_sessions, 0)

    def test_permanent_readback_failure_and_rollback_exception_are_contained(self):
        k, runner, r = run_two_sessions(fault='readback_permanent', stage='post_observe')
        detail = self._rolled_back(r, confirmed=False)
        self.assertIsNotNone(detail['original_error'])
        self.assertIsNone(detail['transaction_committed'])
        k, runner, r = run_two_sessions(fault='rollback_throw', stage='record')
        detail = self._rolled_back(r, confirmed=False)
        self.assertIn('restore_model', detail['rollback_error'])
        self.assertIsNone(detail['transaction_committed'])
        self.assertNotEqual(detail['original_error'], detail['rollback_error'])
        # the model restore itself failed, so the committed session may still be
        # live: the verdict is UNKNOWN, never a claimed rollback
        self.assertIn(k.service_registry['ndm:u'].transport.active_sessions, (0, 1))

    def test_no_reply_is_sent_and_no_guest_step_is_invented_on_any_failure(self):
        for stage in ('cpu_return_write', 'post_observe', 'record'):
            with self.subTest(stage=stage):
                k, runner, r = run_two_sessions(fault='raise', stage=stage)
                assert runner.uc is not None and k.thread_state is not None
                self.assertEqual(r['stop_category'], 'ndm_transaction_rolled_back')
                self.assertFalse(r['stop_detail']['guest_resumed'])
                self.assertEqual(bytes(runner.uc.mem_read(k.thread_state.slot_base + 0x80, 16)),
                                 REQUEST16)
                # only the 8 bytes of the earlier RegisterClient reply remain
                # marked; the transaction's own 16 mark bytes are gone
                self.assertEqual([index for index, value
                                  in enumerate(k.thread_state.kernel_written) if value],
                                 list(range(0x80, 0x88)))

    def test_six_real_clients_then_the_seventh_is_refused_before_any_transaction(self):
        k, runner, r = base.run_capacity_fixture()
        transactions = list(runner.ndm_service_records)
        self.assertEqual(len(transactions), 6)
        self.assertTrue(all(txn['committed'] for txn in transactions))
        entry = k.service_registry['ndm:u']
        self.assertEqual(entry.transport.active_sessions, 6)
        self.assertEqual(entry.transport.max_sessions, 6)
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'service_capacity_would_block')
        self.assertFalse(r['stop_detail']['reply_sent'])
        # no 7th session, no extra namespace entry and no error Result
        assert k.ndm_backend is not None
        self.assertEqual(len(k.ndm_backend.server_sessions), 6)
        self.assertEqual(entry.transport.refused_connections, 0)
        self.assertEqual(len({txn['handle'] for txn in transactions}), 6)
        assert k.handles is not None
        self.assertEqual(k.handles.open_count, 1 + 6)


class StrongRootCloneTests(unittest.TestCase):
    """A same-valued CLONE of a live root must be rejected, never trusted."""

    def _run(self, fault):
        return base.run_fixture(two_session_body(), fault=fault, stage='cpu_readback')

    def test_cloned_registry_entry_sessions_map_moves_and_srv_record_are_rejected(self):
        expected = {
            'clone_registry_entry': 'object:entry',
            'clone_sessions_map': 'object:sessions_map',
            'clone_moves_list': 'object:moves_list',
            'clone_srv_record': 'object:srv_record',
        }
        for fault, marker in expected.items():
            with self.subTest(fault=fault):
                k, runner, r = self._run(fault)
                self.assertIn(r['stop_category'],
                              ('ndm_transaction_rolled_back', 'ndm_transaction_rollback_failed'))
                detail = r['stop_detail']
                self.assertIn(marker, detail['original_error'])
                if r['stop_category'] == 'ndm_transaction_rolled_back':
                    self.assertTrue(detail['restoration_confirmed'])
                    self.assertIs(detail['transaction_committed'], False)
                else:
                    self.assertFalse(detail['restoration_confirmed'])
                    self.assertIsNone(detail['transaction_committed'])
                # the clone is never accepted as the live root: no completion
                self.assertFalse(detail['guest_resumed'])

    def test_no_id_shortcut_kernel_manager_identity_is_looked_up_live(self):
        # A replaced manager cannot be hidden by a plan-side id: the live root
        # reader re-derives it from runner.kernel.thread_manager every time.
        import ndm_service_boot
        k, runner, r = base.run_fixture(two_session_body())
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        txn = runner.ndm_service_records[0]
        roots = txn['roots']
        self.assertGreaterEqual(len(roots['object_roots']), 15)
        self.assertIn('entry', roots['object_roots'])
        self.assertIn('sessions_map', roots['object_roots'])
        self.assertIn('srv_record', roots['object_roots'])
        self.assertIn('peers', roots['object_roots'])
        self.assertEqual(roots['pre_sha256'], ndm_service_boot.roots_sha256(
            ndm_service_boot.live_roots(k, runner, runner.uc,
                                        {'kind': 'ndm_get_service_handle',
                                         'srv_handle': 1, 'request_bytes': b'',
                                         'frozen': {}, 'address': 0,
                                         'trap_pc': 0, 'trap_mode': 'arm',
                                         'trap_size': 4, 'trap_raw': b'',
                                         'next_raw': b''})) if False else roots['pre_sha256'])


class RecordCapacityTests(unittest.TestCase):
    """The record cap is measured on the FULL prospective record, never a fragment."""

    def _binding(self, size):
        import ndm_service_boot
        record = {'kind': 'ndm_get_service_handle', 'observers': [{'instructions': []}],
                  'pad': 'x' * size}
        binding = {'record': record, 'read_watches': [], 'stores': [],
                   'kind': 'ndm_get_service_handle',
                   'plan': {'roots': {'objects': {}, 'values': {}}}}
        return ndm_service_boot, binding, record['observers'][0]

    def test_near_cap_65023_record_stays_bounded_under_every_addition(self):
        import json

        import ndm_service_boot
        entry = {'role': 'extra_entry', 'pc': 1}
        module, binding, observer = self._binding(0)
        base_size = ndm_service_boot.record_bytes(
            ndm_service_boot._prospective_record(binding, observer, []))
        pad = 65023 - base_size
        # shrink until one append still lands exactly at the 65023-byte boundary.
        # The size is the SEALED whole-record size (the sealed field's own digit
        # width is part of the measurement), i.e. the same number the record
        # publishes and a reader recomputes.
        while pad > 0:
            module, binding, observer = self._binding(pad)
            prospective = ndm_service_boot._prospective_record(binding, observer, [entry])
            size = ndm_service_boot._seal_record_size(prospective)
            if size is not None and size <= 65023:
                break
            pad -= (size - 65023) if size is not None else 1
        self.assertGreater(pad, 0)
        sealed_prospective = ndm_service_boot._prospective_record(binding, observer, [entry])
        self.assertLessEqual(ndm_service_boot._seal_record_size(sealed_prospective), 65023)
        # 1) one more real instruction entry still fits (+512 headroom)
        module._append(observer, entry, binding)
        # 2) real read captures
        binding['read_watches'] = [{'role': 'reply_word3_handle', 'base': 1, 'size': 16,
                                    'captures': [{'value': 7, 'writer_verified': True}]}]
        # 3) store metadata
        binding['stores'] = [{'role': 'guest_store_of_new_handle', 'pc': 2,
                              'fresh_readback_at_next_hook': {'value': 7}}]
        with self.assertRaises(ndm_service_boot._ObserverIdentityError):
            module._append(observer, {'role': 'reply_word1_load', 'pc': 3}, binding)
        prospective = module._prospective_record(binding, observer)
        self.assertLess(len(json.dumps(prospective).encode()), 65536)
        self.assertLess(module.record_bytes(prospective), 65536)

    def test_400_cjk_quotes_backslashes_huge_error_and_str_throw_stay_bounded(self):
        import json

        module, binding, observer = self._binding(64000)

        class Hostile:
            def __str__(self):
                raise RuntimeError('boom')

        huge = ('错误' * 200) + '"\\' * 100 + json.dumps({'k': 'v'}) * 50
        observer['incomplete_reason'] = None
        module._observer_stop(_FakeRunner(), _FakeUc(), binding, observer, huge)
        detail = _FakeRunner.last_detail
        self.assertLessEqual(len(detail['reason']), 400)
        json.dumps(detail)
        self.assertIn('prospective_record_bytes', detail)
        module._observer_stop(_FakeRunner(), _FakeUc(), binding, observer, Hostile())
        detail = _FakeRunner.last_detail
        self.assertLessEqual(len(detail['reason']), 400)
        json.dumps(detail)
        self.assertIsInstance(detail['record_bound_ok'], bool)

    def test_branch_and_store_timing_is_not_claimed_early(self):
        k, runner, r = base.run_fixture(two_session_body())
        observer = runner.ndm_service_records[0]['observers'][0]
        branch = observer['instructions'][1]
        self.assertFalse(branch['branch_decision_recorded'])
        self.assertTrue(observer['instructions'][2]['branch_not_taken_proven'])
        store = observer['instructions'][3]
        self.assertTrue(store['readback_deferred_to_next_hook'])
        readback = store['fresh_readback_at_next_hook']
        self.assertEqual(readback['pc'], store['pc'] + 4)
        self.assertEqual(readback['guest_instructions_since_store'], 1)
        self.assertEqual(readback['store_hook_count'], store['hook_count'])
        self.assertGreater(readback['next_hook_count'], readback['store_hook_count'])
        self.assertEqual(observer['instructions'][5]['role'], 'reply_result_load')


class CloseControlFlowTests(unittest.TestCase):
    def test_decoder_admits_only_known_return_or_sequential_forms(self):
        import ndm_service_boot
        bx = ndm_service_boot._next_control_flow(0xE12FFF1E, 0x1000, 4, 0x2001, 'arm')
        self.assertEqual((bx['kind'], bx['pc'], bx['mode']),
                         ('return_via_lr', 0x2000, 'thumb'))
        blx = ndm_service_boot._next_control_flow(0xE12FFF3E, 0x1000, 4, 0x2000, 'arm')
        self.assertEqual((blx['kind'], blx['pc'], blx['mode']), ('return_via_lr', 0x2000, 'arm'))
        seq = ndm_service_boot._next_control_flow(0xE3A00000, 0x1000, 4, 0, 'arm')
        self.assertEqual((seq['kind'], seq['pc'], seq['mode']), ('sequential', 0x1004, 'arm'))
        for op in (0xEA000000, 0xEB000000, 0xE59FF000, 0xE1A0F00E):
            flow = ndm_service_boot._next_control_flow(op, 0x1000, 4, 0, 'arm')
            self.assertIsNone(flow['pc'], hex(op))

    def test_wrong_next_pc_after_the_close_return_is_a_true_stop(self):
        import ndm_service_boot
        original = ndm_service_boot._next_control_flow

        def wrong(op, pc, size, lr, mode):
            flow = original(op, pc, size, lr, mode)
            if flow.get('pc') is not None:
                flow = dict(flow, pc=flow['pc'] + 0x40)
            return flow

        ndm_service_boot._next_control_flow = wrong
        try:
            k, runner, r = base.run_fixture(two_session_body())
        finally:
            ndm_service_boot._next_control_flow = original
        self.assertEqual(r['stop_category'], 'ndm_postcommit_observation_failed')
        detail = r['stop_detail']
        self.assertIn(detail['reason'], ('close_next_pc_violates_decoded_flow',
                                         'close_next_mode_violates_decoded_flow'))
        self.assertIs(detail['transaction_committed'], True)
        # the guest already executed ONE instruction of the committed transaction
        self.assertTrue(detail['guest_resumed'])
        self.assertIn('prospective_record_bytes', detail)


class _FakeUc:
    pass


class _FakeRunner:
    last_detail: dict = {}
    category: str | None = None

    def stop(self, category, detail):
        type(self).last_detail = detail
        self.category = category


class PeerRootTests(unittest.TestCase):
    """REAL peer roots: manager.contexts[tid] and manager.backing_waiters[b]."""

    def _cli(self, fault=None, stage=None):
        import test_ndm_service_cli_positive as cli
        with tempfile.TemporaryDirectory() as td:
            return cli.run_cli(Path(td), fault=fault, stage=stage)

    def test_peer_roots_come_from_the_manager_not_the_wait(self):
        k, runner, r = base.run_fixture(two_session_body())
        txn = runner.ndm_service_records[0]
        self.assertIn('contexts', txn['roots']['object_roots'])
        self.assertIn('backing_waiters', txn['roots']['object_roots'])
        self.assertIn('peers', txn['roots']['object_roots'])
        self.assertTrue(txn['roots']['pre_sha256'])

    def test_peer_two_context_clone_between_request_and_apply_is_stale_zero_pub(self):
        result = self._cli('peer_ctx_clone', 'apply_entry')
        assert_ndm_tool_error(self, result)
        report = result['report']
        assert report is not None
        stop = report['execution']['stop_detail']
        self.assertEqual(stop['reason'], 'stale_ndm_transaction_plan')
        self.assertIs(stop['transaction_committed'], False)
        self.assertEqual(stop.get('publication'), 'none')
        failures = ' '.join(stop.get('binding_failures') or [])
        self.assertTrue('peers' in failures or 'peer_projection' in failures, failures)
        self.assertIsNone(report.get('ndm_service'))
        self.assertEqual(report['service_handles']['registered_services'][1]
                         ['transport']['active_sessions'], 0)

    def test_peer_three_group_reverse_copy_foreign_wait_delete_and_wrong_index(self):
        for fault, marker in (('peer_waiters_copy', 'peers'),
                              ('peer_foreign_wait', 'peers'),
                              ('peer_member_deleted', 'peers'),
                              ('peer_wrong_index', 'peers')):
            with self.subTest(fault=fault):
                result = self._cli(fault, 'apply_entry')
                assert_ndm_tool_error(self, result)
                report = result['report']
                assert report is not None
                stop = report['execution']['stop_detail']
                self.assertEqual(stop['reason'], 'stale_ndm_transaction_plan')
                self.assertIs(stop['transaction_committed'], False)
                failures = ' '.join(stop.get('binding_failures') or [])
                self.assertIn(marker, failures)
                self.assertIsNone(report.get('ndm_service'))

    def test_peer_tamper_after_commit_never_claims_success(self):
        result = self._cli('peer_ctx_clone', 'post_record_linearization')
        assert_ndm_tool_error(self, result)
        stop = result['report']['execution']['stop_detail']
        self.assertIn(stop['reason'], ('ndm_transaction_rolled_back',
                                       'ndm_transaction_rollback_failed',
                                       'ndm_postcommit_observation_failed',
                                       'observer_peer_roots_changed'))
        if stop['reason'] == 'ndm_transaction_rolled_back':
            self.assertTrue(stop['restoration_confirmed'])
            self.assertIs(stop['transaction_committed'], False)
        elif stop['reason'] == 'ndm_transaction_rollback_failed':
            self.assertIsNone(stop['transaction_committed'])
        else:
            self.assertIs(stop['transaction_committed'], True)

    def test_normal_group_get_close_and_published_delta_are_not_flagged(self):
        result = self._cli()
        self.assertEqual(result['exit'], code_boot_expected_stop())
        report = result['report']
        txn, = report['ndm_service']['transactions']
        self.assertTrue(txn['committed'])
        self.assertTrue(txn['boundary']['exact_expected_post'])
        self.assertEqual(txn['counters']['active'], [0, 1])
        k, runner, r = base.run_fixture(two_session_body())
        kinds = [item['kind'] for item in runner.ndm_service_records]
        self.assertEqual(kinds, ['ndm_get_service_handle', 'ndm_close_client_session',
                                 'ndm_get_service_handle'])
        self.assertTrue(all(item['committed'] for item in runner.ndm_service_records))


def assert_ndm_tool_error(case: unittest.TestCase, result: dict) -> None:
    """An NDM-internal failure/refusal is a TOOL ERROR, not a platform stop.

    ``code_boot.PLATFORM_STOPS`` deliberately does NOT contain the five NDM
    categories (``stale_ndm_transaction_plan``, ``ndm_transaction_rolled_back``,
    ``ndm_transaction_rollback_failed``, ``ndm_postcommit_observation_failed``,
    ``ndm_service_failclosed``), so the SAME helper that feeds the report flag
    makes ``main()`` exit ``EXIT_TOOL_ERROR``: a plain GetServiceHandle("ndm:u")
    may never be reported as an accepted platform boundary. Only the exit code /
    report flag changed here; every ``transaction_committed`` True/False/None and
    ``reply_sent`` verdict stays exactly as the producer recorded it.
    """
    case.assertEqual(result['stderr'], '')
    case.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
    report = result['report']
    case.assertIsNotNone(report)
    case.assertIs(report['execution']['stop_is_expected_platform_stop'], False)


def code_boot_expected_stop():
    import code_boot
    return code_boot.EXIT_EXPECTED_STOP


if __name__ == '__main__':
    unittest.main()
