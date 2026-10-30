"""Typed ``ndm:u`` registration + REAL session lifecycle, fail-closed business RPC.

The tests drive the REAL :class:`kernel_3ds.Kernel3DS` object graph (and, in the
``NativeNdmTests`` class, the REAL Unicorn CPU executing a generated guest) --
no mocked ``GetServiceHandle`` success, no dummy handle and no fabricated
``Result 0``.  The only test-side inputs are the guest program bytes and the
service request bytes, which are the very bytes a guest would write.
"""
from __future__ import annotations

import struct
import unittest
from pathlib import Path

import code_boot
import cro
import kernel_3ds
import ndm_service_3ds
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
PROFILE = services.NDM_PROFILE
NDM_RAW = bytes.fromhex('6e646d3a7500ffff')  # actual 8B: 'ndm:u' + ignored 00ffff
APT_RAW = b'APT:A\0\0\0'


def make_kernel(policy: str = PROFILE, capacity: int = 256) -> kernel_3ds.Kernel3DS:
    k = kernel_3ds.Kernel3DS(
        'minimal-srv-connect',
        process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
        thread_context='kernel-tls', srv_protocol='app-notifications',
        service_handles=policy, capacity=capacity)
    k.allocate_main_thread([])
    return k


def request(k: kernel_3ds.Kernel3DS, raw: bytes = NDM_RAW, length: int = 5,
            flags: int = 0) -> srv_ipc.RequestSnapshot:
    assert k.thread_state is not None
    base = k.thread_state.slot_base + 0x80
    values = (int.from_bytes(raw[:4], 'little'), int.from_bytes(raw[4:], 'little'),
              length, flags)
    return srv_ipc.RequestSnapshot(
        base, 256, srv_ipc.IpcWord('header', 0, base, True, 0x50100),
        tuple(srv_ipc.IpcWord('normal', i, base + 4 + i * 4, True, value)
              for i, value in enumerate(values)))


def business(k: kernel_3ds.Kernel3DS, command_id: int = 1) -> srv_ipc.RequestSnapshot:
    """A well-formed NDM business request: header + one descriptor word."""
    assert k.thread_state is not None
    base = k.thread_state.slot_base + 0x80
    header = (command_id << 16) | 0x42            # 1 normal word, 2 translate words
    return srv_ipc.RequestSnapshot(
        base, 256, srv_ipc.IpcWord('header', 0, base, True, header),
        (srv_ipc.IpcWord('normal', 0, base + 4, True, 0x00010002),),
        (srv_ipc.IpcWord('translate', 0, base + 8, True, 0),
         srv_ipc.IpcWord('translate', 1, base + 12, True, 0)))


def get(k: kernel_3ds.Kernel3DS, session: kernel_3ds.ClientSession,
        snap: srv_ipc.RequestSnapshot | None = None):
    answer = k.answer_send_sync_request(session, request(k) if snap is None else snap)
    assert answer.ok
    writes: list = []
    result = k.complete_get_service_handle(answer, lambda reply: writes.append(reply), 1, 1)
    return answer, result, writes


def srv_session(k: kernel_3ds.Kernel3DS) -> kernel_3ds.ClientSession:
    return connect(k)


def ndm_entry(k: kernel_3ds.Kernel3DS) -> services.ServiceEntry:
    return k.service_registry[ndm_service_3ds.SERVICE_NAME]


def ndm_backend(k: kernel_3ds.Kernel3DS) -> kernel_3ds.NdmUserBackend:
    backend = ndm_entry(k).transport.server_backend
    assert isinstance(backend, kernel_3ds.NdmUserBackend)
    return backend


