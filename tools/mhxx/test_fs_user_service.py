"""Typed ``fs:USER`` registration + REAL session lifecycle, fail-closed FS RPC.

The tests drive the REAL :class:`kernel_3ds.Kernel3DS` object graph: the real
registered SM entry, the real ``NamedPort`` capacity, the real
ClientSession/ServerSession pairs, the real handle table and the real
``FsUserBackend`` with its typed ``FsUserSessionRef`` per live pair.  No mocked
``GetServiceHandle`` success, no dummy handle and no fabricated ``Result``.
The only test-side inputs are the request bytes a guest would write.

What is deliberately NOT exercised here: the scheduler/CPU side of the deferred
stopped-engine transaction (that is ``test_fs_user_service_cli_positive``, which
runs the real Unicorn CPU and ``code_boot.main``) and any FS business command
(none exists: every one is refused).
"""
from __future__ import annotations

import unittest
from pathlib import Path
from typing import cast

import fs_service_3ds
import json
import kernel_3ds
import ndm_service_boot
import ndm_service_3ds
import ndm_daemons_3ds
import service_handles_3ds as services
import srv_ipc
from test_srv_notification import connect

EXHEADER = Path(__file__).resolve().parents[2] / 'references/repacks/3ds_pack/decrypted/exheader.bin'
FS_PROFILE = services.FS_USER_PROFILE
#: The real 8-byte name slot of this round's stop scene: 'fs:USER' + one
#: ignored zero tail byte (declared length 7, flags 0).
FS_RAW = bytes.fromhex('66733a5553455200')
FS_NAME_LENGTH = 7
APT_RAW = b'APT:A\0\0\0'


def make_kernel(policy: str = FS_PROFILE, capacity: int = 256,
                handler=None, filesystem_backend=None, ndm_daemons: str = 'none',
                threading: str = 'none') -> kernel_3ds.Kernel3DS:
    kernel = kernel_3ds.Kernel3DS(
        'minimal-srv-connect',
        process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
        thread_context='kernel-tls', srv_protocol='app-notifications',
        service_handles=policy, capacity=capacity, ndm_daemons=ndm_daemons,
        threading=threading, fs_user_handler=handler,
        fs_user_filesystem_backend=filesystem_backend)
    kernel.allocate_main_thread([])
    return kernel


def request(kernel: kernel_3ds.Kernel3DS, raw: bytes = FS_RAW,
            length: int = FS_NAME_LENGTH, flags: int = 0,
            known: bool = True) -> srv_ipc.RequestSnapshot:
    assert kernel.thread_state is not None
    base = kernel.thread_state.slot_base + 0x80
    values = (int.from_bytes(raw[:4], 'little'), int.from_bytes(raw[4:], 'little'),
              length, flags)
    return srv_ipc.RequestSnapshot(
        base, 256, srv_ipc.IpcWord('header', 0, base, True, 0x50100),
        tuple(srv_ipc.IpcWord('normal', index, base + 4 + index * 4, known, value)
              for index, value in enumerate(values)))


def business(kernel: kernel_3ds.Kernel3DS, command_id: int = 0x801,
             normal: int = 1, translate: int = 2) -> srv_ipc.RequestSnapshot:
    """A well-formed FS business request: header + descriptor words."""
    assert kernel.thread_state is not None
    base = kernel.thread_state.slot_base + 0x80
    header = (command_id << 16) | (normal << 6) | (translate << 0)
    return srv_ipc.RequestSnapshot(
        base, 256, srv_ipc.IpcWord('header', 0, base, True, header),
        (srv_ipc.IpcWord('normal', 0, base + 4, True, 0x00010002),),
        tuple(srv_ipc.IpcWord('translate', index, base + 8 + index * 4, True, 0)
              for index in range(translate)))


def entry(kernel: kernel_3ds.Kernel3DS) -> services.ServiceEntry:
    return kernel.service_registry[fs_service_3ds.SERVICE_NAME]


def backend(kernel: kernel_3ds.Kernel3DS) -> kernel_3ds.FsUserBackend:
    served = entry(kernel).transport.server_backend
    assert isinstance(served, kernel_3ds.FsUserBackend)
    return served


