"""Typed fs:USER InitializeWithSdkVersion (0x861) client-registration seam.

These tests drive the REAL :class:`kernel_3ds.Kernel3DS` object graph (the real
registered SM entry, the real 22+ session lifecycle, the real handle table, the
real ProcessState parsed from ``references/repacks/3ds_pack/decrypted/
exheader.bin``) and the typed plan/prepare boundary that runs INSIDE the SVC
hook.  Nothing here writes the per-session ``program_id``: that ONE persisted
change belongs to the deferred transaction outside ``emu_start``
(``fs_registration_boot``) and is proven end-to-end by
``test_fs_user_sdk_registration_cli``.

What the model promises (and the tests pin):
  * the SDK-version word is only LOGGED by the pinned source
    (fs_user.cpp:1092-1104) - it is recorded as an observed request value and
    never persisted as a model field;
  * ``program_id`` comes from the kernel ProcessState (real exheader), never
    from the guest payload / PID placeholder;
  * ``initialized``/``archives``/``romfs_mounted``/``sdk_version``/``file_io``
    stay ``None`` and the server session stays unbound 0xFFFFFFFF.
"""
from __future__ import annotations

import copy
import unittest

import fs_registration_boot
import fs_service_3ds
import kernel_3ds
import resource_3ds
import srv_ipc
from test_fs_user_service import EXHEADER, FS_PROFILE, backend, entry, open_session

PROFILE = fs_service_3ds.FS_INIT_POLICY_SDK_CALLER


def make_kernel(*, handler=None, registration=None, profile: str = PROFILE,
                service_handles: str = FS_PROFILE, threading: str = 'create-preempt-core0',
                fs_user_init: str | None = None):
    kernel = kernel_3ds.Kernel3DS(
        'minimal-srv-connect',
        process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
        thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
        srv_protocol='app-notifications', service_handles=service_handles,
        threading=threading, fs_user_handler=handler,
        resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
        fs_user_client_registration=registration,
        fs_user_init=PROFILE if fs_user_init is None else fs_user_init)
    kernel.allocate_main_thread([])
    return kernel


def identity_and_state(kernel):
    """The NON-None kernel process identity/state of a constructed fixture kernel."""
    assert kernel.process_identity is not None and kernel.process_state is not None
    return kernel.process_identity, kernel.process_state


def registration_of(kernel) -> fs_service_3ds.CurrentCallerProgramRegistration:
    """The opt-in registration backend of the enabled fixture profile."""
    served = backend(kernel)
    registration = served.registration_backend
    assert isinstance(registration, fs_service_3ds.CurrentCallerProgramRegistration)
    return registration


def resolver_of(kernel) -> kernel_3ds.KernelProcessStateCallerResolver:
    resolver = registration_of(kernel).resolver
    assert isinstance(resolver, kernel_3ds.KernelProcessStateCallerResolver)
    return resolver


def snapshot(kernel, words, known=(True, True, True, True)):
    """Build the real 4-word request snapshot with per-word provenance."""
    assert kernel.thread_state is not None
    base = kernel.thread_state.slot_base + kernel_3ds.IPC_COMMAND_BUFFER_OFFSET
    return srv_ipc.RequestSnapshot(
        base, kernel_3ds.IPC_COMMAND_BUFFER_SPAN,
        srv_ipc.IpcWord('header', 0, base, known[0], words[0]),
        (srv_ipc.IpcWord('normal', 0, base + 4, known[1], words[1]),),
        (srv_ipc.IpcWord('translate', 0, base + 8, known[2], words[2]),
         srv_ipc.IpcWord('translate', 1, base + 12, known[3], words[3])))


def exact_request(kernel, payload: int = 0x15):
    return snapshot(kernel, (0x08610042, 0x0B0500C8, 0x20, payload))


