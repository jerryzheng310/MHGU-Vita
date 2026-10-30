"""Authorized SM GetServiceHandle, single MOVE, peer lifecycle and native IPC."""
import copy
import struct
import unittest
from dataclasses import replace
from pathlib import Path
from typing import Any
from unittest import mock

from unicorn.unicorn import UcError

import code_boot
import cro
import handle_boot
import kernel_3ds as kernel
import service_handles_3ds as services
import srv_ipc
from test_code_boot import (
    REAL_EXHEADER_KERNEL_CAPS,
    REAL_SRV_CONNECT_WRAPPER,
    REAL_SRV_REGISTER_CLIENT,
    make_crs,
    make_exheader,
)
from test_srv_notification import connect

EXHEADER = Path(__file__).resolve().parents[2] / 'references/repacks/3ds_pack/decrypted/exheader.bin'


def make_kernel(policy='apt-a', capacity=256):
    k = kernel.Kernel3DS('minimal-srv-connect', process_state=kernel.ProcessState.from_exheader(EXHEADER.read_bytes()),
        thread_context='kernel-tls', srv_protocol='app-notifications', service_handles=policy, capacity=capacity)
    k.allocate_main_thread([])
    return k


def request(k, raw=b'APT:A\0cf', length=5, flags=0):
    assert k.thread_state is not None
    base = k.thread_state.slot_base + 0x80
    values = (int.from_bytes(raw[:4], 'little'), int.from_bytes(raw[4:], 'little'), length, flags)
    return srv_ipc.RequestSnapshot(base, 256, srv_ipc.IpcWord('header', 0, base, True, 0x50100),
        tuple(srv_ipc.IpcWord('normal', i, base + 4 + i * 4, True, value) for i, value in enumerate(values)))


def get(k, session, snap=None):
    answer = k.answer_send_sync_request(session, request(k) if snap is None else snap)
    assert answer.ok
    writes = []
    result = k.complete_get_service_handle(answer, lambda reply: writes.append(reply), 1, 1)
    return answer, result, writes