class RegistrationTests(unittest.TestCase):
    def test_superset_registers_one_shared_typed_ndm_backend_next_to_apt(self):
        k = make_kernel()
        self.assertEqual(set(k.service_registry), {'APT:A', ndm_service_3ds.SERVICE_NAME})
        entry = ndm_entry(k)
        self.assertEqual(entry.stored_name, b'ndm:u\0\0\0')
        self.assertEqual(entry.transport.max_sessions, 6)
        self.assertEqual(entry.transport.max_sessions_source, ndm_service_3ds.MAX_SESSIONS_SOURCE)
        backend = ndm_backend(k)
        self.assertIs(backend, k.ndm_backend)
        self.assertIs(entry.transport.server_backend, backend)
        self.assertIs(entry.server_port.backend, backend)
        # ONE instance, installed once, never rebuilt per client.
        record = entry.as_record()
        self.assertEqual(record['service_name'], 'ndm:u')
        self.assertEqual(record['stored_name_hex'], '6e646d3a75000000')
        backend_record = backend.as_record()
        self.assertEqual(backend_record['registration']['backend_instances'], 1)
        self.assertFalse(backend_record['registration']['guest_srv_register_service_call'])
        self.assertFalse(backend_record['registration']['hardware_availability_claimed'])
        self.assertEqual(backend_record['max_sessions'], 6)
        self.assertEqual(backend_record['commands_implemented'], [])
        self.assertEqual(backend_record['known_command_labels'], {})
        self.assertEqual(len(backend_record['source_documented_command_ids']), 0x17)
        self.assertFalse(backend_record['daemon_state']['initialized'])
        self.assertIsNone(backend_record['daemon_state']['fields'])
        # NOT a public named port: svcConnectToPort cannot reach ndm:u, so the SM
        # route (ACL + typed session) cannot be bypassed.
        self.assertEqual(set(k.named_ports), {'srv:'})
        bypass = k.dispatch(kernel_3ds.SVC_CONNECT_TO_PORT, 1, 1, {'port_name': 'ndm:u'})
        assert bypass is not None
        self.assertIn('failclosed', bypass)
        self.assertEqual(ndm_entry(k).transport.active_sessions, 0)
        # The accepted APT:A endpoint is byte-identical in its own record.
        apt = k.service_registry['APT:A']
        self.assertEqual(apt.descriptor, services.APT_DESCRIPTOR)
        self.assertEqual(apt.transport.max_sessions, 2)
        self.assertEqual(k.srv_commands_implemented, [1, 2, 5])

    def test_old_profiles_unchanged_none_and_apt_a_do_not_serve_ndm(self):
        for policy in ('none', 'apt-a'):
            k = make_kernel(policy)
            self.assertNotIn(ndm_service_3ds.SERVICE_NAME, k.service_registry)
            self.assertIsNone(k.ndm_backend)
            if policy == 'none':
                self.assertEqual(k.service_registry, {})
                self.assertNotIn(5, k.srv_commands_implemented)
                continue
            self.assertEqual(set(k.service_registry), {'APT:A'})
            session = srv_session(k)
            answer = k.answer_send_sync_request(session, request(k))
            self.assertFalse(answer.ok)
            self.assertEqual(answer.reason, 'unsupported_service_backend')
            failure = answer.failclosed
            assert failure is not None
            self.assertFalse(failure['reply_sent'])
            self.assertEqual(k.service_registry['APT:A'].transport.active_sessions, 0)


