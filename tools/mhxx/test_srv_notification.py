"""PM ACL metadata, typed shared semaphore transaction and original CPU consumers."""
import copy
import struct
import unittest
from pathlib import Path
from unittest import mock

from unicorn.unicorn import UcError

import code_boot
import cro
import handle_boot
import kernel_3ds as kernel
import notification_3ds as notification
import srv_ipc
from test_code_boot import (
    ARM,
    REAL_EXHEADER_KERNEL_CAPS,
    REAL_SRV_CONNECT_WRAPPER,
    REAL_SRV_IPC_HEADER,
    REAL_SRV_REGISTER_CLIENT,
    make_crs,
    make_exheader,
)

REAL_EXHEADER = Path(__file__).resolve().parents[2] / 'references/repacks/3ds_pack/decrypted/exheader.bin'


def exheader(acl=None):
    b = bytearray(make_exheader(text=(0x100000, 1, 0x400), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    if acl is None:
        acl = b'cfg:u\0\0\0' + bytes(33 * 8)
    b[0x250:0x360] = acl
    return bytes(b)


def make_kernel(capacity=0x100, protocol='app-notifications'):
    k = kernel.Kernel3DS('minimal-srv-connect', process_state=kernel.ProcessState.from_exheader(exheader()),
                         thread_context='kernel-tls', srv_protocol=protocol, capacity=capacity)
    k.allocate_main_thread([])
    return k


def snapshot(k, header=0x20000):
    assert k.thread_state is not None
    address = k.thread_state.slot_base + 0x80
    return srv_ipc.RequestSnapshot(address, 0x100, srv_ipc.IpcWord('header', 0, address, True, header))


def connect(k, bind=True):
    result = k.dispatch(kernel.SVC_CONNECT_TO_PORT, 1, 1, {'port_name': 'srv:'})
    assert result is not None and k.handles is not None
    session = k.handles.lookup(result['handle'])
    assert isinstance(session, kernel.ClientSession)
    if bind:
        assert k.process_identity is not None
        session.server_session.bind_pid(k.process_identity.pid)
    return session


def registry(k):
    service = k.srv_service()
    assert service is not None and service.notification_registry is not None
    return service.notification_registry


def complete(k, session):
    answer = k.answer_send_sync_request(session, snapshot(k))
    assert answer.ok
    written = []
    result = k.complete_enable_notification(answer, lambda p: written.append(p), 2, 2)
    return result, written


class LaunchAclTests(unittest.TestCase):
    def test_actual_acl_offset33_prefix264_and_raw_names_preserved(self):
        raw = REAL_EXHEADER.read_bytes()[0x250:0x360]
        acl = notification.parse_acl(raw, notification.LAUNCH_POLICY)
        self.assertEqual((acl['prefix_count'], acl['registered_bytes'], acl['zero_sentinel_slot']), (33, 264, 33))
        self.assertEqual(acl['names'][:4], ['$hioFIO', '$hostio0', '$hostio1', 'cfg:u'])
        self.assertEqual(acl['registered_raw_hex'], raw[:264].hex())
        self.assertIsNone(acl['firmware_version'])
        ps = kernel.ProcessState.from_exheader(REAL_EXHEADER.read_bytes())
        self.assertEqual(ps.service_acl_raw, raw)

    def test_sentinel_full8byte_name34_and_explicit_policy_no_defaults(self):
        raw = b'12345678' + bytes(8) + b'laterraw' + bytes(31 * 8)
        acl = notification.parse_acl(raw, notification.LAUNCH_POLICY)
        self.assertEqual(acl['names'], ['12345678'])
        self.assertEqual(acl['prefix_count'], 1)
        self.assertEqual(notification.parse_acl(b'12345678' * 34, notification.LAUNCH_POLICY)['registered_bytes'], 272)
        for missing, policy in ((None, notification.LAUNCH_POLICY), (bytes(256), notification.LAUNCH_POLICY), (bytes(272), None), (bytes(272), 'guess-from-kv')):
            with self.subTest(policy=policy), self.assertRaises(ValueError):
                notification.parse_acl(missing, policy)
        r = notification.ProcessRegistry(notification.LAUNCH_POLICY)
        r.register_launch(16, bytes(272))
        before = copy.deepcopy(r.as_record())
        with self.assertRaises(ValueError):
            r.register_launch(16, bytes(272))
        self.assertEqual(r.as_record(), before)

    def test_launch_registration_precedes_thread_and_cmd1_is_not_pm_registration(self):
        k = make_kernel()
        r = registry(k)
        record = r.records[16]
        self.assertFalse(record.notification_enabled)
        self.assertEqual((record.semaphore.count, record.semaphore.maximum_count, record.queue, record.subscribed), (0, 16, (), ()))
        self.assertEqual((record.received_index, record.pending_index), (0, 0))
        self.assertTrue(record.semaphore.service_owned)
        assert r.launch_record is not None
        self.assertEqual(r.launch_record['notification_semaphore']['guest_refs'], 0)
        self.assertIn('before guest thread', r.as_record()['registration_phase'])
        self.assertEqual(k.srv_commands_implemented, [1, 2])
        service = k.srv_service()
        assert service is not None
        self.assertEqual(list(service.commands_implemented), k.srv_commands_implemented)
        old = make_kernel(protocol='register-client')
        old_service = old.srv_service()
        assert old_service is not None
        self.assertIsNone(old_service.notification_registry)


class SharedSemaphoreTests(unittest.TestCase):
    def test_repeat_copies_same_unsignalled_backing_close_keeps_owner_and_other_ref(self):
        k = make_kernel()
        session = connect(k)
        assert k.handles is not None and k.thread_state is not None
        ts = copy.deepcopy(k.thread_state.as_record())
        record = registry(k).records[16]
        results = [complete(k, session) for _ in range(2)]
        a, b = results[0][0], results[1][0]
        self.assertTrue(a['ok'] and b['ok'])
        self.assertNotEqual(a['handle'], b['handle'])
        self.assertIs(a['ref'].backing, b['ref'].backing)
        self.assertIs(a['ref'].backing, record.semaphore)
        self.assertEqual(results[0][1][0].wire_words, (0x20042, 0, 0, a['handle']))
        self.assertEqual(results[0][1][0].byte_length, 16)
        self.assertEqual(record.semaphore.count, 0)
        self.assertTrue(record.notification_enabled)
        launch = registry(k).launch_record
        assert launch is not None
        self.assertEqual(launch['notification_semaphore']['guest_refs'], 0)
        for handle, refs in ((a['handle'], 1), (b['handle'], 0)):
            result = k.dispatch(0x23, 1, 1, {'handle': handle})
            assert result is not None
            self.assertEqual(result['closed_kind'], 'SemaphoreRef')
            self.assertTrue(record.semaphore.service_owned)
            self.assertEqual(record.semaphore.guest_refs, refs)
            self.assertEqual(k.thread_state.as_record(), ts)
        self.assertFalse(record.semaphore.as_record()['signalled'])
        self.assertEqual(record.semaphore.as_record()['app_semaphore_object_charge'], 0)
        for svc in (0x15, 0x16, 0x24, 0x25, 0x27):
            self.assertIsNone(k.dispatch(svc, 1, 1, {'handle': a['handle']}))

    def test_unregistered_unbound_wrong_pid_handle_header_unknown_refuse_without_sideeffects(self):
        k = make_kernel()
        session = connect(k, False)
        self.assertFalse(k.answer_send_sync_request(session, snapshot(k)).ok)
        session.server_session.bound_pid = 17
        self.assertFalse(k.answer_send_sync_request(session, snapshot(k)).ok)
        session.server_session.bound_pid = 16
        assert k.handles is not None
        before = copy.deepcopy(k.handles.as_record())
        for header in (0x20001, 0x20040, 0x21000, 0x30000):
            self.assertFalse(k.answer_send_sync_request(session, snapshot(k, header)).ok)
        unknown = snapshot(k)
        unknown = srv_ipc.RequestSnapshot(unknown.command_buffer, 256, srv_ipc.IpcWord('header', 0, unknown.command_buffer, False, None))
        self.assertFalse(k.answer_send_sync_request(session, unknown).ok)
        self.assertFalse(k.answer_send_sync_request(None, snapshot(k)).ok)
        self.assertFalse(k.answer_send_sync_request(k.handles.allocate('AddressArbiter', 0, 0), snapshot(k)).ok)
        # Additional arbiter was deliberately allocated above, not by a failed IPC.
        self.assertEqual(k.handles.created, before['created'] + 1)
        self.assertFalse(registry(k).records[16].notification_enabled)
        saved = registry(k).records.pop(16)
        self.assertFalse(k.answer_send_sync_request(session, snapshot(k)).ok)
        registry(k).records[16] = saved
        self.assertEqual(saved.semaphore.guest_refs, 0)
        other = make_kernel()
        self.assertFalse(other.answer_send_sync_request(session, snapshot(other)).ok)

    def test_full_handle_and_writer_failure_rollback_no_enabled_or_reference_leak(self):
        for capacity in (1, 20):
            k = make_kernel(capacity)
            session = connect(k)
            assert k.handles is not None
            before = copy.deepcopy(k.handles.as_record())
            launch = copy.deepcopy(registry(k).as_record())
            ans = k.answer_send_sync_request(session, snapshot(k))
            self.assertTrue(ans.ok)
            if capacity == 1:
                result = k.complete_enable_notification(ans, lambda p: self.fail('must not write'), 1, 1)
                self.assertFalse(result['ok'])
            else:
                def failing_writer(_reply):
                    raise RuntimeError('simulated atomic writer failure')
                with self.assertRaisesRegex(RuntimeError, 'simulated'):
                    k.complete_enable_notification(ans, failing_writer, 1, 1)
            self.assertEqual(k.handles.as_record(), before)
            self.assertEqual(registry(k).as_record(), launch)


# Verbatim original EnableNotification helper12BD00..12BD38; last literal relocated.
HELPER = bytes.fromhex('70402de90050a0e1704f1dee0208a0e38000a4e51c009fe5000090e5320000ef'
                       '021110e20200004a0c0094e5000085e5040094e57080bde88410d400')


def native_fixture(protocol='app-notifications', protect=False, small_slot=False, capacity=256,
                   reply_fault: str | None = None, fault_state: dict | None = None,
                   enabled_before_fault=False):
    body = bytearray(0x3000)
    for off, word in ((0, 0xE59F0038), (4, 0xE59F1038), (8, 0xEB00003C),
                      (12, 0xEB00005B), (16, 0xEB00007A), (20, 0xEF00007F),
                      (0x40, 0x102010), (0x44, 0x101000)):
        struct.pack_into('<I', body, off, word)
    body[0x100:0x100 + len(REAL_SRV_CONNECT_WRAPPER)] = REAL_SRV_CONNECT_WRAPPER
    register = REAL_SRV_REGISTER_CLIENT + ARM(REAL_SRV_IPC_HEADER) + ARM(0x102010)
    body[0x180:0x180 + len(register)] = register
    # Original caller operations through12AC04, valid guest stack/prologue; literals/BL relocated.
    caller = bytes.fromhex('70402de934d04de20060a0e394409fe50d00a0e100608de50c5084e2410400eb'
                           '021100e2000051e300109da5001085a5')
    body[0x200:0x200 + len(caller)] = caller
    struct.pack_into('<I', body, 0x20C, 0xE59F406C)  # literal280
    struct.pack_into('<I', body, 0x21C, 0xEB000037)  # BL100300
    struct.pack_into('<I', body, 0x230, 0xEF00007F)
    struct.pack_into('<I', body, 0x280, 0x102040)
    body[0x300:0x300 + len(HELPER)] = HELPER
    struct.pack_into('<I', body, 0x338, 0x102010)
    body[0x1000:0x1005] = b'srv:\0'
    exh = exheader()
    ps = kernel.ProcessState.from_exheader(exh)
    crs = make_crs([(0x100000, 0x400, 0), (0x101000, 0x40, 1), (0x102000, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(bytes(body), code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None, ps)
    k = kernel.Kernel3DS('minimal-srv-connect', process_state=ps, thread_context='kernel-tls',
                        srv_protocol=protocol, capacity=capacity)
    k.allocate_main_thread([])
    runner = code_boot.Runner(layout, bytes(body), 400, 64, 128, k)
    if protect or small_slot:
        original = k.prepare_enable_notification
        def prepared(session, snapshot):
            answer = original(session, snapshot)
            if protect:
                assert k.thread_state is not None
                runner.uc.mem_protect(k.thread_state.page_start, 0x1000, 1)
            if small_slot:
                assert k.thread_state is not None
                k.thread_state.slot_size = 0x88
            return answer
        k.prepare_enable_notification = prepared
    if reply_fault is not None:
        original_prepare = k.prepare_enable_notification
        writer_patch = None
        attempts = 0

        def prepare_fault(session, snapshot):
            nonlocal writer_patch
            answer = original_prepare(session, snapshot)
            assert k.thread_state is not None and runner.uc is not None
            uc = runner.uc
            address = k.thread_state.slot_base + 0x80
            original_write = uc.mem_write
            original_write(address + 8, b'\xa5' * 8)  # opaque, still unknown to guest
            record = registry(k).records[16]
            record.notification_enabled = enabled_before_fault

            def faulty_write(write_address, payload):
                nonlocal attempts
                if write_address != address or len(payload) != 16:
                    return original_write(write_address, payload)
                attempts += 1
                if attempts == 1:
                    if fault_state is not None:
                        fault_state['buffer_before'] = bytes(uc.mem_read(address, 16))
                        fault_state['registers_before'] = handle_boot.registers(uc)
                        assert k.thread_state is not None
                        fault_state['thread_before'] = copy.deepcopy(k.thread_state.as_record())
                        fault_state['enabled_before'] = record.notification_enabled
                    if reply_fault == 'silently_drop':
                        return None
                    original_write(write_address, payload[:12])
                    raise UcError(7)
                if reply_fault == 'restore_fail':
                    raise UcError(7)
                return original_write(write_address, payload)

            writer_patch = mock.patch.object(uc, 'mem_write', side_effect=faulty_write)
            writer_patch.start()
            return answer

        k.prepare_enable_notification = prepare_fault
        try:
            result = runner.run()
        finally:
            if writer_patch is not None:
                writer_patch.stop()
        if fault_state is not None:
            fault_state['write_attempts'] = attempts
        return k, runner, result
    return k, runner, runner.run()


class NativeNotificationTests(unittest.TestCase):
    def test_original_reply_reads_and_two_stores_precise_known16_history_preserved(self):
        k, runner, r = native_fixture()
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['pc_at_stop'], 0x100230)
        call, = r['srv_notification']['calls']
        handle = call['notification']['new_guest_handle']
        self.assertTrue(call['all_native_reads_consumed'])
        self.assertTrue(call['all_stores_observed'])
        self.assertTrue(call['all_store_readbacks_match'])
        self.assertEqual([w['captures'][0]['pc'] for w in call['native_read_watches']], [0x100328, 0x100330])
        self.assertEqual([w['matching_store']['pc'] for w in call['native_stores']], [0x10032C, 0x10022C])
        self.assertEqual(int.from_bytes(runner.uc.mem_read(0x10204C, 4), 'little'), handle)
        first = r['srv_connect']['first_completed_request']
        self.assertTrue(first['client_pid_placeholder_still_unknown_after_reply'])
        self.assertEqual(first['reply']['byte_length'], 8)
        assert k.thread_state is not None
        base = k.thread_state.slot_base
        self.assertEqual(list(k.thread_state.kernel_written[0x80:0x90]), [1] * 16)
        self.assertEqual(k.thread_state.kernel_written[0x90], 0)
        self.assertTrue(k.thread_state.is_initialized(base + 0x88, 4))
        self.assertEqual(call['reply']['wire_words'], ['0x20042', '0x0', '0x0', hex(handle)])
        self.assertTrue(all(call['notification']['preserved_state_checks'].values()))
        srv = r['srv_connect']
        self.assertEqual(srv['implemented_commands'], [1, 2])
        self.assertIsNone(srv['client_pid_placeholder'])
        self.assertEqual(srv['command_buffer_at_run_end']['captured_bytes'], 16)
        self.assertIsNone(srv['command_buffer_at_run_end']['first_unknown_offset'])
        self.assertEqual(srv['command_buffer_at_run_end']['captured_hex'], call['reply']['payload_hex'])
        for reg, value in call['registers_before'].items():
            if reg not in ('r0', 'pc'):
                self.assertEqual(call['registers_after'][reg], value)
        self.assertEqual(r['watch_observation_policy']['active'], 0)

    def test_partial_write_restore_success_preserves_refs_flags_regs_and_masks(self):
        self._check_reply_write_failure('restore_success', 'notification_reply_write_failed_rolled_back', True)

    def test_partial_write_restore_failure_is_terminal_not_claimed_rolled_back(self):
        self._check_reply_write_failure('restore_fail', 'notification_reply_rollback_failed', False)

    def test_silently_dropped_reply_is_not_committed(self):
        self._check_reply_write_failure('silently_drop', 'notification_reply_write_failed_rolled_back', True)

    def _check_reply_write_failure(self, fault, reason, restored):
        for enabled in (False, True):
            with self.subTest(fault=fault, enabled_before=enabled):
                state: dict = {}
                k, runner, r = native_fixture(reply_fault=fault, fault_state=state, enabled_before_fault=enabled)
                self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
                self.assertEqual(r['stop_detail']['reason'], reason)
                self.assertEqual(r['pc_at_stop'], 0x10031C)
                self.assertEqual(handle_boot.registers(runner.uc), state['registers_before'])
                self.assertEqual(state['write_attempts'], 2)
                assert k.thread_state is not None and k.handles is not None
                self.assertEqual(k.thread_state.as_record(), state['thread_before'])
                record = registry(k).records[16]
                self.assertEqual(record.notification_enabled, enabled)
                self.assertTrue(record.semaphore.service_owned)
                self.assertEqual(record.semaphore.count, 0)
                self.assertEqual(record.semaphore.guest_refs, 0)
                self.assertEqual((k.handles.created, k.handles.closed, k.handles._next_handle), (1, 0, 2))
                self.assertEqual(list(k.handles.objects), [1])
                self.assertEqual(k.sync_requests_answered, 1)  # earlier cmd1 only
                self.assertEqual(r['srv_notification']['calls'], [])
                request = r['stop_detail']['ipc_request']
                self.assertFalse(request['reply_sent'])
                self.assertNotIn('transport_result', request)
                self.assertNotIn('reply', request)
                failure = request['reply_write_failure']
                self.assertTrue(failure['rollback_attempted'])
                self.assertEqual(failure['restoration_confirmed'], restored)
                self.assertEqual(failure['terminal_mismatch'], not restored)
                self.assertEqual(failure['rollback_status'], 'restored_confirmed' if restored else 'restored_unconfirmed')
                self.assertEqual(failure['guest_handle_translation_committed'], False)
                self.assertEqual(failure['registers_after'], state['registers_before'])
                self.assertEqual(failure['restore_error'] is None, restored)
                if fault == 'silently_drop':
                    self.assertEqual(failure['write_error'], 'notification_reply_readback_mismatch')
                self.assertEqual(failure['buffer_matches_opaque_before'], restored)
                self.assertEqual(failure['tls_provenance']['before'], failure['tls_provenance']['after'])
                actual = failure['actual_buffer']
                self.assertEqual(actual['known_mask'], [1] * 8 + [0] * 8)
                self.assertEqual(actual['known_byte_values'][8:], [None] * 8)
                self.assertEqual(actual['known_byte_values'][:8], list(bytes(runner.uc.mem_read(k.thread_state.slot_base + 0x80, 8))))
                buffer_after = bytes(runner.uc.mem_read(k.thread_state.slot_base + 0x80, 16))
                self.assertEqual(buffer_after == state['buffer_before'], restored)

    def test_old_profile_stops2_and_fulltable_permission_slot_fail_atomic(self):
        for options, reason in (({'protocol': 'register-client'}, 'unsupported_command'),
                                ({'capacity': 1}, 'notification_handle_capacity'),
                                ({'protect': True}, 'notification_reply_not_writable'),
                                ({'small_slot': True}, 'notification_reply_outside_allocated_tls')):
            k, runner, r = native_fixture(protocol=str(options.get('protocol', 'app-notifications')),
                capacity=int(options.get('capacity', 256)), protect=bool(options.get('protect', False)),
                small_slot=bool(options.get('small_slot', False)))
            self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
            self.assertEqual(r['stop_detail']['reason'], reason)
            if options.get('protocol'):
                continue
            record = registry(k).records[16]
            self.assertFalse(record.notification_enabled)
            self.assertEqual(record.semaphore.guest_refs, 0)
            assert k.thread_state is not None and k.handles is not None
            self.assertEqual(k.handles.created, 1)
            self.assertEqual(k.thread_state.kernel_written[0x88], 0)
            self.assertEqual(bytes(runner.uc.mem_read(k.thread_state.slot_base + 0x80, 4)), ARM(0x20000))


if __name__ == '__main__':
    unittest.main()