class ServiceModelTests(unittest.TestCase):
    def test_real_acl_slot9_prefix33_and_ignored_nonnull_tail_stored_termination(self):
        k = make_kernel()
        session = connect(k)
        service = k.srv_service()
        assert service is not None and service.notification_registry is not None
        record = service.notification_registry.records[16]
        semaphore = record.semaphore
        self.assertEqual((record.acl['prefix_count'], record.acl['registered_bytes']), (33, 264))
        for raw in (b'APT:A\0cf', b'APT:Axyz'):
            answer = k.answer_send_sync_request(session, request(k, raw))
            self.assertTrue(answer.ok)
            assert answer.service_authorization is not None
            self.assertEqual(answer.service_authorization['acl_slot'], 9)
            self.assertEqual(answer.service_authorization['acl_offset'], 0x298)
            self.assertEqual(answer.service_authorization['acl_raw_hex'], '4150543a41000000')
            self.assertFalse(answer.service_authorization['section0_shortcut'])
        self.assertIs(service.notification_registry.records[16], record)
        self.assertIs(record.semaphore, semaphore)
        self.assertEqual(record.semaphore.guest_refs, 0)
        self.assertTrue(services.names_equal(b'12345678', b'12345678', 8))
        self.assertFalse(services.names_equal(b'APT:AXYZ', b'APT:Axyz', 5))
        self.assertFalse(services.names_equal(b'APT:*\0\0\0', b'APT:Axyz', 5))
        for length in (0, 9, 6):
            self.assertFalse(k.answer_send_sync_request(session, request(k, length=length)).ok)
        for name, length, reason in ((b'APT:Sxxx', 5, 'service_acl_denied'), (b'APT:Uxxx', 5, 'service_acl_denied'),
                                    (b'APT:*xxx', 5, 'service_acl_denied'), (b'APT:xxxx', 4, 'service_acl_denied'),
                                    (b'fs:USER\0', 7, 'unsupported_service_backend'), (b'gsp::Gpu', 8, 'unsupported_service_backend')):
            answer = k.answer_send_sync_request(session, request(k, name, length))
            self.assertEqual(answer.reason, reason)
            self.assertFalse(answer.ok)

    def test_pair_move_once_capacity2_close_recycles_without_sender_alias_or_bypass(self):
        k = make_kernel()
        session = connect(k)
        assert k.handles is not None
        entry = k.service_registry['APT:A']
        self.assertEqual(set(k.named_ports), {'srv:'})
        bypass = k.dispatch(kernel.SVC_CONNECT_TO_PORT, 1, 1, {'port_name': 'APT:A'})
        assert bypass is not None
        self.assertIn('failclosed', bypass)
        pairs = [get(k, session) for _ in range(2)]
        a, b = pairs[0][1]['object'], pairs[1][1]['object']
        self.assertIsNot(a, b)
        self.assertIsNot(a.server_session, b.server_session)
        self.assertIs(a.server_session.client_session, a)
        self.assertEqual(entry.transport.active_sessions, 2)
        self.assertEqual(entry.transport.pending_sessions, [])
        backend = entry.transport.server_backend
        assert isinstance(backend, kernel.APTServerService)
        self.assertIs(backend.server_sessions[a.server_session.session_id], a.server_session)
        self.assertEqual(len(backend.handed_server_sessions), 2)
        self.assertEqual(len(set(backend.handed_server_sessions)), 2)
        for answer, result, writes in pairs:
            self.assertEqual(writes[0].wire_words, (0x50042, 0, 0x10, result['handle']))
            self.assertNotEqual(writes[0].wire_words[2], 0)  # NOT SharedHandles
            self.assertTrue(result['transfer']['source_consumed_exactly_once'])
            self.assertFalse(result['transfer']['sender_retains_client_reference'])
            self.assertIsNone(result['transfer']['numeric_sender_guest_handle'])
            repeated = k.complete_get_service_handle(answer, lambda reply: self.fail('duplicate MOVE'), 1, 1)
            self.assertFalse(repeated['ok'])
        full = k.answer_send_sync_request(session, request(k))
        self.assertEqual(full.reason, 'service_capacity_would_block')
        self.assertIsNone(full.decision)
        closed = k.dispatch(0x23, 1, 1, {'handle': a.handle})
        assert closed is not None
        self.assertEqual(closed['closed_kind'], 'ServiceClientSession')
        self.assertTrue(a.closed and a.server_session.closed)
        self.assertNotIn(a.server_session.session_id, backend.server_sessions)
        self.assertFalse(b.closed)
        self.assertEqual(entry.transport.active_sessions, 1)
        self.assertIs(k.service_registry['APT:A'], entry)
        self.assertTrue(get(k, session)[1]['ok'])
        move = services.OutgoingMove(b)
        move.consume(b.handle)
        with self.assertRaises(ValueError):
            move.consume(b.handle)

    def test_unbound_unregistered_ordinary_pid_foreign_closed_header_metadata_no_reply(self):
        k = make_kernel()
        session = connect(k, False)
        self.assertFalse(k.answer_send_sync_request(session, request(k)).ok)
        session.server_session.bind_pid(16)
        snap = request(k)
        bad_words = list(snap.normal_words)
        bad_words[1] = replace(bad_words[1], known=False, value=None)
        malformed = [replace(snap, header=replace(snap.header, known=False, value=None)),
                     replace(snap, header=replace(snap.header, value=0x50101)),
                     replace(snap, normal_words=tuple(bad_words)),
                     replace(snap, normal_words=snap.normal_words + (snap.normal_words[0],)),
                     replace(snap, translate_words=(snap.normal_words[0],)), request(k, flags=1)]
        assert k.handles is not None
        before = k.handles.as_record()
        for bad in malformed:
            self.assertFalse(k.answer_send_sync_request(session, bad).ok)
            self.assertEqual(k.handles.as_record(), before)
            self.assertEqual(k.service_registry['APT:A'].transport.active_sessions, 0)
        other = make_kernel()
        self.assertFalse(k.answer_send_sync_request(connect(other), snap).ok)
        self.assertFalse(k.answer_send_sync_request(None, snap).ok)
        arb = k.handles.allocate('AddressArbiter', 1, 1)
        self.assertFalse(k.answer_send_sync_request(arb, snap).ok)
        srv = k.srv_service()
        assert srv is not None and srv.notification_registry is not None and k.process_identity is not None
        record = srv.notification_registry.records.pop(16)
        self.assertEqual(k.answer_send_sync_request(session, snap).reason, 'unregistered_service_process')
        k.process_identity.pid = session.owner_pid = session.server_session.owner_pid = 1
        session.server_session.bind_pid(1)
        self.assertEqual(k.answer_send_sync_request(session, snap).reason, 'unregistered_service_process')
        self.assertEqual(srv.notification_registry.records, {})  # no section0 shortcut or lazy record
        srv.notification_registry.records[16] = record
        k.handles.close(session.handle)
        self.assertFalse(k.answer_send_sync_request(session, snap).ok)

    def test_namespace_writer_failure_cleanup_and_apt_peer_route_never_registers_srv(self):
        k = make_kernel(capacity=1)
        session = connect(k)
        self.assertEqual(k.answer_send_sync_request(session, request(k)).reason, 'service_handle_namespace_full')
        self.assertEqual(k.service_registry['APT:A'].transport.active_sessions, 0)
        k = make_kernel()
        session = connect(k)
        assert k.handles is not None
        before = k.handles.as_record()
        answer = k.answer_send_sync_request(session, request(k))
        def fail(_reply):
            raise RuntimeError('writer failure')
        with self.assertRaisesRegex(RuntimeError, 'writer failure'):
            k.complete_get_service_handle(answer, fail, 1, 1)
        self.assertEqual(k.handles.as_record(), before)
        entry = k.service_registry['APT:A']
        self.assertEqual(entry.transport.active_sessions, 0)
        self.assertEqual(entry.transport.pending_sessions, [])
        backend = entry.transport.server_backend
        assert isinstance(backend, kernel.APTServerService)
        self.assertEqual(backend.server_sessions, {})
        self.assertEqual(entry.moves, [])
        _, result, _ = get(k, session)
        apt = result['object']
        bindings = apt.server_session.pid_bindings
        # Deliberately lie in cached name: actual peer/backend identity must route APT.
        apt.port_name = 'srv:'
        response = k.answer_send_sync_request(apt, request(k))
        assert response.failclosed is not None
        self.assertEqual(response.failclosed['service_name'], 'APT:A')
        self.assertEqual(response.reason, 'apt_command_unimplemented')
        self.assertEqual(apt.server_session.pid_bindings, bindings)
        other = make_kernel()
        self.assertEqual(other.answer_send_sync_request(apt, request(other)).reason, 'foreign_apt_session')