class GetServiceHandleTests(unittest.TestCase):
    def test_acl_slot7_ignored_tail_and_exact_move_of_a_real_new_session(self):
        k = make_kernel()
        session = srv_session(k)
        answer, result, writes = get(k, session)
        authorization = answer.service_authorization
        assert authorization is not None
        self.assertEqual(authorization['acl_slot'], 7)
        self.assertEqual(authorization['acl_offset'], 0x288)
        self.assertEqual(authorization['acl_raw_hex'], '6e646d3a75000000')
        self.assertFalse(authorization['section0_shortcut'])
        parsed = result['entry_before'] and answer.service_handle
        assert parsed is not None
        self.assertEqual(parsed.request['name_display'], 'ndm:u')
        self.assertEqual(parsed.request['name_length'], 5)
        self.assertEqual(parsed.request['flags'], 0)
        self.assertEqual(parsed.request['ignored_tail_hex'], '00ffff')
        self.assertEqual(parsed.request['raw_name_hex'], NDM_RAW.hex())
        self.assertEqual(writes[0].wire_words, (0x50042, 0, 0x10, result['handle']))
        self.assertTrue(result['transfer']['source_consumed_exactly_once'])
        self.assertFalse(result['transfer']['sender_retains_client_reference'])
        self.assertIsNone(result['transfer']['numeric_sender_guest_handle'])
        backend = ndm_backend(k)
        client = result['object']
        self.assertIsInstance(client, kernel_3ds.ClientSession)
        self.assertIs(client.port, ndm_entry(k).transport)
        self.assertIs(client.server_session.port, ndm_entry(k).transport)
        self.assertIs(client.server_session.port.server_backend, backend)
        self.assertIs(backend.server_sessions[client.server_session.session_id],
                      client.server_session)
        self.assertEqual(ndm_entry(k).transport.active_sessions, 1)
        self.assertEqual(ndm_entry(k).transport.total_connections, 1)
        self.assertEqual(backend.replies_sent, 0)      # an SM reply is not an NDM reply
        # The srv session that asked stays exactly as bound by RegisterClient.
        self.assertEqual(session.server_session.bound_pid, 16)
        self.assertEqual(session.replies_sent, 1)
        # No APT object/permission moved.
        self.assertEqual(k.service_registry['APT:A'].transport.active_sessions, 0)

    def test_malformed_flags_name_and_forged_registry_aliases_fail_closed(self):
        k = make_kernel()
        session = srv_session(k)
        before = k.handles.as_record() if k.handles is not None else {}
        negatives = [
            (request(k, flags=1), 'unsupported_get_service_flags'),
            (request(k, b'ndm:v\0\0\0'), 'service_acl_denied'),
            (request(k, b'ndm:u\0\0\0', 8), 'embedded_nul_in_service_name'),

            (request(k, b'ndm:v\0\xff\xff', 5), 'service_acl_denied'),
            (request(k, NDM_RAW, 4), 'service_acl_denied'),
            (request(k, NDM_RAW, 9), 'invalid_service_name_length'),
            (request(k, NDM_RAW, 0), 'invalid_service_name_length'),
        ]
        for snap, reason in negatives:
            answer = k.answer_send_sync_request(session, snap)
            self.assertFalse(answer.ok, reason)
            self.assertEqual(answer.reason, reason)
            failure = answer.failclosed
            assert failure is not None
            self.assertFalse(failure['reply_sent'])
            self.assertTrue(failure['no_error_reply_fabricated'])
            self.assertIsNone(answer.service_handle)
        self.assertEqual(k.handles.as_record() if k.handles is not None else {}, before)
        self.assertEqual(ndm_entry(k).transport.active_sessions, 0)
        self.assertEqual(ndm_entry(k).moves, [])
        # A forged registry alias/duplicate fails closed instead of being resolved.
        alias = services.ServiceEntry(ndm_entry(k).transport,
                                      {**ndm_entry(k).descriptor, 'service_name': 'ndm:u2'})
        k.service_registry['ndm:u2'] = alias
        self.assertEqual(k.answer_send_sync_request(session, request(k)).reason,
                         'ambiguous_service_registration')
        del k.service_registry['ndm:u2']
        # A backend whose name no longer matches the port fails closed too.
        ndm_entry(k).descriptor['service_name'] = 'ndm:u3'
        self.assertEqual(k.answer_send_sync_request(session, request(k)).reason,
                         'service_backend_name_mismatch')

    def test_six_real_sessions_seventh_would_block_close_reconnect_monotonic(self):
        k = make_kernel()
        session = srv_session(k)
        assert k.handles is not None
        handles = []
        for index in range(6):
            _, result, writes = get(k, session)
            self.assertEqual(ndm_entry(k).transport.active_sessions, index + 1)
            self.assertEqual(writes[0].wire_words[3], result['handle'])
            handles.append(result['handle'])
        self.assertEqual(handles, sorted(handles))
        self.assertEqual(len(set(handles)), 6)
        self.assertEqual(len(ndm_backend(k).server_sessions), 6)
        self.assertEqual(ndm_backend(k).session_high_water, 6)
        # The 7th flags0 request is refused fail-closed: no reply, no error Result.
        full = k.answer_send_sync_request(session, request(k))
        self.assertFalse(full.ok)
        self.assertEqual(full.reason, 'service_capacity_would_block')
        full_failure = full.failclosed
        assert full_failure is not None
        self.assertFalse(full_failure['reply_sent'])
        self.assertEqual(ndm_entry(k).transport.active_sessions, 6)
        self.assertEqual(ndm_entry(k).transport.refused_connections, 0)  # no connect attempted
        self.assertEqual(len(ndm_backend(k).server_sessions), 6)
        self.assertEqual(k.handles.open_count, 1 + 6)                    # srv + six clients
        # A real SVC 0x23 close of ONE client releases exactly one slot.
        victim = k.handles.lookup(handles[0])
        assert isinstance(victim, kernel_3ds.ClientSession)
        closed = k.dispatch(0x23, 1, 1, {'handle': handles[0]})
        assert closed is not None
        self.assertEqual(closed['closed_kind'], 'ServiceClientSession')
        self.assertTrue(victim.closed and victim.server_session.closed)
        self.assertNotIn(victim.server_session.session_id, ndm_backend(k).server_sessions)
        self.assertEqual(ndm_backend(k).disconnect_count, 1)
        self.assertEqual(ndm_entry(k).transport.active_sessions, 5)
        self.assertIs(ndm_entry(k).transport.server_backend, ndm_backend(k))
        # Double close is refused and cannot decrement the counter twice.
        again = k.dispatch(0x23, 1, 1, {'handle': handles[0]})
        assert again is not None
        again_failure = again['failclosed']
        self.assertFalse(again_failure['ok'])
        self.assertEqual(again_failure['reason'], 'unknown_or_closed_handle')
        self.assertEqual(ndm_entry(k).transport.active_sessions, 5)
        # A new connect on the same backend instance gets a NEW monotonic handle.
        _, result, _ = get(k, session)
        self.assertGreater(result['handle'], max(handles))
        self.assertEqual(ndm_entry(k).transport.active_sessions, 6)
        self.assertIs(ndm_entry(k).transport.server_backend, ndm_backend(k))
        self.assertEqual(ndm_entry(k).transport.total_connections, 7)
        # A foreign kernel's session can never close this kernel's NDM client.
        other = make_kernel()
        stranger = srv_session(other)
        _, foreign, _ = get(other, stranger)
        foreign_client = foreign['object']
        foreign_close = k.dispatch(0x23, 1, 1, {'handle': foreign_client.handle})
        assert foreign_close is not None
        foreign_failure = foreign_close['failclosed']
        self.assertFalse(foreign_failure['ok'])
        self.assertEqual(foreign_failure['reason'], 'unknown_or_closed_handle')
        self.assertEqual(other.service_registry['ndm:u'].transport.active_sessions, 1)

    def test_handle_namespace_failure_and_writer_failure_roll_back_everywhere(self):
        k = make_kernel(capacity=2)   # srv session + one NDM client fill the table
        session = srv_session(k)
        assert k.handles is not None
        _, first, _ = get(k, session)
        self.assertEqual(k.handles.open_count, 2)
        refused = k.answer_send_sync_request(session, request(k))
        self.assertFalse(refused.ok)
        self.assertEqual(refused.reason, 'service_handle_namespace_full')
        self.assertEqual(ndm_entry(k).transport.active_sessions, 1)
        # Closing the one client frees exactly one slot again (SVC 0x23).
        closed = k.dispatch(0x23, 1, 1, {'handle': first['handle']})
        assert closed is not None and closed['ok']
        self.assertEqual(k.handles.open_count, 1)
        self.assertEqual(ndm_entry(k).transport.active_sessions, 0)
        k = make_kernel()
        session = srv_session(k)
        assert k.handles is not None
        before = k.handles.as_record()
        answer = k.answer_send_sync_request(session, request(k))
        self.assertTrue(answer.ok)

        def fail(_reply):
            raise RuntimeError('writer failure')
        with self.assertRaisesRegex(RuntimeError, 'writer failure'):
            k.complete_get_service_handle(answer, fail, 1, 1)
        self.assertEqual(k.handles.as_record(), before)
        entry = ndm_entry(k)
        self.assertEqual(entry.transport.active_sessions, 0)
        self.assertEqual(entry.transport.pending_sessions, [])
        self.assertEqual(entry.moves, [])
        self.assertEqual(ndm_backend(k).server_sessions, {})
        self.assertEqual(ndm_backend(k).replies_sent, 0)
        # The rolled-back plan is NOT committed, so a retry is allowed and works.
        plan = answer.service_handle
        assert plan is not None
        self.assertFalse(plan.committed)
        _, result, _ = get(k, session)
        self.assertTrue(result['ok'])
        # A *committed* plan can never be committed twice (no duplicate MOVE).
        second = k.answer_send_sync_request(session, request(k))
        writes: list = []
        committed = k.complete_get_service_handle(second, writes.append, 1, 1)
        assert committed['ok']
        repeated = k.complete_get_service_handle(second, lambda reply: self.fail('duplicate MOVE'), 1, 1)
        self.assertFalse(repeated['ok'])
        self.assertEqual(repeated['reason'], 'invalid_service_transfer_transaction')
        self.assertEqual(len(writes), 1)


