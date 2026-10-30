"""APT service startup lock: COPY lifecycle, exact24B failure atomicity, real CPU outputs."""
import copy
import struct
import unittest
from dataclasses import replace
from typing import Any
from unittest import mock

from unicorn.unicorn import UcError

import apt_lock_3ds as locks
import apt_lock_boot
import code_boot
import cro
import kernel_3ds as kernel
import resource_3ds
import srv_ipc
from test_code_boot import (
    REAL_EXHEADER_KERNEL_CAPS,
    REAL_SRV_CONNECT_WRAPPER,
    REAL_SRV_REGISTER_CLIENT,
    make_crs,
    make_exheader,
)
from test_mutex_3ds import create
from test_service_handles import EXHEADER, get
from test_srv_notification import connect


def make_kernel(policy='get-lock-attr0', capacity=256):
    k = kernel.Kernel3DS('minimal-srv-connect', process_state=kernel.ProcessState.from_exheader(EXHEADER.read_bytes()),
        thread_context='kernel-tls', srv_protocol='app-notifications', service_handles='apt-a', apt_lock=policy,
        sync_objects='mutex-create-unlocked', resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'), capacity=capacity)
    k.allocate_main_thread([])
    return k


def backend(k):
    b = k.service_registry['APT:A'].transport.server_backend
    assert isinstance(b, kernel.APTServerService)
    return b


def lock_backing(k):
    backing = backend(k).lock
    assert backing is not None
    return backing


def request(k, attrs=0):
    assert k.thread_state is not None
    address = k.thread_state.slot_base + 0x80
    return srv_ipc.RequestSnapshot(address, 256, srv_ipc.IpcWord('header', 0, address, True, 0x10040),
                                  (srv_ipc.IpcWord('normal', 0, address + 4, True, attrs),))


def apt_session(k):
    return get(k, connect(k))[1]['object']


def acquire_ref(k, session):
    answer = k.answer_send_sync_request(session, request(k))
    assert answer.ok
    writes = []
    result = locks.complete(k, answer, lambda reply: writes.append(reply), 1, 1)
    assert result['ok']
    return answer, result, writes


class LockModelTests(unittest.TestCase):
    def test_startup_same_backing_copy0_distinct_aliases_and_close_keep_service(self):
        k = make_kernel()
        b = backend(k)
        backing = b.lock
        assert backing is not None and k.handles is not None
        self.assertEqual(backing.guest_refs, 0)
        assert b.lock_startup_snapshot is not None
        self.assertEqual(b.lock_startup_snapshot['guest_refs'], 0)
        session = apt_session(k)
        # APT deliberately never binds srv RegisterClient PID.
        self.assertEqual(session.server_session.bound_pid, 0xFFFFFFFF)
        results = [acquire_ref(k, session) for _ in range(2)]
        refs = [k.handles.lookup(r[1]['handle']) for r in results]
        for ref in refs:
            assert isinstance(ref, locks.ServiceMutexRef)
            self.assertIs(ref.backing, backing)
        self.assertIsNot(refs[0], refs[1])
        self.assertEqual(backing.guest_refs, 2)
        for answer, result, writes in results:
            self.assertEqual(writes[0].wire_words, (0x100C2, 0, 0, 0, 0, result['handle']))
            self.assertEqual(writes[0].as_record()['normal_params_words'], 3)
            self.assertEqual(result['copy']['descriptor'], 0)
            self.assertTrue(result['copy']['source_ownership_retained'])
            self.assertTrue(result['copy']['same_startup_backing'])
            self.assertFalse(result['copy']['acquire_performed'])
            self.assertFalse(locks.complete(k, answer, lambda reply: self.fail('repeat transaction'), 1, 1)['ok'])
        closed = k.dispatch(0x23, 1, 1, {'handle': session.handle})
        assert closed is not None
        self.assertEqual(closed['closed_kind'], 'ServiceClientSession')
        self.assertIs(b.lock, backing)
        for _, result, _ in results:
            closed = k.dispatch(0x23, 1, 1, {'handle': result['handle']})
            assert closed is not None
            self.assertEqual(closed['closed_kind'], 'ServiceMutexRef')
        self.assertEqual(backing.guest_refs, 0)
        self.assertFalse(backing.destroyed)
        self.assertIsNone(backing.holding_owner)
        self.assertEqual(backing.recursion, 0)
        self.assertEqual(k.service_registry['APT:A'].transport.active_sessions, 0)
        self.assertTrue(acquire_ref(k, apt_session(k))[1]['ok'])
        self.assertIs(b.lock, backing)

    def test_app_mutex_full_does_not_charge_service_copy_or_close(self):
        k = make_kernel()
        assert k.mutex_registry is not None
        for _ in range(32):
            self.assertEqual(create(k)['result'], 0)
        self.assertEqual(k.mutex_registry.as_record()['current'], 32)
        before = copy.deepcopy(k.mutex_registry.as_record())
        result = acquire_ref(k, apt_session(k))[1]
        self.assertEqual(k.mutex_registry.as_record(), before)
        self.assertEqual(lock_backing(k).as_record()['application_mutex_charge'], 0)
        closed = k.dispatch(0x23, 1, 1, {'handle': result['handle']})
        assert closed is not None
        self.assertEqual(closed['closed_kind'], 'ServiceMutexRef')
        self.assertEqual(k.mutex_registry.as_record(), before)
        self.assertEqual(k.mutex_closes, 0)

    def test_malformed_attributes_header_unknown_missing_wrong_span_no_alias(self):
        k = make_kernel()
        session = apt_session(k)
        snap = request(k)
        bad = [None, replace(snap, header=replace(snap.header, known=False, value=None)),
               replace(snap, header=replace(snap.header, value=0x10041)),
               replace(snap, normal_words=()), replace(snap, translate_words=snap.normal_words),
               replace(snap, normal_words=snap.normal_words * 2),
               replace(snap, normal_words=(replace(snap.normal_words[0], known=False, value=None),)),
               replace(snap, normal_words=(replace(snap.normal_words[0], address=snap.command_buffer + 8),)),
               replace(snap, span_limit=8), replace(snap, command_buffer=snap.command_buffer + 0x200)]
        bad += [request(k, attr) for attr in (1, 2, 3, 5, 0xFFFFFFFF, False)]
        assert k.handles is not None and k.thread_state is not None
        before = (copy.deepcopy(k.handles.as_record()), lock_backing(k).as_record(), k.thread_state.as_record())
        for item in bad:
            self.assertFalse(k.answer_send_sync_request(session, item).ok)
            self.assertEqual((k.handles.as_record(), lock_backing(k).as_record(), k.thread_state.as_record()), before)
        size = k.thread_state.slot_size
        k.thread_state.slot_size = 0x94
        self.assertEqual(k.answer_send_sync_request(session, snap).reason, 'invalid_apt_lock_reply_span')
        k.thread_state.slot_size = size

    def test_foreign_closed_srv_wrongkind_and_namespace_fail_closed(self):
        k = make_kernel()
        session = apt_session(k)
        assert k.handles is not None
        other = make_kernel()
        other_session = apt_session(other)
        for obj in (None, k.handles.allocate('AddressArbiter', 1, 1), connect(k), other_session):
            self.assertFalse(k.answer_send_sync_request(obj, request(k)).ok)
        for value in (0, 2**32, kernel.CUR_THREAD_HANDLE, kernel.CUR_PROCESS_HANDLE):
            old = k.handles._next_handle
            k.handles._next_handle = value
            self.assertEqual(k.answer_send_sync_request(session, request(k)).reason, 'apt_lock_namespace_full')
            k.handles._next_handle = old
        cap = k.handles.capacity
        k.handles.capacity = k.handles.open_count
        self.assertEqual(k.answer_send_sync_request(session, request(k)).reason, 'apt_lock_namespace_full')
        k.handles.capacity = cap
        k.handles.close(session.handle)
        self.assertFalse(k.answer_send_sync_request(session, request(k)).ok)
        k = make_kernel('none')
        self.assertIsNone(backend(k).lock)
        self.assertEqual(k.answer_send_sync_request(apt_session(k), request(k)).reason, 'apt_command_unimplemented')
        with self.assertRaises(ValueError):
            kernel.Kernel3DS('minimal-srv-connect', apt_lock='get-lock-attr0')

    def test_failed_second_copy_preserves_first_alias_startup_owner_and_namespace(self):
        k = make_kernel()
        session = apt_session(k)
        first = acquire_ref(k, session)[1]
        assert k.handles is not None
        before = copy.deepcopy(k.handles.as_record())
        backing = lock_backing(k)
        answer = k.answer_send_sync_request(session, request(k))
        def fail(_reply):
            raise RuntimeError('copyout failure')
        with self.assertRaisesRegex(RuntimeError, 'copyout failure'):
            locks.complete(k, answer, fail, 1, 1)
        self.assertEqual(k.handles.as_record(), before)
        self.assertEqual(backing.guest_refs, 1)
        ref = k.handles.lookup(first['handle'])
        assert isinstance(ref, locks.ServiceMutexRef)
        self.assertIs(ref.backing, backing)
        self.assertFalse(backing.destroyed)
        self.assertEqual(session.replies_sent, 1)


# Exact original wrapper and tiny helpers; only the synthetic global literal is relocated.
WRAPPER = bytes.fromhex('feb504460d4616461f46e3f14eed803001900020012203460090114601a8e3f147fd019845600a480068e3f152ed00280cdb01980521806830600198c068386001a8e3f149fd206001984068febd0000a403d400')
HELPERS = bytes.fromhex('700f1dee1eff2fe110b59206029c0904120d00682407240c214311439a06920e1143016010bdffff320000ef1eff2fe10068890040587047')


def native_fixture(policy='get-lock-attr0', capacity=256, fault=None):
    body = bytearray(0x1E6000)
    main = [0xE59F0078, 0xE59F1078, 0xEB00003C, 0xEB00005B,
            0xE59F0070, 0xE59F1070, 0xE3A02005, 0xE3A03000, 0xEB0000B6,
            0xE59F0070, 0xE3A01000, 0xE59F206C, 0xE59F306C, 0xE59FC06C, 0xE12FFF3C,
            0xE59F0068, 0xE5900000, 0xE3E02000, 0xE3E03000, 0xEF000024, 0xEF00007F]
    for i, word in enumerate(main):
        struct.pack_into('<I', body, i * 4, word)
    struct.pack_into('<IIII', body, 0x80, 0x2E5010, 0x2E4000, 0x2E5020, 0x2E4010)
    struct.pack_into('<IIIII', body, 0x9C, 0xFFFFFD0, 0xFFFFFD8, 0xFFFFFD4, 0x100469, 0xFFFFFD0)
    body[0x100:0x100 + len(REAL_SRV_CONNECT_WRAPPER)] = REAL_SRV_CONNECT_WRAPPER
    register = REAL_SRV_REGISTER_CLIENT + struct.pack('<II', 0x10002, 0x2E5010)
    body[0x180:0x180 + len(register)] = register
    helper = [0xE92D4070, 0xE1A05000, 0xEE1D4F70, 0xE2844080,
              0xE59F00C8, 0xE5840000, 0xE5910000, 0xE5840004, 0xE5910004, 0xE5840008,
              0xE584200C, 0xE5843010, 0xE59F00AC, 0xE5900000, 0xEF000032,
              0xE2101102, 0x4A000002, 0xE594000C, 0xE5850000, 0xE5940004, 0xE8BD8070]
    for i, word in enumerate(helper):
        struct.pack_into('<I', body, 0x300 + i * 4, word)
    struct.pack_into('<II', body, 0x3E0, 0x50100, 0x2E5010)
    body[0x468:0x468 + len(WRAPPER)] = WRAPPER
    struct.pack_into('<I', body, 0x4B8, 0x2E5020)
    body[0x1E3F10:0x1E3F10 + len(HELPERS)] = HELPERS
    body[0x1E4000:0x1E4005] = b'srv:\0'
    body[0x1E4010:0x1E4018] = b'APT:A\0cf'
    exh = bytearray(make_exheader(text=(0x100000, 0x1E4, 0x1E4000), rodata=(0x2E4000, 1, 0x40),
                                data=(0x2E5000, 1, 0x100), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    exh = bytes(exh)
    ps = kernel.ProcessState.from_exheader(exh)
    crs = make_crs([(0x100000, 0x1E4000, 0), (0x2E4000, 0x40, 1), (0x2E5000, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(bytes(body), code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None, ps)
    k = kernel.Kernel3DS('minimal-srv-connect', process_state=ps, thread_context='kernel-tls',
        srv_protocol='app-notifications', service_handles='apt-a', apt_lock=policy, capacity=capacity)
    k.allocate_main_thread([])
    runner = code_boot.Runner(layout, bytes(body), 300, 128, 128, k)
    original_answer = apt_lock_boot.answer_get_lock
    patcher = None
    before: dict = {}
    def wrapped(r, uc, pc, raw, mode, size, rec, answer, session):
        nonlocal patcher
        assert k.thread_state is not None and k.handles is not None
        address = k.thread_state.slot_base + 0x80
        before.update({'registers': apt_lock_boot.handle_boot.registers(uc), 'thread': copy.deepcopy(k.thread_state.as_record()),
                       'handles': copy.deepcopy(k.handles.as_record()), 'buffer': bytes(uc.mem_read(address, 24)),
                       'outputs': bytes(uc.mem_read(0xFFFFFD0, 12))})
        if fault == 'readonly':
            uc.mem_protect(k.thread_state.page_start, 0x1000, 1)
        original_write = uc.mem_write
        attempts = 0
        def write(where, data):
            nonlocal attempts
            if where != address or len(data) != 24:
                return original_write(where, data)
            attempts += 1
            if attempts == 1:
                if fault == 'silent_tail':
                    return original_write(where, data[:20])
                original_write(where, data)
                raise UcError(7)
            if fault == 'restore_fail':
                raise UcError(7)
            if fault == 'restore_short':
                return original_write(where, data[:16])
            return original_write(where, data)
        if fault in ('partial', 'silent_tail', 'restore_fail', 'restore_short'):
            patcher = mock.patch.object(uc, 'mem_write', side_effect=write)
            patcher.start()
        return original_answer(r, uc, pc, raw, mode, size, rec, answer, session)
    try:
        with mock.patch.object(apt_lock_boot, 'answer_get_lock', side_effect=wrapped):
            result = runner.run()
    finally:
        if patcher is not None:
            patcher.stop()
    return k, runner, result, before


class LockNativeTests(unittest.TestCase):
    def test_native_three_outputs_four_reads_interwork_and_unimplemented_wait(self):
        k, runner, r, _ = native_fixture()
        self.assertEqual(r['pc_at_stop'], 0x10004C)
        self.assertEqual(r['stop_detail']['svc_immediate'], 0x24)
        call, = r['apt_lock']['get_lock_calls']
        self.assertTrue(call['caller_witness']['verified'])
        self.assertEqual(call['bound_pid_after'], '0xffffffff')
        self.assertIn('thread_wait_failclosed', code_boot.PLATFORM_STOPS)
        self.assertTrue(call['all_native_reads_consumed'])
        self.assertTrue(call['all_native_stores_observed'])
        self.assertTrue(call['all_readbacks_match'])
        self.assertEqual([w['matching_store']['instruction_bytes'] for w in call['native_stores']], ['3060', '3860', '2060'])
        self.assertTrue(all(w['matching_store']['mode'] == 'thumb' and w['matching_store']['owner_thread_id'] == 1
                            for w in call['native_stores']))
        self.assertEqual([v['value'] for v in call['store_readbacks']], [0, 0, call['new_handle']])
        self.assertEqual(struct.unpack('<III', runner.uc.mem_read(0xFFFFFD0, 12)), (call['new_handle'], 0, 0))
        self.assertEqual(call['reply']['wire_words'], ['0x100c2', '0x0', '0x0', '0x0', '0x0', hex(call['new_handle'])])
        self.assertEqual(call['reply']['byte_length'], 24)
        for name, value in call['registers_before'].items():
            if name not in ('r0', 'pc'):
                self.assertEqual(call['registers_after'][name], value)
        self.assertEqual(call['transport_result'], call['reply']['service_result'])
        self.assertTrue(all(call['conserved_state_checks'].values()))
        assert k.thread_state is not None
        self.assertEqual(list(k.thread_state.kernel_written[0x80:0x98]), [1] * 24)
        self.assertEqual(k.thread_state.kernel_written[0x98], 0)
        self.assertEqual(lock_backing(k).guest_refs, 1)
        self.assertIsNone(lock_backing(k).holding_owner)
        sm = r['service_handles']['get_service_calls'][0]
        self.assertEqual(sm['reply']['byte_length'], 16)
        self.assertEqual(sm['reply']['wire_words'][2], '0x10')

    def test_defaultoff_keeps_old_apt_stop_no_lock(self):
        k, _, r, _ = native_fixture(policy='none')
        self.assertEqual(r['pc_at_stop'], 0x2E3F38)
        self.assertFalse(r['stop_detail']['reply_sent'])
        self.assertIsNone(backend(k).lock)
        self.assertIsNone(r['apt_lock'])

    def test_readonly_fullnamespace_and_full24_rollback_no_alias_or_mask_commit(self):
        cases: tuple[tuple[dict[str, Any], str], ...] = (({'capacity': 2}, 'apt_lock_namespace_full'),
            ({'fault': 'readonly'}, 'apt_lock_reply_not_writable_allocated_tls24'),
            ({'fault': 'partial'}, 'apt_lock_reply_write_failed_rolled_back'),
            ({'fault': 'silent_tail'}, 'apt_lock_reply_write_failed_rolled_back'),
            ({'fault': 'restore_fail'}, 'apt_lock_reply_rollback_failed'),
            ({'fault': 'restore_short'}, 'apt_lock_reply_rollback_failed'))
        for options, reason in cases:
            k, runner, r, before = native_fixture(**options)
            self.assertEqual(r['pc_at_stop'], 0x2E3F38)
            self.assertEqual(r['stop_detail']['reason'], reason)
            assert k.handles is not None and k.thread_state is not None
            self.assertEqual((k.handles.created, k.handles._next_handle), (2, 3))
            self.assertEqual(lock_backing(k).guest_refs, 0)
            self.assertFalse(lock_backing(k).destroyed)
            self.assertEqual(k.thread_state.kernel_written[0x90], 0)
            self.assertEqual(r['apt_lock']['get_lock_calls'], [])
            if not before:
                continue
            self.assertEqual(apt_lock_boot.handle_boot.registers(runner.uc), before['registers'])
            self.assertEqual(k.thread_state.as_record(), before['thread'])
            self.assertEqual(k.handles.as_record(), before['handles'])
            self.assertEqual(bytes(runner.uc.mem_read(0xFFFFFD0, 12)), before['outputs'])
            if options.get('fault') in ('partial', 'silent_tail', 'restore_fail', 'restore_short'):
                diagnostic = r['stop_detail']['ipc_request']['reply_write_failure']
                restored = options['fault'] in ('partial', 'silent_tail')
                self.assertEqual(diagnostic['restoration_confirmed'], restored)
                self.assertEqual(diagnostic['terminal_mismatch'], not restored)
                self.assertEqual(bytes(runner.uc.mem_read(k.thread_state.slot_base + 0x80, 24)) == before['buffer'], restored)
                self.assertEqual(diagnostic['actual_buffer']['known_mask'][20:24], [0] * 4)
                self.assertEqual(diagnostic['actual_buffer']['known_byte_values'][20:24], [None] * 4)


if __name__ == '__main__':
    unittest.main()