def native_fixture(policy='apt-a', capacity=256, fault=None):
    body = bytearray(0x3000)
    main = [0xE59F0078, 0xE59F1078, 0xEB00003C, 0xEB00005B,
            0xE59F0070, 0xE59F1070, 0xE3A02005, 0xE3A03000, 0xEB0000B6, 0xEB0000F5, 0xEF00007F]
    for i, word in enumerate(main):
        struct.pack_into('<I', body, i * 4, word)
    struct.pack_into('<IIII', body, 0x80, 0x102010, 0x101000, 0x102020, 0x101010)
    body[0x100:0x100 + len(REAL_SRV_CONNECT_WRAPPER)] = REAL_SRV_CONNECT_WRAPPER
    register = REAL_SRV_REGISTER_CLIENT + struct.pack('<II', 0x10002, 0x102010)
    body[0x180:0x180 + len(register)] = register
    helper = [0xE92D4070, 0xE1A05000, 0xEE1D4F70, 0xE2844080,
              0xE59F00C8, 0xE5840000, 0xE5910000, 0xE5840004, 0xE5910004, 0xE5840008,
              0xE584200C, 0xE5843010, 0xE59F00AC, 0xE5900000, 0xEF000032,
              0xE2101102, 0x4A000002, 0xE594000C, 0xE5850000, 0xE5940004, 0xE8BD8070]
    for i, word in enumerate(helper):
        struct.pack_into('<I', body, 0x300 + i * 4, word)
    struct.pack_into('<II', body, 0x3E0, 0x50100, 0x102010)
    apt = [0xE92D4010, 0xEE1D4F70, 0xE2844080, 0xE59F006C, 0xE5840000,
           0xE3A00000, 0xE5840004, 0xE59F0060, 0xE5900000, 0xEF000032, 0xEF00007F]
    for i, word in enumerate(apt):
        struct.pack_into('<I', body, 0x400 + i * 4, word)
    struct.pack_into('<II', body, 0x480, 0x10040, 0x102020)
    body[0x1000:0x1005] = b'srv:\0'
    body[0x1010:0x1018] = b'APT:A\0cf'
    exh = bytearray(make_exheader(text=(0x100000, 1, 0x600), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    exh = bytes(exh)
    ps = kernel.ProcessState.from_exheader(exh)
    crs = make_crs([(0x100000, 0x600, 0), (0x101000, 0x40, 1), (0x102000, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(bytes(body), code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None, ps)
    k = kernel.Kernel3DS('minimal-srv-connect', process_state=ps, thread_context='kernel-tls',
                        srv_protocol='app-notifications', service_handles=policy, capacity=capacity)
    k.allocate_main_thread([])
    runner = code_boot.Runner(layout, bytes(body), 300, 64, 128, k)
    original = k.complete_get_service_handle
    patcher = None
    observed: dict = {}
    def complete(answer, write_reply, pc, count):
        nonlocal patcher
        assert runner.uc is not None and k.thread_state is not None
        uc = runner.uc
        address = k.thread_state.slot_base + 0x80
        observed['registers_before'] = handle_boot.registers(uc)
        observed['state_before'] = copy.deepcopy(k.thread_state.as_record())
        observed['buffer_before'] = bytes(uc.mem_read(address, 20))
        if fault == 'readonly':
            uc.mem_protect(k.thread_state.page_start, 0x1000, 1)
        original_write = uc.mem_write
        attempts = 0
        def write(where, data):
            nonlocal attempts
            if where != address or len(data) != 16:
                return original_write(where, data)
            attempts += 1
            if attempts == 1:
                if fault == 'silent':
                    return None
                original_write(where, data[:12])
                raise UcError(7)
            if fault == 'restore_fail':
                raise UcError(7)
            return original_write(where, data)
        if fault in ('copy_fail', 'restore_fail', 'silent'):
            patcher = mock.patch.object(uc, 'mem_write', side_effect=write)
            patcher.start()
        return original(answer, write_reply, pc, count)
    # Permission mutation must happen before boot preflight, not inside complete.
    import service_handles_boot
    original_answer = service_handles_boot.answer_get_service
    def answer_boot(r, uc, pc, raw, mode, size, rec, answer, session):
        if fault == 'readonly':
            assert k.thread_state is not None
            observed['registers_before'] = handle_boot.registers(uc)
            observed['state_before'] = copy.deepcopy(k.thread_state.as_record())
            uc.mem_protect(k.thread_state.page_start, 0x1000, 1)
        return original_answer(r, uc, pc, raw, mode, size, rec, answer, session)
    try:
        with mock.patch.object(k, 'complete_get_service_handle', side_effect=complete), mock.patch.object(service_handles_boot, 'answer_get_service', side_effect=answer_boot):
            result = runner.run()
    finally:
        if patcher is not None:
            patcher.stop()
    return k, runner, result, observed


class ServiceNativeTests(unittest.TestCase):
    def test_frozen_move_reply_native_reads_store_new_apt_route_and_history(self):
        k, runner, r, _ = native_fixture()
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(r['pc_at_stop'], 0x100424)
        self.assertEqual(r['stop_detail']['service_name'], 'APT:A')
        self.assertEqual(r['stop_detail']['known_command_label'], 'GetLockHandle')
        self.assertEqual(r['stop_detail']['implemented_commands'], [])
        self.assertFalse(r['stop_detail']['reply_sent'])
        call, = r['service_handles']['get_service_calls']
        handle = call['new_handle']
        self.assertEqual(call['reply']['wire_words'], ['0x50042', '0x0', '0x10', hex(handle)])
        self.assertTrue(call['all_native_reads_consumed'])
        self.assertTrue(call['all_native_stores_observed'])
        self.assertTrue(call['all_readbacks_match'])
        self.assertEqual(call['native_stores'][0]['matching_store']['pc'], 0x100348)
        self.assertEqual(int.from_bytes(runner.uc.mem_read(0x102020, 4), 'little'), handle)
        self.assertTrue(all(w['owner_thread_id'] == 1 for w in call['native_read_watches'] + call['store_watches']))
        self.assertTrue(all(call['conserved_state_checks'].values()))
        for name, value in call['registers_before'].items():
            if name not in ('r0', 'pc'):
                self.assertEqual(call['registers_after'][name], value)
        first = r['srv_connect']['first_completed_request']
        self.assertEqual(first['reply']['byte_length'], 8)
        self.assertTrue(first['client_pid_placeholder_still_unknown_after_reply'])
        self.assertIsNone(r['srv_connect']['client_pid_placeholder'])
        self.assertNotEqual(r['srv_connect']['command_buffer_at_run_end']['captured_hex'], call['reply']['payload_hex'])
        assert k.thread_state is not None
        self.assertEqual(list(k.thread_state.kernel_written[0x80:0x90]), [1] * 16)
        self.assertEqual(k.thread_state.kernel_written[0x90], 0)

    def test_defaultoff_fulltable_readonly_and_backend_restore_failure_no_partial_publish(self):
        cases: tuple[tuple[dict[str, Any], str], ...] = (({'policy': 'none'}, 'unsupported_command'), ({'capacity': 1}, 'service_handle_namespace_full'),
                             ({'fault': 'readonly'}, 'service_reply_not_writable_allocated_tls'),
                             ({'fault': 'copy_fail'}, 'service_reply_write_failed_rolled_back'),
                             ({'fault': 'restore_fail'}, 'service_reply_rollback_failed'),
                             ({'fault': 'silent'}, 'service_reply_write_failed_rolled_back'))
        for opts, reason in cases:
            k, runner, r, before = native_fixture(**opts)
            self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
            self.assertEqual(r['stop_detail']['reason'], reason)
            self.assertEqual(r['pc_at_stop'], 0x100338)
            assert k.handles is not None and k.thread_state is not None
            self.assertEqual(k.handles.created, 1)
            self.assertEqual(k.handles._next_handle, 2)
            self.assertEqual(bytes(runner.uc.mem_read(0x102020, 4)), bytes(4))
            if opts.get('policy'):
                continue
            entry = k.service_registry['APT:A']
            self.assertEqual(entry.transport.active_sessions, 0)
            self.assertEqual(entry.transport.pending_sessions, [])
            backend = entry.transport.server_backend
            assert isinstance(backend, kernel.APTServerService)
            self.assertEqual(backend.server_sessions, {})
            self.assertEqual(entry.moves, [])
            self.assertEqual(k.thread_state.kernel_written[0x88], 0)
            if before:
                self.assertEqual(handle_boot.registers(runner.uc), before['registers_before'])
                self.assertEqual(k.thread_state.as_record(), before['state_before'])
            if opts.get('fault') in ('copy_fail', 'restore_fail', 'silent'):
                diag = r['stop_detail']['ipc_request']['reply_write_failure']
                restored = opts['fault'] != 'restore_fail'
                self.assertEqual(diag['restoration_confirmed'], restored)
                self.assertEqual(diag['terminal_mismatch'], not restored)
                self.assertEqual(bytes(runner.uc.mem_read(k.thread_state.slot_base + 0x80, 20)) == before['buffer_before'], restored)


if __name__ == '__main__':
    unittest.main()