class NdmBusinessRpcTests(unittest.TestCase):
    def test_every_command_id_is_refused_without_reply_result_or_daemon_state(self):
        k = make_kernel()
        session = srv_session(k)
        _, acquired, _ = get(k, session)
        client = acquired['object']
        assert k.handles is not None
        handles_before = k.handles.as_record()
        for command_id in (0x0, 0x1, 0x2, 0x3, 0x4, 0x6, 0xD, 0xE, 0x17, 0xFF, 0xFFFF):
            answer = k.answer_send_sync_request(client, business(k, command_id))
            self.assertFalse(answer.ok)
            self.assertEqual(answer.reason, 'ndm_command_unimplemented')
            failure = answer.failclosed
            assert failure is not None
            self.assertFalse(failure['reply_sent'])
            self.assertTrue(failure['no_error_reply_fabricated'])
            self.assertEqual(failure['service_name'], 'ndm:u')
            self.assertEqual(failure['implemented_commands'], [])
            self.assertIsNone(failure['known_command_label'])
            self.assertTrue(failure['registered_peer_backend'])
            self.assertEqual(failure['service_identity']['service_name'], 'ndm:u')
            self.assertEqual(failure['service_identity']['implemented_commands'], [])
        backend = ndm_backend(k)
        self.assertEqual(backend.requests_received, 11)
        self.assertEqual(backend.refused_requests, 11)
        self.assertEqual(backend.replies_sent, 0)
        self.assertEqual(client.replies_sent, 0)
        self.assertEqual(client.requests_seen, 0)     # the runner counts reads, not the kernel
        # No daemon state, no counter completion, no handle/PC change.
        self.assertIsNone(backend.daemon_state)
        self.assertEqual(k.handles.as_record(), handles_before)
        self.assertEqual(ndm_entry(k).transport.active_sessions, 1)
        # An unreadable (None) request is refused the same way, never guessed.
        none_answer = k.answer_send_sync_request(client, None)
        self.assertEqual(none_answer.reason, 'ndm_command_unimplemented')
        none_failure = none_answer.failclosed
        assert none_failure is not None
        self.assertIsNone(none_failure['command_id'])
        # A foreign/closed session is refused by KIND before anything else.
        other = make_kernel()
        else_session = srv_session(other)
        _, foreign, _ = get(other, else_session)
        stranger = foreign['object']
        self.assertEqual(k.answer_send_sync_request(stranger, business(k)).reason,
                         'foreign_ndm_session')
        # another kernel's session is never counted on either backend
        self.assertEqual(ndm_backend(other).refused_requests, 0)
        self.assertEqual(ndm_backend(k).refused_requests, 12)

    def test_apt_endpoint_stays_refused_while_ndm_is_enabled(self):
        k = make_kernel()
        session = srv_session(k)
        _, apt_result, _ = get(k, session, request(k, APT_RAW, 5))
        apt_client = apt_result['object']
        self.assertEqual(apt_client.port_name, 'APT:A')
        answer = k.answer_send_sync_request(apt_client, business(k, 1))
        self.assertEqual(answer.reason, 'apt_command_unimplemented')
        apt_failure = answer.failclosed
        assert apt_failure is not None
        self.assertEqual(apt_failure['service_name'], 'APT:A')
        self.assertEqual(apt_failure['implemented_commands'], [])
        self.assertEqual(apt_failure['known_command_label'], 'GetLockHandle')
        self.assertEqual(ndm_backend(k).requests_received, 0)