class PlanTests(unittest.TestCase):
    def test_exact_request_builds_the_typed_plan_without_writing_anything(self):
        kernel = make_kernel()
        session = open_session(kernel)
        served = backend(kernel)
        plan = kernel.prepare_fs_user_registration(session, exact_request(kernel))
        self.assertTrue(plan['ok'], plan)
        plan = plan['plan']
        self.assertIs(type(plan), kernel_3ds.FsUserRegistrationPlan)
        self.assertTrue(fs_registration_boot.is_registration_plan(kernel, plan))
        self.assertEqual(plan.header, 0x08610042)
        self.assertEqual(plan.sdk_version, 0x0B0500C8)
        self.assertEqual(plan.descriptor, 0x20)
        self.assertEqual(plan.raw_payload, 0x15)
        identity, _state = identity_and_state(kernel)
        self.assertEqual(plan.expected_pid, identity.pid)
        self.assertIs(plan.ref, served.handoff_refs[session.server_session.session_id])
        # READ-ONLY: nothing was resolved and no slot/counter changed.
        self.assertIsNone(plan.ref.program_id)
        self.assertEqual(resolver_of(kernel).resolutions, 0)
        self.assertEqual(served.rpc_received, 0)
        self.assertEqual(served.program_id_bindings, 0)
        self.assertIsNone(plan.ref.initialized)
        self.assertIsNone(plan.ref.sdk_version)

    def test_payload_is_ignored_and_does_not_become_the_pid(self):
        kernel = make_kernel()
        session = open_session(kernel)
        first = kernel.prepare_fs_user_registration(session, exact_request(kernel, 0x15))
        second = kernel.prepare_fs_user_registration(
            session, exact_request(kernel, 0xDEADBEEF))
        self.assertTrue(first['ok'] and second['ok'])
        self.assertEqual(first['plan'].raw_payload, 0x15)
        self.assertEqual(second['plan'].raw_payload, 0xDEADBEEF)
        self.assertEqual(first['plan'].expected_pid, second['plan'].expected_pid)
        self.assertNotEqual(first['plan'].expected_pid, 0x15)
        self.assertNotEqual(first['plan'].expected_pid, 0xDEADBEEF)

    def test_plain_dictionary_plan_is_refused(self):
        kernel = make_kernel()
        session = open_session(kernel)
        prepared = kernel.prepare_fs_user_registration(session, exact_request(kernel))
        forged = dict(prepared['plan'].as_record())
        self.assertFalse(fs_registration_boot.is_registration_plan(kernel, forged))
        self.assertFalse(fs_registration_boot.is_registration_plan(
            kernel, type('P', (), {})()))

    def test_second_session_is_untouched_by_the_prepare(self):
        kernel = make_kernel()
        first = open_session(kernel)
        second = open_session(kernel)
        served = backend(kernel)
        kernel.prepare_fs_user_registration(first, exact_request(kernel))
        first_ref = served.handoff_refs[first.server_session.session_id]
        second_ref = served.handoff_refs[second.server_session.session_id]
        self.assertIsNot(first_ref, second_ref)
        self.assertIsNone(first_ref.program_id)
        self.assertIsNone(second_ref.program_id)

    def test_wrong_sdk_version_is_refused_without_a_plan(self):
        kernel = make_kernel()
        session = open_session(kernel)
        result = kernel.prepare_fs_user_registration(
            session, snapshot(kernel, (0x08610042, 0x0B0500C9, 0x20, 0x15)))
        self.assertFalse(result['ok'])
        self.assertEqual(result['reason'], 'fs_user_registration_sdk_version_unsupported')
        self.assertNotIn('plan', result)

    def test_plain_initialize_0x801_is_not_this_command(self):
        kernel = make_kernel()
        session = open_session(kernel)
        result = kernel.prepare_fs_user_registration(
            session, snapshot(kernel, (0x08010042, 0x0B0500C8, 0x20, 0x15)))
        self.assertFalse(result['ok'])
        self.assertEqual(result['reason'], 'fs_user_registration_header_unsupported')

    def test_wrong_descriptor_and_unknown_byte_are_refused(self):
        kernel = make_kernel()
        session = open_session(kernel)
        descriptor = kernel.prepare_fs_user_registration(
            session, snapshot(kernel, (0x08610042, 0x0B0500C8, 0x21, 0x15)))
        self.assertEqual(descriptor['reason'],
                         'fs_user_registration_descriptor_unsupported')
        unknown = kernel.prepare_fs_user_registration(
            session, snapshot(kernel, (0x08610042, 0x0B0500C8, 0x20, 0x15),
                              known=(True, True, True, False)))
        self.assertEqual(unknown['reason'],
                         'fs_user_registration_request_not_fully_guest_known')
        extra = kernel.prepare_fs_user_registration(
            session, srv_ipc.RequestSnapshot(
                exact_request(kernel).command_buffer,
                kernel_3ds.IPC_COMMAND_BUFFER_SPAN,
                srv_ipc.IpcWord('header', 0, 0, True, 0x08610042), (), ()))
        self.assertEqual(extra['reason'],
                         'fs_user_registration_parameter_count_unsupported')

    def test_missing_program_id_in_the_process_state_refuses(self):
        kernel = make_kernel()
        session = open_session(kernel)
        _identity, state = identity_and_state(kernel)
        saved = state.program_id
        state.program_id = None
        try:
            result = kernel.prepare_fs_user_registration(session, exact_request(kernel))
        finally:
            state.program_id = saved
        self.assertFalse(result['ok'])
        self.assertEqual(result['reason'], 'fs_user_registration_untrusted_call_context')

    def test_foreign_session_is_refused(self):
        kernel = make_kernel()
        other = make_kernel()
        session = open_session(other)
        result = kernel.prepare_fs_user_registration(session, exact_request(kernel))
        self.assertFalse(result['ok'])
        self.assertEqual(result['reason'], 'fs_user_registration_untrusted_call_context')

    def test_default_registration_backend_refuses_but_stays_a_platform_refusal(self):
        kernel = make_kernel(registration=fs_service_3ds.FailClosedFsClientRegistration())
        session = open_session(kernel)
        answer = kernel.answer_send_sync_request(session, exact_request(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_registration_backend_unimplemented')
        failclosed = answer.failclosed or {}
        self.assertNotEqual(failclosed.get('fs_user_internal_error'), True)
        self.assertIsNone(getattr(answer, 'fs_user_registration', None))

    def test_broken_registration_query_is_a_host_internal_error(self):
        class Broken(fs_service_3ds.CurrentCallerProgramRegistration):
            type = 'BrokenRegistration'

            def prepare(self, plan):
                raise RuntimeError('boom')

        kernel = make_kernel(registration=Broken(
            kernel_3ds.KernelProcessStateCallerResolver()))
        session = open_session(kernel)
        answer = kernel.answer_send_sync_request(session, exact_request(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_registration_backend_error')
        failclosed = answer.failclosed or {}
        self.assertTrue(failclosed.get('fs_user_internal_error'))
        self.assertEqual(failclosed['fs_user_handler_error']['error_type'],
                         'RuntimeError')

    def test_readonly_registration_violation_is_restored_and_internal(self):
        class Mutating(fs_service_3ds.CurrentCallerProgramRegistration):
            type = 'MutatingRegistration'

            def prepare(self, plan):
                self.registrations += 5
                return {'ok': True}

        kernel = make_kernel(registration=Mutating(
            kernel_3ds.KernelProcessStateCallerResolver()))
        session = open_session(kernel)
        answer = kernel.answer_send_sync_request(session, exact_request(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason,
                         'fs_user_registration_backend_contract_violation')
        failclosed = answer.failclosed or {}
        self.assertTrue(failclosed.get('fs_user_internal_error'))
        self.assertIs(failclosed.get('fs_user_state_restored'), True)
        self.assertEqual(registration_of(kernel).registrations, 0)


class ResolverTests(unittest.TestCase):
    def context(self, kernel):
        session = open_session(kernel)
        prepared = kernel.prepare_fs_user_registration(session, exact_request(kernel))
        self.assertTrue(prepared['ok'], prepared)
        return prepared['plan'].context, session

    def test_resolver_reads_the_live_identity_and_the_exheader_program_id(self):
        kernel = make_kernel()
        context, _session = self.context(kernel)
        identity, state = identity_and_state(kernel)
        resolved = resolver_of(kernel).resolve(context)
        self.assertTrue(resolved['ok'], resolved)
        self.assertEqual(resolved['pid'], identity.pid)
        self.assertEqual(resolved['program_id'], state.program_id)
        self.assertIs(type(resolved['program_id']), int)
        self.assertGreater(resolved['program_id'], 0xFFFFFFFF,
                           'the fixture exheader program id is a real u64')

    def test_equal_valued_clones_of_identity_and_state_are_refused(self):
        kernel = make_kernel()
        context, session = self.context(kernel)
        resolver = resolver_of(kernel)
        identity, state = identity_and_state(kernel)
        cloned_identity = kernel_3ds.ProcessIdentity(identity.pid, identity.allocator,
                                                     'clone')
        cloned_state = copy.deepcopy(state)
        for clone in (
                kernel_3ds.TrustedCallContext(
                    kernel=kernel, profile=context.profile, entry=context.entry,
                    backend=context.backend, session=context.session,
                    server_session=context.server_session, ref=context.ref,
                    process_identity=cloned_identity, process_state=context.process_state,
                    handles=context.handles, manager=context.manager,
                    primary=context.primary),
                kernel_3ds.TrustedCallContext(
                    kernel=kernel, profile=context.profile, entry=context.entry,
                    backend=context.backend, session=context.session,
                    server_session=context.server_session, ref=context.ref,
                    process_identity=context.process_identity,
                    process_state=cloned_state, handles=context.handles,
                    manager=context.manager, primary=context.primary)):
            resolved = resolver.resolve(clone)
            self.assertFalse(resolved['ok'])
            self.assertEqual(resolved['reason'],
                             'fs_user_registration_context_not_live')

    def test_foreign_session_owner_is_refused(self):
        kernel = make_kernel()
        context, session = self.context(kernel)
        resolver = resolver_of(kernel)
        saved = session.owner_pid
        session.owner_pid = 0x99
        try:
            resolved = resolver.resolve(context)
        finally:
            session.owner_pid = saved
        self.assertFalse(resolved['ok'])
        self.assertEqual(resolved['reason'],
                         'fs_user_registration_session_owner_mismatch')

    def test_unknown_program_id_is_refused_by_the_resolver(self):
        kernel = make_kernel()
        context, _session = self.context(kernel)
        _identity, state = identity_and_state(kernel)
        saved = state.program_id
        state.program_id = None
        try:
            resolved = resolver_of(kernel).resolve(context)
        finally:
            state.program_id = saved
        self.assertFalse(resolved['ok'])
        self.assertEqual(resolved['reason'],
                         'fs_user_registration_program_id_unknown')

    def test_resolver_private_state_is_opaque_and_restorable(self):
        kernel = make_kernel()
        context, _session = self.context(kernel)
        resolver = resolver_of(kernel)
        before = resolver.snapshot()

        def resolutions() -> int:
            snap = resolver.snapshot()
            assert isinstance(snap, tuple)
            return snap[1]

        assert isinstance(before, tuple)
        resolver.resolve(context)
        self.assertEqual(resolutions(), before[1] + 1)
        self.assertIs(resolver.restore(before), True)
        self.assertEqual(resolutions(), before[1])
        self.assertIs(resolver.restore(('not', 'mine')), False)


class InjectionTests(unittest.TestCase):
    def test_flag_without_the_superset_profile_is_refused_at_construction(self):
        with self.assertRaises(ValueError):
            make_kernel(service_handles='apt-a-and-ndm-u')
        with self.assertRaises(ValueError):
            make_kernel(service_handles='none')

    def test_flag_without_a_thread_manager_is_refused_at_construction(self):
        with self.assertRaises(ValueError):
            make_kernel(threading='none')

    def test_default_off_keeps_the_published_refusal(self):
        kernel = make_kernel(fs_user_init='none')
        session = open_session(kernel)
        answer = kernel.answer_send_sync_request(session, exact_request(kernel))
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_command_unimplemented')
        self.assertIsNone(getattr(answer, 'fs_user_registration', None))

    def test_backend_requires_the_explicit_profile(self):
        with self.assertRaises(ValueError):
            kernel_3ds.Kernel3DS(
                'minimal-srv-connect',
                process_state=kernel_3ds.ProcessState.from_exheader(
                    EXHEADER.read_bytes()),
                thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
                srv_protocol='app-notifications', service_handles=FS_PROFILE,
                threading='create-preempt-core0',
                fs_user_client_registration=fs_service_3ds.FailClosedFsClientRegistration())

    def test_one_registration_backend_belongs_to_the_one_shared_fs_backend(self):
        kernel = make_kernel()
        served = backend(kernel)
        self.assertIs(served.registration_backend, registration_of(kernel))
        self.assertIs(entry(kernel).transport.server_backend, served)
        record = served.as_record()
        self.assertEqual(record['registration_backend']['type'],
                         'CurrentCallerProgramRegistration')
        self.assertFalse(record['registration_backend']['sdk_version_persisted'])
        self.assertEqual(record['registration_backend']['persistent_fields'],
                         ['program_id'])


class RegistrationRecordTests(unittest.TestCase):
    def test_registration_record_never_claims_extra_fs_state(self):
        kernel = make_kernel()
        record = fs_service_3ds.registration_record(
            backend(kernel).registration_backend)
        self.assertTrue(record['implemented'])
        self.assertEqual(record['supported_commands'], ['0x861'])
        for key in ('initialized_set', 'archives_created', 'romfs_mounted',
                    'file_io', 'server_session_pid_bound'):
            self.assertIs(record[key], False)
        self.assertIs(record['sdk_version_persisted'], False)

    def test_hostile_registration_record_is_bounded(self):
        class Hostile(fs_service_3ds.FsClientRegistrationBackend):
            type = 'Hostile'

            def as_record(self):
                raise RuntimeError('nope')

        record = fs_service_3ds.registration_record(Hostile())
        self.assertEqual(record['type'], 'unreadable_registration_record')
        self.assertEqual(record['error'], 'RuntimeError')


if __name__ == '__main__':
    unittest.main()