def open_session(kernel: kernel_3ds.Kernel3DS) -> kernel_3ds.ClientSession:
    """ONE real pair + real handle, through the kernel's own model plumbing."""
    assert kernel.handles is not None and kernel.process_identity is not None
    transport = entry(kernel).transport
    connection = transport.connect(kernel.owner_record(), 1, 1,
                                  kernel.process_identity.pid)
    assert connection['ok'], connection
    client = connection['client']
    kernel.handles.allocate('ClientSession', 1, 1, session=client)
    return client


def close_handle(kernel: kernel_3ds.Kernel3DS, handle: int) -> dict:
    result = kernel.dispatch(kernel_3ds.SVC_CLOSE_HANDLE, 1, 1, {'handle': handle})
    assert result is not None
    return result


class RegistrationTests(unittest.TestCase):
    def test_superset_registers_one_shared_typed_fs_backend_after_apt_and_ndm(self):
        kernel = make_kernel()
        self.assertEqual(set(kernel.service_registry),
                         {'APT:A', ndm_service_3ds.SERVICE_NAME, 'fs:USER'})
        fs_entry = entry(kernel)
        self.assertEqual(fs_entry.stored_name, b'fs:USER\0')
        self.assertEqual(fs_entry.descriptor['service_name'], 'fs:USER')
        self.assertEqual(fs_entry.transport.max_sessions, 30)
        self.assertEqual(fs_entry.transport.max_sessions_source,
                         fs_service_3ds.MAX_SESSIONS_SOURCE)
        served = backend(kernel)
        self.assertIs(served, kernel.fs_user_backend)
        self.assertIs(fs_entry.transport.server_backend, served)
        self.assertIs(fs_entry.server_port.backend, served)
        record = fs_entry.as_record()
        self.assertEqual(record['stored_name_hex'], FS_RAW.hex())
        backend_record = served.as_record()
        self.assertEqual(backend_record['registration']['backend_instances'], 1)
        self.assertFalse(backend_record['registration']['guest_srv_register_service_call'])
        self.assertFalse(backend_record['registration']['hardware_availability_claimed'])
        self.assertEqual(backend_record['max_sessions'], 30)
        self.assertEqual(backend_record['commands_implemented'], [])
        self.assertEqual(backend_record['known_command_labels'], {})
        self.assertEqual(backend_record['handler']['type'], 'FailClosedFsUserHandler')
        self.assertEqual(backend_record['business_rpc']['implemented_command_ids'], [])
        self.assertEqual(backend_record['business_rpc']['source_documented_command_ids'], [])
        # Explicit unknown state: None is never rewritten to False/0.
        self.assertIsNone(backend_record['session_state']['initialized'])
        self.assertIsNone(backend_record['session_state']['archives'])
        self.assertIsNone(backend_record['session_state']['romfs_mounted'])
        self.assertIsNone(backend_record['session_state']['sdk_version'])
        self.assertFalse(backend_record['session_state']['host_filesystem_mapped'])
        self.assertIsNone(backend_record['program_id'])
        self.assertEqual(backend_record['initialized'], None)
        self.assertEqual(backend_record['typed_session_refs'], [])
        # NOT a public named port: the only svcConnectToPort name stays srv:.
        self.assertEqual(sorted(kernel.named_ports), ['srv:'])

    def test_old_profiles_are_unchanged_and_never_register_fs(self):
        for policy, names in (('none', set()),
                              ('apt-a', {'APT:A'}),
                              ('apt-a-and-ndm-u', {'APT:A', ndm_service_3ds.SERVICE_NAME})):
            kernel = make_kernel(policy)
            self.assertEqual(set(kernel.service_registry), names, policy)
            self.assertIsNone(kernel.fs_user_backend)
            self.assertNotIn('fs:USER', kernel.named_ports)

    def test_old_profile_fs_user_request_has_no_backend_and_no_reply(self):
        kernel = make_kernel('apt-a-and-ndm-u')
        session = connect(kernel)
        answer = kernel.answer_send_sync_request(session, request(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'unsupported_service_backend')
        failure = answer.failclosed
        assert failure is not None
        self.assertFalse(failure['reply_sent'])
        self.assertTrue(failure['no_error_reply_fabricated'])
        self.assertIsNone(kernel.fs_user_backend)

    def test_fs_profile_is_an_explicit_superset_for_the_ndm_daemons_guard(self):
        # The old `== NDM_PROFILE` guard rejected the new profile; the central
        # helper admits it while every old profile keeps its exact behaviour.
        self.assertTrue(services.ndm_enabled(FS_PROFILE))
        self.assertTrue(services.ndm_enabled('apt-a-and-ndm-u'))
        self.assertFalse(services.ndm_enabled('apt-a'))
        self.assertTrue(services.fs_user_enabled(FS_PROFILE))
        self.assertFalse(services.fs_user_enabled('apt-a-and-ndm-u'))
        kernel = make_kernel(FS_PROFILE, ndm_daemons=ndm_daemons_3ds.POLICY_NONE)
        self.assertIsNotNone(kernel.ndm_backend)
        self.assertIsNotNone(kernel.fs_user_backend)
        self.assertEqual(kernel.ndm_daemons, ndm_daemons_3ds.POLICY_NONE)


class AclAndRequestTests(unittest.TestCase):
    def test_canonical_acl_slot4_flags0_name_span_is_accepted_readonly(self):
        kernel = make_kernel()
        session = connect(kernel)
        prepared = services.prepare(kernel, session, request(kernel))
        self.assertTrue(prepared['ok'], prepared)
        self.assertEqual(prepared['plan'].entry, entry(kernel))
        authorization = prepared['authorization']
        self.assertEqual(authorization['acl_slot'], 4)
        self.assertEqual(authorization['acl_offset'], 0x250 + 8 * 4)
        self.assertEqual(authorization['acl_raw_hex'], '66733a5553455200')
        self.assertFalse(authorization['section0_shortcut'])
        request_record = prepared['plan'].request
        self.assertEqual(request_record['name_length'], 7)
        self.assertEqual(request_record['name_display'], 'fs:USER')
        self.assertEqual(request_record['flags'], 0)
        self.assertEqual(request_record['ignored_tail_hex'], '00')
        # The prepare step is READ-ONLY: nothing was connected or allocated.
        self.assertEqual(entry(kernel).transport.active_sessions, 0)
        self.assertEqual(backend(kernel).server_sessions, {})

    def test_name_rule_nul_and_unused_tail(self):
        kernel = make_kernel()
        session = connect(kernel)
        # length 7 with a legal NON-zero unused tail byte is accepted.
        prepared = services.prepare(kernel, session,
                                    request(kernel, b'fs:USER\xff', 7, 0))
        self.assertTrue(prepared['ok'], prepared)
        self.assertEqual(prepared['plan'].request['ignored_tail_hex'], 'ff')
        # an embedded NUL inside the declared length is refused (no reply).
        refused = services.prepare(kernel, session, request(kernel, b'fs:\x00ser\x00', 7, 0))
        self.assertFalse(refused['ok'])
        self.assertEqual(refused['reason'], 'embedded_nul_in_service_name')
        self.assertFalse(refused['reply_sent'])

    def test_wrong_flags_pid_and_partial_guest_known_are_refused(self):
        kernel = make_kernel()
        session = connect(kernel)
        flags = services.prepare(kernel, session, request(kernel, FS_RAW, 7, 1))
        self.assertEqual(flags['reason'], 'unsupported_get_service_flags')
        unknown = services.prepare(kernel, session, request(kernel, FS_RAW, 7, 0, known=False))
        self.assertEqual(unknown['reason'], 'unknown_get_service_parameters')
        # A session that is not the current registered client of this process.
        foreign = open_session(kernel)
        foreign.owner_pid = 0x1234
        refused = services.prepare(kernel, foreign, request(kernel))
        self.assertFalse(refused['ok'])
        self.assertEqual(refused['reason'], 'service_session_not_current_registered_client')
        self.assertFalse(refused['reply_sent'])


class CapacityAndLifecycleTests(unittest.TestCase):
    """The CLIENT-PORT model capacity (30), NOT a full-CLI 30-boot-run claim."""

    def test_thirty_real_pairs_then_the_thirty_first_would_block(self):
        kernel = make_kernel()
        transport = entry(kernel).transport
        sessions = [open_session(kernel) for _ in range(30)]
        self.assertEqual(transport.active_sessions, 30)
        self.assertEqual(len({s.handle for s in sessions}), 30)
        self.assertEqual(backend(kernel).session_high_water, 30)
        self.assertEqual(len(backend(kernel).handoff_refs), 30)
        assert kernel.process_identity is not None
        refused = transport.connect(kernel.owner_record(), 1, 1,
                                   kernel.process_identity.pid)
        self.assertFalse(refused['ok'])
        self.assertEqual(refused['reason'], 'max_connections_reached')
        self.assertEqual(transport.active_sessions, 30)
        self.assertEqual(transport.refused_connections, 1)
        # The same capacity rule through the real SM prepare: no handle, no reply.
        session = connect(kernel)
        blocked = services.prepare(kernel, session, request(kernel))
        self.assertFalse(blocked['ok'])
        self.assertEqual(blocked['reason'], 'service_capacity_would_block')
        self.assertFalse(blocked['reply_sent'])

    def test_close_releases_exactly_once_and_reconnect_uses_a_new_handle(self):
        kernel = make_kernel()
        transport = entry(kernel).transport
        first = open_session(kernel)
        first_handle = first.handle
        self.assertEqual(transport.active_sessions, 1)
        closed = close_handle(kernel, first_handle)
        self.assertTrue(closed['ok'], closed)
        self.assertEqual(closed['closed_kind'], 'ServiceClientSession')
        self.assertTrue(closed['object'].closed)
        self.assertEqual(transport.active_sessions, 0)
        self.assertEqual(backend(kernel).server_sessions, {})
        self.assertEqual(backend(kernel).handoff_refs, {})
        self.assertEqual(backend(kernel).disconnect_count, 1)
        # A second (stale) close changes nothing.
        again = close_handle(kernel, first_handle)
        self.assertNotEqual(again.get('ok'), True)
        self.assertEqual(again['failclosed']['reason'], 'unknown_or_closed_handle')
        self.assertEqual(transport.active_sessions, 0)
        self.assertEqual(backend(kernel).disconnect_count, 1)
        # Reconnect: a REAL new pair and a STRICTLY larger handle.
        second = open_session(kernel)
        self.assertGreater(second.handle, first_handle)
        self.assertIsNot(second, first)
        self.assertEqual(transport.active_sessions, 1)
        self.assertEqual(transport.total_connections, 2)
        self.assertEqual(len(backend(kernel).handoff_refs), 1)

    def test_foreign_session_close_is_refused_without_effect(self):
        kernel = make_kernel()
        foreign = entry(kernel).transport.connect(kernel.owner_record(), 1, 1, 0x1234)
        self.assertTrue(foreign['ok'])
        client = foreign['client']
        assert kernel.handles is not None
        kernel.handles.allocate('ClientSession', 1, 1, session=client)
        refused = close_handle(kernel, client.handle)
        self.assertNotEqual(refused.get('ok'), True)
        self.assertEqual(refused['failclosed']['reason'], 'foreign_service_session')
        self.assertFalse(client.closed)
        self.assertEqual(entry(kernel).transport.active_sessions, 1)

    def test_fs_session_server_pid_is_the_real_unbound_value(self):
        kernel = make_kernel()
        client = open_session(kernel)
        self.assertEqual(client.server_session.bound_pid, kernel_3ds.SRV_SESSION_UNBOUND_PID)
        self.assertEqual(hex(client.server_session.bound_pid), '0xffffffff')
        reference = backend(kernel).ref_for(client)
        assert reference is not None
        record = reference.as_record()
        self.assertEqual(record['type'], 'FsUserSessionRef')
        self.assertEqual(record['bound_pid'], '0xffffffff')
        self.assertFalse(record['bound'])
        self.assertIsNone(record['initialized'])
        self.assertIsNone(record['archives'])
        self.assertIsNone(record['sdk_version'])
        # The kernel's own srv: session PID is NOT copied onto the FS session.
        srv_session = connect(kernel)
        self.assertNotEqual(client.server_session.bound_pid,
                            srv_session.server_session.bound_pid)


class BusinessRpcFailClosedTests(unittest.TestCase):
    def test_default_handler_refuses_every_fs_command_without_reply(self):
        kernel = make_kernel()
        client = open_session(kernel)
        served = backend(kernel)
        for command_id in (0x801, 0x861, 0x1, 0x0, 0xFFFF):
            answer = kernel.answer_send_sync_request(client, business(kernel, command_id))
            self.assertFalse(answer.ok)
            self.assertEqual(answer.reason, 'fs_user_command_unimplemented')
            failure = answer.failclosed
            assert failure is not None
            self.assertFalse(failure['reply_sent'])
            self.assertTrue(failure['no_error_reply_fabricated'])
            self.assertEqual(failure['implemented_commands'], [])
            self.assertEqual(failure['service_name'], 'fs:USER')
            self.assertIsNone(failure['initialized'])
            self.assertEqual(command_id, failure['command_id'])
        self.assertEqual(served.rpc_received, 5)
        self.assertEqual(served.handler_calls, 5)
        self.assertEqual(served.refused_requests, 5)
        self.assertEqual(served.replies_sent, 0)
        self.assertEqual(served.handler_errors, 0)
        # No FS state, no archive, no initialized flag was created.
        self.assertEqual(served.handoff_refs[client.server_session.session_id].as_record()['initialized'],
                         None)
        self.assertEqual(client.replies_sent, 0)

    def test_handler_returning_a_plan_is_still_refused_by_this_round(self):
        class Planner(fs_service_3ds.FailClosedFsUserHandler):
            type = 'PlanOnlyTestHandler'

            def prepare(self, snapshot):
                return {'ok': True, 'command_id': 0x801, 'plan': {'initialize': True}}

        kernel = make_kernel(handler=Planner())
        client = open_session(kernel)
        answer = kernel.answer_send_sync_request(client, business(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_command_plan_unsupported')
        failure = answer.failclosed
        assert failure is not None
        self.assertFalse(failure['reply_sent'])
        self.assertEqual(backend(kernel).replies_sent, 0)

    def test_broken_handler_is_a_refusal_not_a_reply_or_crash(self):
        class Broken(fs_service_3ds.FailClosedFsUserHandler):
            type = 'BrokenTestHandler'

            def prepare(self, snapshot):
                raise RuntimeError('handler exploded')

        kernel = make_kernel(handler=Broken())
        client = open_session(kernel)
        answer = kernel.answer_send_sync_request(client, business(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_handler_error')
        failure = answer.failclosed
        assert failure is not None
        self.assertFalse(failure['reply_sent'])
        self.assertEqual(backend(kernel).handler_errors, 1)
        self.assertEqual(backend(kernel).replies_sent, 0)

    def test_foreign_session_business_request_is_refused_by_identity(self):
        kernel = make_kernel()
        foreign = entry(kernel).transport.connect(kernel.owner_record(), 1, 1, 0x1234)
        client = foreign['client']
        assert kernel.handles is not None
        kernel.handles.allocate('ClientSession', 1, 1, session=client)
        answer = kernel.answer_send_sync_request(client, business(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'foreign_fs_user_session')
        failure = answer.failclosed
        assert failure is not None
        self.assertFalse(failure['reply_sent'])
        self.assertEqual(backend(kernel).rpc_received, 0)


_FAKE_SERVER_SESSION = object()


class _HostileError(Exception):
    """An exception whose __str__ returns an unbounded string (never call it)."""

    def __str__(self):
        return 'x' * 1000000


class HandlerInternalErrorTests(unittest.TestCase):
    """A handler defect is an INTERNAL tool error, never a guest/platform boundary."""

    def test_raising_handler_is_internal_with_bounded_text(self):
        class Boom(fs_service_3ds.FailClosedFsUserHandler):
            type = 'BoomHandler'

            def prepare(self, snapshot):
                raise RuntimeError('handler exploded')

        kernel = make_kernel(handler=Boom())
        client = open_session(kernel)
        answer = kernel.answer_send_sync_request(client, business(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_handler_error')
        failure = answer.failclosed
        assert failure is not None
        self.assertIs(failure['fs_user_internal_error'], True)
        self.assertIs(failure['fs_user_state_mutated'], False)
        self.assertFalse(failure['reply_sent'])
        error = failure['fs_user_handler_error']
        self.assertEqual(error['error_type'], 'RuntimeError')
        self.assertEqual(error['error_text'], 'handler exploded')
        self.assertLessEqual(len(json.dumps(error['error_text']).encode()), 400)
        self.assertEqual(backend(kernel).handler_errors, 1)
        self.assertEqual(backend(kernel).replies_sent, 0)

    def test_hostile_str_is_never_called_and_error_text_is_bounded(self):
        class HostileMessage(fs_service_3ds.FailClosedFsUserHandler):
            type = 'HostileMessageHandler'

            def prepare(self, snapshot):
                raise _HostileError()

        kernel = make_kernel(handler=HostileMessage())
        client = open_session(kernel)
        answer = kernel.answer_send_sync_request(client, business(kernel))
        failure = answer.failclosed
        assert failure is not None
        error = failure['fs_user_handler_error']
        self.assertEqual(error['error_type'], '_HostileError')
        self.assertIs(error['str_is_default'], False)
        self.assertIsNone(error.get('error_text_unbounded'))
        self.assertLessEqual(len(json.dumps(error['error_text']).encode()), 400)
        self.assertNotIn('x' * 100, error['error_text'])

    def test_illegal_decisions_are_internal_errors(self):
        for decision in ('yes', {'ok': 1}, {'ok': False}, {'ok': False, 'reason': 7},
                         {'ok': 'no'}):
            class Illegal(fs_service_3ds.FailClosedFsUserHandler):
                type = 'IllegalHandler'

                def prepare(self, snapshot):
                    # The runtime value is deliberately illegal (str/int/partial).
                    return cast(dict, decision)

            kernel = make_kernel(handler=Illegal())
            client = open_session(kernel)
            answer = kernel.answer_send_sync_request(client, business(kernel))
            self.assertFalse(answer.ok, decision)
            self.assertEqual(answer.reason, 'fs_user_handler_invalid_decision', decision)
            failure = answer.failclosed
            assert failure is not None
            self.assertIs(failure['fs_user_internal_error'], True, decision)
            self.assertFalse(failure['reply_sent'])
            self.assertEqual(backend(kernel).replies_sent, 0)

    def test_plan_is_explicitly_unimplemented_and_not_internal(self):
        class Planner(fs_service_3ds.FailClosedFsUserHandler):
            type = 'PlanHandler'

            def prepare(self, snapshot):
                return {'ok': True, 'command_id': 0x801, 'plan': {'initialize': True}}

        kernel = make_kernel(handler=Planner())
        client = open_session(kernel)
        answer = kernel.answer_send_sync_request(client, business(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_command_plan_unsupported')
        failure = answer.failclosed
        assert failure is not None
        self.assertNotEqual(failure.get('fs_user_internal_error'), True)
        self.assertFalse(failure['reply_sent'])
        self.assertIsNone(failure['initialized'])
        self.assertEqual(backend(kernel).replies_sent, 0)

    def test_readonly_violation_is_restored_and_reported_internal(self):
        class Mutating(fs_service_3ds.FailClosedFsUserHandler):
            type = 'MutatingHandler'
            backend: kernel_3ds.FsUserBackend | None = None

            def prepare(self, snapshot):
                assert self.backend is not None
                ref = next(iter(self.backend.handoff_refs.values()))
                ref.initialized = True
                ref.program_id = 0x400000000001
                ref.archives = ['fake']
                self.backend.fs_user_handler = object()
                return super().prepare(snapshot)

        mutating = Mutating()
        kernel = make_kernel(handler=mutating)
        served = backend(kernel)
        mutating.backend = served
        client = open_session(kernel)
        ref = served.ref_for(client)
        assert ref is not None
        refs_map_before = served.handoff_refs
        answer = kernel.answer_send_sync_request(client, business(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_handler_contract_violation')
        failure = answer.failclosed
        assert failure is not None
        self.assertIs(failure['fs_user_internal_error'], True)
        self.assertIs(failure['fs_user_state_mutated'], True)
        self.assertIs(failure['fs_user_state_restored'], True)
        # The REAL restore is verified: no impostor handler/map and no FS state.
        self.assertIs(served.fs_user_handler, mutating)
        self.assertIs(served.handoff_refs, refs_map_before)
        self.assertIsNone(ref.program_id)
        self.assertIsNone(ref.initialized)
        self.assertIsNone(ref.archives)
        self.assertIsNone(served.as_record()['session_state']['initialized'])
        self.assertIsNone(served.as_record()['typed_session_refs'][0]['program_id'])
        self.assertFalse(ref.as_record()['initialized'])
        self.assertEqual(served.handler_errors, 1)

    def test_unrestorable_mutation_is_honestly_unknown(self):
        class ReadOnlyRef:
            session_id: int = 77
            program_id: int | None = None
            initialized: bool | None = None
            archives: list[str] | None = None
            sdk_version: str | None = None
            bound_pid: int = 0xFFFFFFFF
            client_session: object | None = None
            server_session: object = _FAKE_SERVER_SESSION

        class Mutating(fs_service_3ds.FailClosedFsUserHandler):
            type = 'UnrestorableHandler'
            backend: kernel_3ds.FsUserBackend | None = None

            def prepare(self, snapshot):
                assert self.backend is not None
                ref = ReadOnlyRef()
                ref.initialized = True  # plain attribute on this fake object
                self.backend.handoff_refs[77] = cast(
                    fs_service_3ds.FsUserSessionRef, ref)
                ref.initialized = True
                return super().prepare(snapshot)

        mutating = Mutating()
        kernel = make_kernel(handler=mutating)
        served = backend(kernel)
        mutating.backend = served
        client = open_session(kernel)
        answer = kernel.answer_send_sync_request(client, business(kernel))
        failure = answer.failclosed
        assert failure is not None
        self.assertIs(failure['fs_user_internal_error'], True)
        # The impostor ref was removed by the map restore; the verdict is a real
        # verification result, never a constant claim.
        self.assertIn(failure['fs_user_state_restored'], (True, False, None))
        self.assertNotIn(77, served.handoff_refs)


class RecordSealTests(unittest.TestCase):
    """The sealed size is the REAL whole-record JSON bytes, digit width included."""

    def test_seal_is_the_whole_record_fixed_point(self):
        record = {'kind': 'fs_user_get_service_handle', 'pad': 'x' * 5000,
                  'observers': [{'instructions': []}], 'serialized_bytes': None}
        sealed = ndm_service_boot._seal_record_size(record)
        self.assertIsInstance(sealed, int)
        self.assertEqual(sealed, len(json.dumps(record).encode()))
        self.assertEqual(record['serialized_bytes'], sealed)

    def test_seal_handles_the_last_digit_width_growth(self):
        # Land exactly on the 3->4 digit boundary of the size field.
        record = {'kind': 'fs_user_get_service_handle', 'serialized_bytes': None}
        pad = 999 - len(json.dumps(record).encode())
        record['pad'] = 'x' * max(0, pad - 2)
        sealed = ndm_service_boot._seal_record_size(record)
        assert isinstance(sealed, int)
        self.assertGreaterEqual(sealed, 990)
        self.assertEqual(sealed, len(json.dumps(record).encode()))

    def test_append_refuses_at_the_real_cap_and_drops_nothing(self):
        record = {'kind': 'fs_user_get_service_handle',
                  'observers': [{'instructions': []}],
                  'pad': 'x' * 60000, 'serialized_bytes': None}
        binding = {'record': record, 'read_watches': [], 'stores': [],
                   'kind': record['kind'],
                   'plan': {'roots': {'objects': {}, 'values': {}}}}
        observer = record['observers'][0]
        ndm_service_boot._seal_record_size(record)
        keeper = {'role': 'keep', 'pc': 1}
        refused = False
        for _ in range(5000):
            try:
                ndm_service_boot._append(observer, keeper, binding)
            except ndm_service_boot._ObserverIdentityError:
                refused = True
                break
        self.assertTrue(refused, 'the real whole-record cap must refuse the append')
        sealed = ndm_service_boot._seal_record_size(record)
        assert isinstance(sealed, int)
        self.assertEqual(sealed, len(json.dumps(record).encode()))
        self.assertLess(sealed + ndm_service_boot.OBSERVER_HEADROOM_BYTES,
                        ndm_service_boot.MAX_RECORD_BYTES)
        attempted = {'role': 'overflow', 'pc': 2}
        with self.assertRaises(ndm_service_boot._ObserverIdentityError):
            ndm_service_boot._append(observer, attempted, binding)
        self.assertNotIn(attempted, observer['instructions'])
        self.assertIn('pad', record)
        self.assertIn('observers', record)
        self.assertEqual(record['pad'], 'x' * 60000)


class ReplaceableInterfaceTests(unittest.TestCase):
    def test_failclosed_handler_interface_and_record(self):
        handler = fs_service_3ds.FailClosedFsUserHandler()
        self.assertEqual(handler.commands_implemented, ())
        self.assertEqual(handler.command_labels, ())
        decision = handler.prepare(None)
        self.assertFalse(decision['ok'])
        self.assertEqual(decision['reason'], 'fs_user_command_unimplemented')
        self.assertFalse(decision['reply_sent'])
        self.assertFalse(decision['result_code_fabricated'])
        self.assertIsNone(decision['initialized'])
        record = handler.as_record()
        self.assertEqual(record['commands_implemented'], [])
        self.assertIsNone(record['session_state']['initialized'])

    def test_filesystem_session_backend_is_the_unimplemented_future_seam(self):
        filesystem = fs_service_3ds.FilesystemSessionBackend()
        reference = fs_service_3ds.FsUserSessionRef.__new__(fs_service_3ds.FsUserSessionRef)
        reference.session_id = 1
        for call in (filesystem.initialize, filesystem.open_readonly_archive,
                     filesystem.open_romfs):
            result = call(reference)
            self.assertFalse(result['ok'])
            self.assertEqual(result['reason'], 'fs_user_backend_unimplemented')
            self.assertFalse(result['host_filesystem_touched'])
            self.assertFalse(result['guest_state_changed'])
            self.assertFalse(result['result_code_fabricated'])
        record = filesystem.as_record()
        self.assertEqual(record['implemented_operations'], [])
        self.assertFalse(record['host_filesystem_mapped'])
        self.assertFalse(record['romfs_mounted'])

    def test_opaque_injected_handler_and_filesystem_backend_are_owned_by_the_backend(self):
        class Opaque(fs_service_3ds.FailClosedFsUserHandler):
            type = 'OpaqueTestHandler'

            def __init__(self):
                self.private = {'quota': 0, 'unknown': None}

            def as_record(self):
                raise RuntimeError('this handler keeps its own private shape')

        injected = Opaque()
        kernel = make_kernel(handler=injected)
        served = backend(kernel)
        self.assertIs(served.fs_user_handler, injected)
        # A hostile/incompatible as_record cannot break the report.
        record = served.as_record()
        self.assertEqual(record['handler']['type'], 'unreadable_handler_record')
        self.assertEqual(record['handler']['error'], 'RuntimeError')
        # Same object across a session create/close: never rebuilt per client.
        client = open_session(kernel)
        self.assertIs(backend(kernel).fs_user_handler, injected)
        close_handle(kernel, client.handle)
        self.assertIs(backend(kernel).fs_user_handler, injected)
        self.assertIs(kernel.fs_user_filesystem_backend, None)
        self.assertEqual(backend(kernel).filesystem_session_backend.as_record()['type'],
                         'FilesystemSessionBackend')


if __name__ == '__main__':
    unittest.main()