# ---------------------------------------------------------------------------
# REAL CPU: the generated guest itself issues SVC 0x32 twice -- first the
# srv: GetServiceHandle that returns the NEW ndm:u session handle through a real
# MOVE reply, then a business request on that new handle.
# ---------------------------------------------------------------------------
TEXT, RODATA, DATA = 0x100000, 0x101000, 0x102000
SRV_SLOT, NDM_OUT, WORK = 0x102010, 0x102020, 0x102030
SRV_NAME, NDM_NAME = 0x101000, 0x101010
CONNECT_WRAPPER = 0x100
REGISTER = 0x180
GSH_HELPER = 0x300
NDM_HELPER = 0x500
STOP = 0x100040


HELPER_WORDS = [
    0xE92D41F0, 0xE1A05000, 0xE1A06002, 0xE1A07003, 0xEE1D4F70, 0xE59F0038,
    0xE2844080, 0xE2842004, 0xE5840000, 0xE1A00002, 0xEB00000C, 0xE59F0024,
    0xE1C460FC, 0xE5900000, 0xEF000032, 0xE2101102, 0x4A000002, 0xE594000C,
    0xE5850000, 0xE5940004, 0xE8BD81F0,
]
NAME_WRITER_WORDS = [0xE5912000, 0xE5913004, 0xE5802000, 0xE5803004, 0xE12FFF1E]


def pack_helper(body: bytearray, helper: int, writer: int) -> None:
    """Write the REAL relocated helper + its literals + the real name writer."""
    for index, word in enumerate(HELPER_WORDS):
        struct.pack_into('<I', body, helper + index * 4, word)
    struct.pack_into('<II', body, helper + 0x54, 0x50100, SRV_SLOT)
    for index, word in enumerate(NAME_WRITER_WORDS):
        struct.pack_into('<I', body, writer + index * 4, word)


def native_body() -> bytes:
    body = bytearray(0x3000)
    main = [
        0xE59F0078,          # 0x000 ldr r0,=WORK      (connect out = srv slot)
        0xE59F1078,          # 0x004 ldr r1,=SRV_NAME
        0xEB00003C,          # 0x008 bl CONNECT_WRAPPER
        0xEB00005B,          # 0x00C bl REGISTER (srv: RegisterClient, PID bind)
        0xE59F0070,          # 0x010 ldr r0,=NDM_OUT
        0xE59F1070,          # 0x014 ldr r1,=NDM_NAME
        0xE3A02005,          # 0x018 mov r2,#5     declared name length
        0xE3A03000,          # 0x01C mov r3,#0     flags 0 (blocking subset)
        0xEB0000B6,          # 0x020 bl GSH_HELPER (SVC32 cmd5 -> ndm:u MOVE)
        0xEB000135,          # 0x024 bl NDM_HELPER (SVC32 business request on the new handle)
        0xEF00007F,          # 0x028 svc #0x7F bounded stop (never reached)
    ]
    for index, word in enumerate(main):
        struct.pack_into('<I', body, index * 4, word)
    struct.pack_into('<IIII', body, 0x80, SRV_SLOT, SRV_NAME, NDM_OUT, NDM_NAME)
    body[CONNECT_WRAPPER:CONNECT_WRAPPER + len(REAL_SRV_CONNECT_WRAPPER)] = REAL_SRV_CONNECT_WRAPPER
    register = REAL_SRV_REGISTER_CLIENT + struct.pack('<II', 0x10002, SRV_SLOT)
    body[REGISTER:REGISTER + len(register)] = register
    # The REAL pinned helper (pc 0x12E514..0x12E568), relocated to 0x100300:
    # only the `bl` displacement and the +0x54/+0x58 literals are test-side.
    pack_helper(body, GSH_HELPER, GSH_HELPER + 0x60)
    ndm = [
        0xE92D4010,          # 0x500 push {r4,lr}
        0xEE1D4F70,          # 0x504 mrc p15,0,r4,c13,c0,3 own TLS base
        0xE2844080,          # 0x508 add r4,#0x80 command buffer
        0xE59F002C,          # 0x50C ldr r0,=0x00010042 (NDM cmd 1 candidate head)
        0xE5840000,          # 0x510 str r0,[r4]
        0xE59F0028,          # 0x514 ldr r0,=0x00010002 (one CurProcessId-style word)
        0xE5840004,          # 0x518 str r0,[r4]
        0xE3A01000,          # 0x51C mov r1,#0
        0xE5841008,          # 0x520 str r1,[r4,#8]
        0xE584100C,          # 0x524 str r1,[r4,#12]
        0xE59F0018,          # 0x528 ldr r0,=NDM_OUT
        0xE5900000,          # 0x52C ldr r0,[r0]  the REAL handle the MOVE returned
        0xEF000032,          # 0x530 svc #0x32 business request (fail-closed stop)
        0xE8BD8010,          # 0x534 pop {r4,pc} (never reached)
        0x00000000, 0x00000000,   # padding
        0x00010042,          # 0x540 literal header
        0x00010002,          # 0x544 literal descriptor word
        NDM_OUT,             # 0x548 literal out slot
    ]
    for index, word in enumerate(ndm):
        struct.pack_into('<I', body, NDM_HELPER + index * 4, word)
    body[SRV_NAME - TEXT:SRV_NAME - TEXT + 4] = b'srv:'
    body[NDM_NAME - TEXT:NDM_NAME - TEXT + 8] = NDM_RAW
    return bytes(body)


def _apply_clone_fault(runner, fault: str) -> None:
    """Replace ONE live root with a same-valued CLONE (identity must be checked)."""
    import copy as copy_module

    kernel = runner.kernel
    assert kernel is not None
    if fault == 'clone_registry_entry':
        entry = kernel.service_registry['ndm:u']
        kernel.service_registry['ndm:u'] = copy_module.copy(entry)
    elif fault == 'clone_sessions_map':
        backend = kernel.ndm_backend
        assert backend is not None
        backend.server_sessions = dict(backend.server_sessions)
    elif fault == 'clone_moves_list':
        entry = kernel.service_registry['ndm:u']
        entry.moves = list(entry.moves)
    elif fault == 'clone_srv_record':
        service = kernel.srv_service()
        assert service is not None and service.notification_registry is not None
        assert kernel.process_identity is not None
        pid = kernel.process_identity.pid
        record = service.notification_registry.records[pid]
        service.notification_registry.records[pid] = copy_module.copy(record)


def run_fixture(body: bytes, *, fault: str | None = None, stage: str | None = None,
                policy: str = PROFILE, capacity: int = 256,
                max_instructions: int = 400):
    """Real CPU + real kernel fixture with ONE optional injected fault.

    ``fault='raise'`` raises inside the requested internal checkpoint;
    ``fault in ('r0','pc','sp','cpacr','tpidrurw')`` silently damages the live
    CPU/CP15 at that checkpoint; ``fault='restore_fail'`` makes
    ``uc.context_restore`` raise; ``fault='readback_permanent'`` makes the
    architecture readback raise from that point on; ``fault='rollback_throw'``
    makes the model restore raise.
    """
    from unittest import mock

    import ndm_service_boot
    from unicorn.unicorn import UcError

    exh = bytearray(make_exheader(text=(TEXT, 1, 0x600), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    exh = bytes(exh)
    ps = kernel_3ds.ProcessState.from_exheader(exh)
    crs = make_crs([(TEXT, 0x600, 0), (RODATA, 0x40, 1), (DATA, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(bytes(body), code_boot.parse_exheader(exh),
                                    crs_obj(cro.parse_cro('/fixture.crs', crs)), None, ps)
    k = kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=ps,
                             thread_context='kernel-tls', srv_protocol='app-notifications',
                             service_handles=policy, capacity=capacity)
    k.allocate_main_thread([])
    runner = code_boot.Runner(layout, bytes(body), max_instructions, 64, 128, k)
    arming = {'on': False, 'raised': False}
    patchers = []

    def checkpoint(name):
        if stage is not None and name == stage:
            if fault in ('raise', 'restore_fail', 'readback_permanent', 'rollback_throw'):
                if fault == 'readback_permanent':
                    arming['on'] = True
                if fault == 'restore_fail':
                    # damage CP15 so that only a real context restore could fix it
                    runner.uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xDEAD0000)
                raise RuntimeError('injected checkpoint failure: ' + name)
            from unicorn import arm_const as _arm
            if fault == 'r0':
                runner.uc.reg_write(_arm.UC_ARM_REG_R0, 7)
            elif fault == 'pc':
                runner.uc.reg_write(15, 0x1234)
            elif fault == 'sp':
                runner.uc.reg_write(13, runner.uc.reg_read(13) + 4)
            elif fault == 'cpacr':
                runner.uc.cpr_write(15, 0, 1, 0, 2, 0, False, 0xC0000000)
            elif fault == 'tpidrurw':
                runner.uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xDEAD0000)
            elif fault is not None and fault.startswith('clone_'):
                _apply_clone_fault(runner, fault)

    patchers.append(mock.patch.object(ndm_service_boot, '_checkpoint', side_effect=checkpoint))
    original_snapshot = ndm_service_boot.architecture_snapshot

    def snapshot(uc):
        if arming['on']:
            raise RuntimeError('injected permanent architecture readback failure')
        return original_snapshot(uc)

    patchers.append(mock.patch.object(ndm_service_boot, 'architecture_snapshot',
                                      side_effect=snapshot))
    if fault == 'restore_fail':
        import unicorn.unicorn as uc_module
        patchers.append(mock.patch.object(uc_module.Uc, 'context_restore',
                                          side_effect=UcError(7)))
    if fault == 'rollback_throw':
        patchers.append(mock.patch.object(ndm_service_boot, '_restore_model',
                                          side_effect=RuntimeError('injected rollback failure')))
    for patcher in patchers:
        patcher.start()
    try:
        result = runner.run()
    finally:
        for patcher in patchers:
            patcher.stop()
    return k, runner, result


def crs_obj(value):
    return value


def run_capacity_fixture():
    """Six real guest gets fill ndm:u; the 7th is refused without a transaction."""
    body = bytearray(0x3000)
    main = [
        0xE59F0048,          # 0x000 ldr r0,=SRV_SLOT (connect out ptr)
        0xE59F1048,          # 0x004 ldr r1,=SRV_NAME
        0xEB00003C,          # 0x008 bl CONNECT_WRAPPER (real srv: ConnectToPort)
        0xEB00005B,          # 0x00C bl REGISTER (real srv: RegisterClient, PID bind)
        0xE59F4040,          # 0x010 ldr r4,=NDM_OUT
        0xE59F5040,          # 0x014 ldr r5,=NDM_NAME
        0xE3A06006,          # 0x018 mov r6,#6 (six real clients)
        0xE1A00004,          # 0x01C loop: mov r0,r4
        0xE1A01005,          # 0x020 mov r1,r5
        0xE3A02005,          # 0x024 mov r2,#5
        0xE3A03000,          # 0x028 mov r3,#0
        0xEB0000B3,          # 0x02C bl GSH_HELPER (deferred get)
        0xE2566001,          # 0x030 subs r6,r6,#1
        0x1AFFFFF8,          # 0x034 bne 0x01C
        0xE1A00004,          # 0x038 mov r0,r4
        0xE1A01005,          # 0x03C mov r1,r5
        0xE3A02005,          # 0x040 mov r2,#5
        0xE3A03000,          # 0x044 mov r3,#0
        0xEB0000AC,          # 0x048 bl GSH_HELPER (7th: must refuse, no transaction)
        0xEF00007F,          # 0x04C marker (never reached)
    ]
    for index, word in enumerate(main):
        struct.pack_into('<I', body, index * 4, word)
    struct.pack_into('<IIII', body, 0x50, SRV_SLOT, SRV_NAME, NDM_OUT, NDM_NAME)
    body[CONNECT_WRAPPER:CONNECT_WRAPPER + len(REAL_SRV_CONNECT_WRAPPER)] = REAL_SRV_CONNECT_WRAPPER
    register = REAL_SRV_REGISTER_CLIENT + struct.pack('<II', 0x10002, SRV_SLOT)
    body[REGISTER:REGISTER + len(register)] = register
    pack_helper(body, GSH_HELPER, GSH_HELPER + 0x60)
    body[SRV_NAME - TEXT:SRV_NAME - TEXT + 4] = b'srv:'
    body[NDM_NAME - TEXT:NDM_NAME - TEXT + 8] = NDM_RAW
    return run_fixture(bytes(body))


def native_run(policy: str = PROFILE, command_shift: int = 0):
    body = native_body()
    if command_shift:
        shifted = bytearray(body)
        struct.pack_into('<I', shifted, NDM_HELPER + 0x40, 0x00010042 + (command_shift << 16))
        body = bytes(shifted)
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x600), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    exh = bytes(exh)
    ps = kernel_3ds.ProcessState.from_exheader(exh)
    crs = make_crs([(TEXT, 0x600, 0), (RODATA, 0x40, 1), (DATA, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(bytes(body), code_boot.parse_exheader(exh),
                                    cro.parse_cro('/fixture.crs', crs), None, ps)
    k = kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=ps,
                            thread_context='kernel-tls', srv_protocol='app-notifications',
                            service_handles=policy, capacity=256)
    k.allocate_main_thread([])
    runner = code_boot.Runner(layout, bytes(body), 400, 64, 128, k)
    result = runner.run()
    return k, runner, result


class NativeNdmTests(unittest.TestCase):
    def test_guest_move_store_readback_then_business_ipc_stops_without_reply(self):
        k, runner, r = native_run()
        assert runner.uc is not None and k.handles is not None and k.thread_state is not None
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(r['pc_at_stop'], TEXT + NDM_HELPER + 0x30)
        detail = r['stop_detail']
        self.assertEqual(detail['service_name'], 'ndm:u')
        self.assertEqual(detail['reason'], 'ndm_command_unimplemented')
        self.assertFalse(detail['reply_sent'])
        self.assertEqual(detail['ipc_request']['service_failure']['service_name'], 'ndm:u')
        self.assertEqual(detail['ipc_request']['service_failure']['implemented_commands'], [])
        # The srv GetServiceHandle really ran as ONE deferred stopped-engine
        # transaction: real MOVE reply, exact post boundary, native witnesses.
        report_ndm = r.get('ndm_service') or {}
        txn, = report_ndm['transactions']
        handle = txn['handle']
        self.assertEqual(txn['kind'], 'ndm_get_service_handle')
        self.assertTrue(txn['boundary']['exact_expected_post'])
        self.assertTrue(txn['boundary']['checks']['post_is_expected'])
        self.assertTrue(txn['boundary']['checks']['cpu_exact'])
        self.assertEqual(txn['reply']['wire_words'],
                         ['0x50042', '0x0', '0x10', hex(handle)])
        self.assertTrue(txn['reply']['written_and_readback_verified'])
        self.assertFalse(txn['reply']['guest_outptr_written_by_host'])
        self.assertTrue(txn['pair']['inherited_same_backend'])
        self.assertFalse(txn['pair']['ndm_session_pid_binding_created'])
        observer = txn['observers'][0]
        roles = [entry['role'] for entry in observer['instructions']]
        self.assertEqual(roles, ['transport_result_test', 'negative_result_branch',
                                 'reply_word3_load', 'guest_store_of_new_handle',
                                 'reply_word1_load', 'reply_result_load',
                                 'caller_return'])
        self.assertEqual(observer['native_execution_witness'],
                         'all_roles_and_next_hook_readback_confirmed')
        self.assertTrue(observer['all_code_bytes_match_pinned_handler'])
        self.assertEqual([observer['instructions'][index]['raw_hex'] for index in range(5)],
                         ['021110e2', '0200004a', '0c0094e5', '000085e5', '040094e5'])
        self.assertFalse(observer['instructions'][1]['branch_decision_recorded'])
        self.assertEqual(observer['instructions'][1]['branch_expected_target'],
                         observer['instructions'][1]['pc'] + 16)
        self.assertTrue(observer['instructions'][2]['branch_not_taken_proven'])
        store = observer['instructions'][3]
        self.assertTrue(store['matches_new_handle'])
        self.assertTrue(store['fresh_readback_at_next_hook']['matches_new_handle'])
        self.assertEqual(store['fresh_readback_at_next_hook']['guest_instructions_since_store'], 1)
        self.assertEqual(store['fresh_readback_at_next_hook']['pc'],
                         store['pc'] + 4)
        self.assertTrue(store['fresh_readback_at_next_hook']['counter_strictly_increased'])
        self.assertEqual(store['fresh_readback_at_next_hook']['native_store_event']['pc'],
                         store['pc'])
        self.assertEqual(observer['instructions'][5]['reply_word1'], 0)
        self.assertFalse(observer['instructions'][5]['pop_execution_claimed'])
        self.assertTrue(observer['dataloads_are_real_mem_reads'])
        self.assertTrue(all(any(capture.get('destination_holds_the_read_value')
                                for capture in load['captures'])
                            for load in observer['dataloads']))
        self.assertEqual(bytes(runner.uc.mem_read(NDM_OUT, 4)), struct.pack('<I', handle))
        self.assertEqual(k.thread_state.kernel_written[0x80], 1)
        # The business request wrote its own bytes over the frozen reply, and the
        # host wrote NO reply for it: the buffer keeps exactly the guest bytes.
        buffer_after = bytes(runner.uc.mem_read(k.thread_state.slot_base + 0x80, 16))
        self.assertEqual(buffer_after, struct.pack('<IIII', 0x00010042, 0x00010002, 0, 0))
        backend = ndm_backend(k)
        self.assertEqual((backend.requests_received, backend.refused_requests), (1, 1))
        self.assertEqual(backend.replies_sent, 0)
        self.assertIsNone(backend.daemon_state)
        self.assertEqual(ndm_entry(k).transport.active_sessions, 1)
        self.assertEqual(txn['counters']['active'], [0, 1])
        self.assertEqual(txn['counters']['total'], [0, 1])
        # live session identity is the one on the real handle table
        client = k.handles.lookup(handle)
        self.assertIsInstance(client, kernel_3ds.ClientSession)
        assert isinstance(client, kernel_3ds.ClientSession)
        self.assertIs(client.port, ndm_entry(k).transport)
        self.assertIs(ndm_backend(k).server_sessions[client.server_session.session_id],
                      client.server_session)

    def test_native_second_command_id_also_refused_and_no_apt_service(self):
        k, _, r = native_run(command_shift=0x5)
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'ndm_command_unimplemented')
        self.assertEqual(r['stop_detail']['header']['command_id'], 6)
        self.assertEqual(ndm_backend(k).replies_sent, 0)
        self.assertEqual(ndm_backend(k).refused_requests, 1)

    def test_native_old_profile_refuses_the_same_ndm_request(self):
        k, runner, r = native_run(policy='apt-a')
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'unsupported_service_backend')
        self.assertEqual(r['service_handles']['get_service_calls'], [])
        assert k.handles is not None
        self.assertEqual(k.handles.open_count, 1)       # only the srv: client session
        self.assertNotIn(ndm_service_3ds.SERVICE_NAME, k.service_registry)
        self.assertIsNone(k.ndm_backend)
        # The business request was never reached on ndm:u (the run stopped first).
        self.assertEqual(bytes(runner.uc.mem_read(NDM_OUT, 4)), bytes(4))


if __name__ == '__main__':
    unittest.main()
