"""Independent hardening matrix of the ONE deferred fs:USER 0x861 registration.

Each test builds a REAL scene (real :class:`kernel_3ds.Kernel3DS`, real handle
table, real ``fs:USER`` pair, real exheader ``ProcessState``, real Unicorn
engine mapped by the real ``code_boot.Runner.setup``) and drives the REAL
``fs_registration_boot.request`` hook proof followed by the REAL
``fs_registration_boot.apply_transition`` stopped-engine transaction.  No fake
UC and no fake kernel is used anywhere in this module.

The rows are the five hardening blockers of the shallow round, in the order the
review raised them:

A. the post-commit boundary must cover the FULL TLS page (raw bytes) and the
   whole command buffer, so a provider ``record_completion`` that rewrites the
   8-byte reply (header ``TLS+0x80`` / Result ``TLS+0x84``) is caught after the
   write and rolled back instead of being committed as a wrong reply;
B. the recovery graph must be complete: the unselected TLS slots, every other
   typed session ref, ``ProcessState.program_id``, the injected FS handler, the
   private filesystem backend, the handle namespace, the thread manager
   contexts/waits and the provider's own public record are all snapshotted,
   detected and restored;
C. a CPU/CP15/VFP/SPSR pollution inside the transaction is restored from the
   REAL pre ``UcContext`` (not just R0/PC/SPSR), each restore step is verified
   by a fresh readback, and the exclusive-monitor trust is conservatively
   revoked and then READ BACK from the live model (never assumed True);
D. the trusted program id is checked against the frozen kernel
   ``ProcessState.program_id`` (an independent value), so a query that returns
   the right PID with a different non-zero u64 id is refused and rolled back -
   and the same holds when the query mutates the source state or returns a
   bool/None/unknown id;
E. a pure refusal performs ZERO restore calls (a fresh complete boundary +
   strong identities prove the scene is unchanged), while a hidden provider
   mutation restores exactly once through the top provider's own opaque
   snapshot - the resolver is never restored twice, and a snapshot failure that
   cannot be attested is reported as an honest ``None``, never as False.

Every failure verdict is asserted with its real keys: ``transaction_committed``
is ``False`` only when restoration is confirmed and ``None`` when it is not.
"""
from __future__ import annotations

import copy
import json
import struct
import tempfile
import unittest
from pathlib import Path
from typing import Any, Callable
from unittest import mock

import code_boot
import cro
import fs_registration_boot
import fs_service_3ds
import threading_3ds
import kernel_3ds
import resource_3ds
import srv_ipc
from unicorn import arm_const as arm

import test_code_boot as boot
import test_fs_user_sdk_registration_cli as cli
import test_ndm_service as fixture
import test_service_handles as profile

TEXT, RODATA, DATA = fixture.TEXT, fixture.RODATA, fixture.DATA
EXHEADER = profile.EXHEADER
FS_PROFILE = 'apt-a-and-ndm-u-and-fs-user'
PROFILE = fs_service_3ds.FS_INIT_POLICY_SDK_CALLER
PROGRAM_ID = 0x0004000000000001
TRUSTED_PID = 0x10
REPLY_HEX = '4000610800000000'
REQUEST = (0x08610042, 0x0B0500C8, 0x20, 0x15)
TRAP = TEXT + 0x400


class CountingResolver(kernel_3ds.KernelProcessStateCallerResolver):
    """The real resolver, with a count of the restore calls the transaction makes."""

    type = 'CountingResolver'

    def __init__(self) -> None:
        super().__init__()
        self.restore_calls = 0

    def restore(self, snapshot):
        self.restore_calls += 1
        return super().restore(snapshot)


class RecordingRegistration(fs_service_3ds.CurrentCallerProgramRegistration):
    """The real registration policy with observable private state and call counts."""

    type = 'RecordingRegistration'
    owns_resolver_snapshot = True

    def __init__(self, resolver) -> None:
        super().__init__(resolver)
        self.restore_calls = 0
        self.snapshot_calls = 0
        self.completions = 0
        #: callable(uc) run INSIDE ``record_completion``.
        self.hook: Callable[[Any], None] | None = None
        self.raise_after_hook = False
        #: callable(plan, resolved) -> the replacement resolution dict.
        self.resolve_hook: Callable[[Any, dict], dict] | None = None
        #: A refusal produced WITHOUT calling the resolver at all (the exact
        #: shape of ``FailClosedFsClientRegistration``: no query, no state change).
        self.refuse_without_query: str | None = None

    def snapshot(self):
        self.snapshot_calls += 1
        base = super().snapshot()
        assert isinstance(base, tuple), 'the opaque base snapshot is not a tuple'
        return (*base, self.completions)

    #: When True the restore cannot be attested (returns None), as a broken
    #: replacement provider would.
    unattested_restore = False

    def restore(self, snapshot):
        self.restore_calls += 1
        if self.unattested_restore:
            return None
        if not (isinstance(snapshot, tuple) and len(snapshot) == 4):
            return False
        self.completions = snapshot[3]
        return super().restore(snapshot[:3])

    def resolve(self, plan):
        if self.refuse_without_query is not None:
            return {'ok': False, 'reason': self.refuse_without_query,
                    'detail': 'refused before any query was made'}
        resolved = super().resolve(plan)
        if self.resolve_hook is not None:
            return self.resolve_hook(plan, resolved)
        return resolved

    def record_completion(self) -> None:
        super().record_completion()
        self.completions += 1
        if self.hook is not None:
            self.hook(self.uc)
        if self.raise_after_hook:
            raise RuntimeError('injected provider completion failure')

    uc: Any = None  # bound by the scene

    def as_record(self) -> dict:
        record = super().as_record()
        record['completions'] = self.completions
        return record


class RecordMutatingRegistration(RecordingRegistration):
    """``as_record`` mutates the MODEL once (on its 3rd call) but returns the SAME dict."""

    type = 'RecordMutatingRegistration'

    def __init__(self, resolver) -> None:
        super().__init__(resolver)
        self.record_calls = 0
        self.fired = False
        self.mutate: Callable[[], None] | None = None

    def as_record(self) -> dict:
        self.record_calls += 1
        record = super().as_record()
        if self.record_calls >= 3 and self.mutate is not None and not self.fired:
            self.fired = True
            self.mutate()
        return record


class BrokenSnapshotRegistration(RecordingRegistration):
    """A provider whose opaque snapshot cannot be obtained (side effects included)."""

    type = 'BrokenSnapshotRegistration'

    def __init__(self, resolver) -> None:
        super().__init__(resolver)
        # Scene.plan() + request() + apply_transition() each run the read-only
        # `prepare` contract (2 snapshots); the 7th is the recovery capture.
        self.snapshots_allowed = 6

    def snapshot(self):
        if self.snapshots_allowed <= 0:
            self.completions += 7          # a real side effect, then the failure
            raise RuntimeError('injected opaque snapshot failure')
        self.snapshots_allowed -= 1
        self.snapshot_calls += 1
        base = fs_service_3ds.CurrentCallerProgramRegistration.snapshot(self)
        assert isinstance(base, tuple), 'the opaque base snapshot is not a tuple'
        return (*base, self.completions)

    def restore(self, snapshot):
        self.restore_calls += 1
        if not (isinstance(snapshot, tuple) and len(snapshot) == 4):
            return False
        self.completions = snapshot[3]
        return fs_service_3ds.CurrentCallerProgramRegistration.restore(
            self, snapshot[:3])


class Scene:
    """A real kernel + real Unicorn scene with ONE prepared 0x861 request."""

    def __init__(self, registration: RecordingRegistration) -> None:
        exheader = bytearray(boot.make_exheader(
            text=(TEXT, 1, 0x600), kernel_caps=boot.REAL_EXHEADER_KERNEL_CAPS))
        struct.pack_into('<Q', exheader, 0x200, PROGRAM_ID)
        exheader[0x20E], exheader[0x20F] = 0x34, 0x30
        exheader[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
        exheader = bytes(exheader)
        state = kernel_3ds.ProcessState.from_exheader(exheader)
        crs = boot.make_crs([(TEXT, 0x600, 0), (RODATA, 0x40, 1), (DATA, 0x160, 2)],
                            bss_size=0x60)
        body = bytes(0x3000)
        layout = code_boot.build_layout(
            body, code_boot.parse_exheader(exheader),
            cro.parse_cro('/fixture.crs', crs), None, state)
        self.kernel = kernel_3ds.Kernel3DS(
            'minimal-srv-connect', process_state=state, thread_context='kernel-tls',
            srv_protocol='app-notifications', service_handles=FS_PROFILE,
            threading='create-preempt-core0', fp_context='kernel-enabled-vfp',
            resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
            fs_user_init=PROFILE, fs_user_client_registration=registration)
        self.kernel.allocate_main_thread([])
        self.runner = code_boot.Runner(layout, body, 400, 64, 128, self.kernel,
                                       fp_context='none')
        self.runner.setup()
        self.uc = self.runner.uc
        self.registration = registration
        registration.uc = self.uc
        primary = self.kernel.thread_state
        manager = self.kernel.thread_manager
        handles = self.kernel.handles
        identity = self.kernel.process_identity
        state = self.kernel.process_state
        assert primary is not None
        assert manager is not None
        assert handles is not None
        assert identity is not None
        assert state is not None
        # REAL non-None component types: the captured locals were just asserted,
        # so no cast/ignore/getattr default is involved anywhere below.
        self.primary: kernel_3ds.ThreadState = primary
        self.manager: threading_3ds.ThreadManager = manager
        self.handles: kernel_3ds.HandleTable = handles
        self.identity: kernel_3ds.ProcessIdentity = identity
        self.state: kernel_3ds.ProcessState = state
        self.session = self._open_session()
        self.address = self.primary.slot_base + 0x80
        self.uc.mem_write(self.address,
                          b''.join(word.to_bytes(4, 'little') for word in REQUEST))
        self.primary.record_write(self.address, 16)
        start = TRAP - fs_registration_boot.WRAPPER_SVC_OFFSET * 4
        self.uc.mem_write(start, fs_registration_boot.WRAPPER_RAW)
        self.uc.mem_write(start + len(fs_registration_boot.WRAPPER_RAW),
                          fs_registration_boot.WRAPPER_LITERAL.to_bytes(4, 'little'))
        self.uc.reg_write(arm.UC_ARM_REG_PC, TRAP)
        self.uc.reg_write(arm.UC_ARM_REG_R0, self.session.handle)
        self.registry = self.kernel.service_registry.get(fs_service_3ds.SERVICE_NAME)
        self.cpu = fs_registration_boot._cpu(self.uc)

    def _open_session(self):
        entry = self.registry_of()
        assert entry is not None
        transport = entry.transport
        connection = transport.connect(self.kernel.owner_record(), 1, 1,
                                      self.identity.pid)
        assert connection['ok'], connection
        client = connection['client']
        self.handles.allocate('ClientSession', 1, 1, session=client)
        return client

    def registry_of(self):
        return self.kernel.service_registry.get(fs_service_3ds.SERVICE_NAME)

    @property
    def backend(self) -> kernel_3ds.FsUserBackend:
        entry = self.registry_of()
        assert entry is not None
        backend = entry.transport.server_backend
        assert isinstance(backend, kernel_3ds.FsUserBackend), (
            'the fs:USER transport did not carry the typed FsUserBackend')
        return backend

    @property
    def ref(self):
        return self.backend.handoff_refs[self.session.server_session.session_id]

    def plan(self):
        prepared = self.kernel.prepare_fs_user_registration(
            self.session, self._snapshot())
        assert prepared['ok'], prepared
        return prepared['plan']

    def _snapshot(self):
        base = self.address
        return srv_ipc.RequestSnapshot(
            base, kernel_3ds.IPC_COMMAND_BUFFER_SPAN,
            srv_ipc.IpcWord('header', 0, base, True, REQUEST[0]),
            (srv_ipc.IpcWord('normal', 0, base + 4, True, REQUEST[1]),),
            (srv_ipc.IpcWord('translate', 0, base + 8, True, REQUEST[2]),
             srv_ipc.IpcWord('translate', 1, base + 12, True, REQUEST[3])))

    def second_session(self):
        entry = self.registry_of()
        assert entry is not None
        connection = entry.transport.connect(
            self.kernel.owner_record(), 1, 1, self.identity.pid)
        assert connection['ok'], connection
        client = connection['client']
        self.handles.allocate('ClientSession', 1, 1, session=client)
        return client

    def execute(self) -> dict:
        """The REAL read-only hook proof, then the REAL deferred transaction."""
        plan = self.plan()
        answer = kernel_3ds.SyncRequestAnswer(True, session=self.session)
        answer.fs_user_registration = plan
        record = {}
        fs_registration_boot.request(self.runner, self.uc, TRAP,
                                     fs_registration_boot.SVC32_RAW, 'arm', 4,
                                     record, answer, self.session)
        pending = getattr(self.runner, '_pending_fs_user_registration', None)
        if pending is None:
            return {'ok': False, 'reason': record.get('reason'),
                    'transaction_committed': False, 'request_refused': True}
        return fs_registration_boot.apply_transition(self.runner, self.uc)


def scene(registration: RecordingRegistration | None = None
          ) -> tuple[Scene, RecordingRegistration]:
    registration = registration or RecordingRegistration(CountingResolver())
    built = Scene(registration)
    return built, registration


def _result(scene_obj: Scene, registration: RecordingRegistration) -> dict:
    outcome = scene_obj.execute()
    outcome['registration_restore_calls'] = registration.restore_calls
    #: The resolver object's OWN counter: a top-provider restore that owns its
    #: resolver increments it exactly once (nested); the transaction's own
    #: ``resolver_restore_calls`` stays 0, so a double restore would show 2.
    #: Narrowed HERE (not on the helper): any ``CallerProgramResolver`` remains
    #: injectable, only this counter access needs the counting implementation.
    resolver = registration.resolver
    assert isinstance(resolver, CountingResolver), (
        'the resolver-object counter only exists on the counting resolver')
    outcome['resolver_object_restore_calls'] = resolver.restore_calls
    outcome['resolver_restore_calls'] = outcome.get('resolver_restore_calls', 0)
    outcome['registration_snapshot_calls'] = registration.snapshot_calls
    return outcome


class BoundaryTests(unittest.TestCase):
    def test_a_completion_tampering_the_result_word_is_caught_and_rolled_back(self):
        built, registration = scene()
        base = built.address

        def hook(uc):
            uc.mem_write(base + 4, (0xDEADBEEF).to_bytes(4, 'little'))

        registration.hook = hook
        registration.raise_after_hook = False
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIsNone(built.ref.program_id)
        self.assertEqual(bytes(built.uc.mem_read(base, 8)),
                         b''.join(word.to_bytes(4, 'little') for word in REQUEST[:2]),
                         'the tampered reply bytes must be restored')

    def test_a_completion_tampering_the_header_word_is_caught_and_rolled_back(self):
        built, registration = scene()
        base = built.address

        def hook(uc):
            uc.mem_write(base, (0x08610041).to_bytes(4, 'little'))

        registration.hook = hook
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(bytes(built.uc.mem_read(base, 4)),
                         (0x08610042).to_bytes(4, 'little'))

    def test_a_completion_writing_outside_the_reply_is_caught_and_rolled_back(self):
        built, registration = scene()
        unselected = built.primary.page_start + 0x200 + 0x40

        def hook(uc):
            uc.mem_write(unselected, b'\xAA\xBB\xCC\xDD')

        registration.hook = hook
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(bytes(built.uc.mem_read(unselected, 4)), b'\x00\x00\x00\x00')


class GraphRecoveryTests(unittest.TestCase):
    def test_b_other_refs_process_state_handler_and_backend_are_restored(self):
        built, registration = scene()
        second = built.second_session()
        second_ref = built.backend.handoff_refs[second.server_session.session_id]
        handler = built.backend.fs_user_handler
        filesystem = built.backend.filesystem_session_backend
        saved_program_id = built.state.program_id

        def hook(uc):
            second_ref.program_id = 0x9999
            second_ref.initialized = True
            # DELIBERATE invalid-typed state injection: the model slot is
            # ``str | None`` and the fault must be a non-None value; setattr keeps
            # the mismatch visible instead of widening the production annotation.
            setattr(second_ref, 'sdk_version', 0x0B0500C8)
            built.state.program_id = 0x4000000000009
            built.backend.fs_user_handler = fs_service_3ds.handler_for(None)
            built.backend.filesystem_session_backend = object()
            built.manager.contexts[0] = b'not-the-real-context'

        registration.hook = hook
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIsNone(second_ref.program_id)
        self.assertIsNone(second_ref.initialized)
        self.assertIsNone(second_ref.sdk_version)
        self.assertEqual(built.state.program_id, saved_program_id)
        self.assertIs(built.backend.fs_user_handler, handler)
        self.assertIs(built.backend.filesystem_session_backend, filesystem)
        self.assertNotEqual(built.manager.contexts.get(0),
                            b'not-the-real-context')

    def test_b_equal_valued_clone_of_a_peer_root_is_detected(self):
        built, registration = scene()
        original_ref = built.ref
        cloned: list = []

        def hook(uc):
            # A REAL equal-valued clone: same pair/state, different object.  The
            # earlier round passed the client session into ``port_name`` (a str
            # parameter), so that object was NOT an equal-valued clone and its old
            # pass is not an identity proof - kept on record as a test design
            # defect, not as evidence.
            clone = copy.copy(original_ref)
            assert clone is not original_ref
            assert clone.server_session is original_ref.server_session
            assert clone.as_record() == original_ref.as_record()
            cloned.append(clone)
            built.backend.handoff_refs[
                built.session.server_session.session_id] = clone

        registration.hook = hook
        outcome = _result(built, registration)
        self.assertEqual(len(cloned), 1)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIs(built.ref, original_ref,
                      'the typed ref map is restored by IDENTITY, not the clone')
        self.assertIsNone(original_ref.program_id)


class CpuRecoveryTests(unittest.TestCase):
    def test_c_full_cpu_cp15_vfp_and_spsr_pollution_is_restored(self):
        built, registration = scene()
        uc = built.uc

        def hook(engine):
            engine.reg_write(arm.UC_ARM_REG_R7, 0xDEAD0001)
            engine.reg_write(arm.UC_ARM_REG_R11, 0xDEAD0002)
            engine.reg_write(arm.UC_ARM_REG_D5, 0x1122334455667788)
            engine.reg_write(arm.UC_ARM_REG_FPSCR, 0x00000123)
            engine.cpr_write(15, 0, 1, 0, 2, 0, False, 0x00F00000)
            engine.cpr_write(15, 0, 13, 0, 2, 0, False, 0xBEEF0000)
            engine.reg_write(arm.UC_ARM_REG_SPSR, 0x00000010)

        registration.hook = hook
        registration.raise_after_hook = True
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIs(outcome.get('cpu_restored'), True, outcome)
        monitor = outcome.get('monitor') or {}
        self.assertIs(monitor.get('context_restore_attempted'), True)
        self.assertIs(monitor.get('trusted'), False,
                      'the exclusive monitor trust is READ BACK from the model')
        self.assertIs(monitor.get('trust_revoked'), True)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_R7), built.cpu['gpr']['r7'])
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_D5), built.cpu['d0_d15'][5])
        self.assertEqual(uc.cpr_read(15, 0, 1, 0, 2, 0, False), built.cpu['cpacr'])
        self.assertIsNone(built.ref.program_id)


class ProgramIdTests(unittest.TestCase):
    def _wrong_id(self, plan, resolved):
        return {'ok': True, 'pid': resolved['pid'], 'program_id': 0x4000000000002}

    def test_d_wrong_nonzero_u64_id_is_refused_and_restored(self):
        built, registration = scene()
        registration.resolve_hook = self._wrong_id
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIsNone(built.ref.program_id)
        self.assertEqual(bytes(built.uc.mem_read(built.address, 8)),
                         b''.join(word.to_bytes(4, 'little')
                                  for word in REQUEST[:2]))

    def test_d_bool_none_and_unknown_ids_are_refused(self):
        for bad in (True, None, '0x4000000000001', 0, -1):
            built, registration = scene()

            def hook(plan, resolved, bad=bad):
                return {'ok': True, 'pid': resolved['pid'], 'program_id': bad}

            registration.resolve_hook = hook
            outcome = _result(built, registration)
            self.assertIs(outcome.get('transaction_committed'), False, (bad, outcome))
            self.assertIsNone(built.ref.program_id, (bad, outcome))

    def test_d_mutating_query_source_state_is_refused_and_restored(self):
        built, registration = scene()
        saved = built.state.program_id

        def hook(plan, resolved):
            built.state.program_id = 0x4000000000002
            return {'ok': True, 'pid': resolved['pid'],
                    'program_id': 0x4000000000002}

        registration.resolve_hook = hook
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIsNone(built.ref.program_id)
        self.assertEqual(built.state.program_id, saved)


class RefusalTests(unittest.TestCase):
    def test_e_pure_refusal_performs_zero_restore_calls(self):
        built, registration = scene()
        # A GENUINELY pure refusal: the provider was never asked, so neither its
        # opaque state nor its public record can have moved.
        registration.refuse_without_query = 'injected_caller_refusal'
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(outcome['registration_restore_calls'], 0)
        self.assertEqual(outcome['resolver_object_restore_calls'], 0)
        self.assertEqual(outcome['resolver_restore_calls'], 0)
        self.assertGreaterEqual(outcome['registration_snapshot_calls'], 1)
        self.assertIs(outcome.get('boundary_unchanged'), True, outcome)
        self.assertIs(outcome.get('roots_unchanged'), True, outcome)
        self.assertIsNone(built.ref.program_id)

    def test_e_hidden_provider_mutation_restores_exactly_once(self):
        built, registration = scene()
        second = built.second_session()
        second_ref = built.backend.handoff_refs[second.server_session.session_id]

        def refuse(plan, resolved):
            second_ref.program_id = 0x9999
            # DELIBERATE invalid-typed state injection (see the other row): the
            # slot is ``str | None``, the fault is a non-None int on purpose.
            setattr(second_ref, 'sdk_version', 0x0B0500C8)
            registration.completions += 4
            return {'ok': False, 'reason': 'injected_caller_refusal',
                    'detail': 'a hidden side effect happened first'}

        registration.resolve_hook = refuse
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(outcome['registration_restore_calls'], 1,
                         'the top provider is restored exactly once')
        self.assertEqual(outcome['resolver_restore_calls'], 0,
                         'the transaction never restores the owned resolver twice')
        self.assertEqual(outcome['resolver_object_restore_calls'], 1,
                         'the nested resolver restore happens inside the ONE call')
        self.assertEqual(registration.completions, 0)
        self.assertIsNone(second_ref.program_id)
        self.assertIsNone(second_ref.sdk_version)

    def test_e_unobtainable_snapshot_is_an_honest_none(self):
        registration = BrokenSnapshotRegistration(CountingResolver())
        # A provider snapshot that cannot be obtained is only a problem when the
        # transaction really has to roll back; the completion then also fails.
        registration.raise_after_hook = True
        built = Scene(registration)
        outcome = _result(built, registration)
        self.assertIsNone(outcome.get('transaction_committed'), outcome)
        self.assertIs(outcome.get('restoration_confirmed'), False, outcome)
        self.assertIsNone(built.ref.program_id)
        self.assertEqual(outcome['registration_restore_calls'], 0)
        self.assertEqual(outcome.get('reason'),
                         'fs_user_registration_transaction_rollback_failed')
        self.assertTrue(any('provider_snapshot' in item
                            for item in outcome.get('capture_errors') or ()),
                        outcome.get('capture_errors'))
        # the transaction itself never started: the MODEL is still exactly pre
        self.assertIsNone(built.backend.handoff_refs[
            built.session.server_session.session_id].program_id)

    def test_e_provider_restore_that_cannot_be_attested_is_none(self):
        built, registration = scene()
        second = built.second_session()
        second_ref = built.backend.handoff_refs[second.server_session.session_id]

        def refuse(plan, resolved):
            second_ref.program_id = 0x9999
            return {'ok': False, 'reason': 'injected_caller_refusal',
                    'detail': 'a hidden model side effect happened first'}

        registration.resolve_hook = refuse
        registration.unattested_restore = True
        outcome = _result(built, registration)
        self.assertIsNone(outcome.get('transaction_committed'), outcome)
        self.assertIs(outcome.get('restoration_confirmed'), False, outcome)
        self.assertIsNone(outcome.get('provider_restored'))
        self.assertIsNone(second_ref.program_id,
                          'the model itself is still restored')


class ReviewV2Tests(unittest.TestCase):
    """The three defects an independent read of the fixed transaction found."""

    def test_review_v2_failed_context_restore_still_restores_every_register(self):
        built, registration = scene()
        pre, uc = built.cpu, built.uc

        def hook(engine):
            engine.reg_write(arm.UC_ARM_REG_R7, 0xDEAD0001)
            engine.reg_write(arm.UC_ARM_REG_R11, 0xDEAD0002)
            engine.reg_write(arm.UC_ARM_REG_LR, 0xDEAD0003)
            engine.reg_write(arm.UC_ARM_REG_SP, pre['gpr']['sp'] + 0x40)
            engine.reg_write(arm.UC_ARM_REG_PC, 0x1234)
            engine.reg_write(arm.UC_ARM_REG_D3, 0x1122334455667788)
            engine.reg_write(arm.UC_ARM_REG_FPSCR, 0x00000123)
            engine.cpr_write(15, 0, 1, 0, 2, 0, False, 0x00F00000)
            engine.cpr_write(15, 0, 13, 0, 2, 0, False, 0xBEEF0000)
            engine.reg_write(arm.UC_ARM_REG_SPSR, 0x00000010)
            engine.reg_write(arm.UC_ARM_REG_CPSR, pre['gpr']['cpsr'] ^ 0xF0000000)

        registration.hook = hook
        registration.raise_after_hook = True
        from unicorn.unicorn import UcError
        with mock.patch.object(uc, 'context_restore', side_effect=UcError(7)):
            outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIs(outcome.get('cpu_restored'), True, outcome)
        self.assertEqual(outcome.get('cpu_state'), 'verified_after_partial_restore')
        monitor = outcome.get('monitor') or {}
        self.assertIs(monitor.get('context_restore_attempted'), True)
        self.assertTrue(any('context_restore' in item for item in
                            monitor.get('register_restore_errors') or ()), monitor)
        # EVERY register is really back, not just R0/PC/SPSR.
        for name, register in fs_registration_boot.GPR_REGISTERS:
            self.assertEqual(uc.reg_read(register), pre['gpr'][name], name)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_D3), pre['d0_d15'][3])
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_FPSCR), pre['fpscr'])
        self.assertEqual(uc.cpr_read(15, 0, 13, 0, 2, 0, False), pre['tpidrurw'])
        self.assertEqual(uc.cpr_read(15, 0, 1, 0, 2, 0, False), pre['cpacr'])
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_SPSR), pre['spsr'])

    def test_review_v2_unwritable_vfp_register_is_honestly_partial(self):
        from unicorn.unicorn import UcError
        built, registration = scene()
        uc = built.uc
        real_write = uc.reg_write

        def refusing_write(register, value):
            if register == arm.UC_ARM_REG_FPSID:
                raise RuntimeError('injected read-only FPSID write refusal')
            return real_write(register, value)

        registration.hook = lambda engine: engine.reg_write(arm.UC_ARM_REG_R7, 1)
        registration.raise_after_hook = True
        with (mock.patch.object(uc, 'context_restore', side_effect=UcError(7)),
              mock.patch.object(uc, 'reg_write', side_effect=refusing_write)):
            outcome = _result(built, registration)
        monitor = outcome.get('monitor') or {}
        self.assertIs(outcome.get('cpu_restored'), True, outcome)
        self.assertEqual(outcome.get('cpu_state'), 'verified_after_partial_restore')
        self.assertTrue(any('FPSID' in item for item in
                            monitor.get('register_restore_errors') or ()), monitor)
        self.assertIs(monitor.get('verified_full_state'), True)

    def test_review_v2_polluted_unwritable_register_is_not_a_full_restore(self):
        from unicorn.unicorn import UcError
        built, registration = scene()
        pre, uc = built.cpu, built.uc

        real_write = uc.reg_write

        def ignoring_write(register, value):
            if register == arm.UC_ARM_REG_FPSID:
                return None  # silently ignored, exactly like a read-only register
            return real_write(register, value)

        # The pollution uses the REAL bound method: the instance attribute is the
        # patched one below, and routing the pollution through it would swallow it.
        registration.hook = lambda engine: real_write(
            arm.UC_ARM_REG_FPSID, pre['fpsid'] ^ 0x1)
        registration.raise_after_hook = True
        with (mock.patch.object(uc, 'context_restore', side_effect=UcError(7)),
              mock.patch.object(uc, 'reg_write', side_effect=ignoring_write)):
            outcome = _result(built, registration)
        self.assertIs(outcome.get('cpu_restored'), False, outcome)
        self.assertIsNone(outcome.get('transaction_committed'), outcome)
        self.assertEqual(outcome.get('cpu_state'), 'restore_failed')

    def test_review_v2_cpu_unchanged_graph_recovery_revokes_real_monitor_trust(self):
        built, registration = scene()
        manager = built.manager
        manager.exclusive = {'thread_id': manager.current_id, 'generation': 0,
                             'trusted': True,
                             'reason': 'fixture: a completed native LDREX',
                             'backend_monitor_clear_verified': True}
        second = built.second_session()
        second_ref = built.backend.handoff_refs[second.server_session.session_id]
        base = built.address

        def hook(uc):
            second_ref.program_id = 0x9999          # graph side effect only
            uc.mem_write(base + 0x20, b'\xAA')      # a TLS byte outside the reply

        registration.hook = hook
        registration.raise_after_hook = True
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIs(outcome.get('cpu_restored'), True, outcome)
        monitor = outcome.get('monitor') or {}
        self.assertIs(monitor.get('graph_recovery_attempted'), True)
        self.assertIs(monitor.get('context_restore_attempted'), False,
                      'the CPU never changed, so no context restore is faked')
        self.assertIs(monitor.get('trusted'), False,
                      'the trust is READ BACK from the live model')
        self.assertIs(monitor.get('trust_revoked'), True)
        self.assertIs(manager.exclusive.get('trusted'), False)
        self.assertIsNone(second_ref.program_id)
        self.assertEqual(bytes(built.uc.mem_read(base + 0x20, 1)), b'\x00')

    def test_review_v2_provider_public_state_only_refusal_restores_once(self):
        built, registration = scene()

        def refuse_after_query(plan, resolved):
            return {'ok': False, 'reason': 'injected_caller_refusal',
                    'detail': 'the query completed but the registration is refused'}

        registration.resolve_hook = refuse_after_query
        before = registration.as_record()
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(outcome['registration_restore_calls'], 1)
        self.assertEqual(outcome['resolver_restore_calls'], 0,
                         'the owned resolver is never restored a second time')
        self.assertEqual(outcome['resolver_object_restore_calls'], 1)
        self.assertEqual(registration.as_record(), before,
                         'the public provider/resolver state is restored exactly')
        unchanged = outcome.get('refusal_unchanged') or {}
        self.assertIs(unchanged.get('provider_state_unchanged'), False, outcome)


class ReviewV3Tests(unittest.TestCase):
    """The two tail holes of the second read: last-read ordering and the monitor."""

    def test_review_v3_mutating_public_record_cannot_escape_the_last_read(self):
        provider = RecordMutatingRegistration(CountingResolver())
        built = Scene(provider)
        registration = provider
        base = built.address
        registration.mutate = lambda: built.uc.mem_write(base + 0x20, b'\xAA')
        registration.refuse_without_query = 'injected_caller_refusal'
        outcome = _result(built, registration)
        # The provider's public record read really ran after the first model read
        # (the mutation fired), and the protected recovery reads it once more.
        self.assertGreaterEqual(registration.record_calls, 3,
                                'the provider-record read never ran')
        self.assertIs(registration.fired, True, 'the mutating record call never fired')
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(outcome['registration_restore_calls'], 1)
        self.assertEqual(bytes(built.uc.mem_read(base + 0x20, 1)), b'\x00')

    def test_review_v3_monitor_only_mutation_on_refusal_is_detected_and_revoked(self):
        built, registration = scene()
        manager = built.manager
        manager.exclusive = {'thread_id': manager.current_id, 'generation': 0,
                             'trusted': False, 'reason': 'fixture: born untrusted',
                             'backend_monitor_clear_verified': False}

        def refuse(plan, resolved):
            manager.exclusive['trusted'] = True  # the ONLY change: false -> true
            return {'ok': False, 'reason': 'injected_caller_refusal',
                    'detail': 'the monitor was flipped and nothing else'}

        registration.resolve_hook = refuse
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        monitor = outcome.get('monitor') or {}
        self.assertIs(monitor.get('trusted'), False,
                      'the trust is the value READ BACK after the revocation')
        self.assertIs(monitor.get('trust_revoked'), True)
        self.assertIs(monitor.get('expected_matches'), True, monitor)
        self.assertIs(manager.exclusive.get('trusted'), False)
        self.assertEqual(manager.exclusive_generation, 1,
                         'exactly ONE known revocation from the restored pre monitor')
        self.assertIsNone(manager.exclusive_pending)

    def test_review_v3_monitor_only_mutation_on_the_success_path_is_caught(self):
        built, registration = scene()
        manager = built.manager
        manager.exclusive = {'thread_id': manager.current_id, 'generation': 0,
                             'trusted': False, 'reason': 'fixture: born untrusted',
                             'backend_monitor_clear_verified': False}
        registration.hook = lambda uc: manager.exclusive.__setitem__('trusted', True)
        outcome = _result(built, registration)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIsNone(built.ref.program_id,
                          'the ONE program_id write is rolled back, not committed')
        self.assertIs(manager.exclusive.get('trusted'), False)
        self.assertEqual(manager.exclusive_generation, 1)


class UnexpectedApplyErrorTests(unittest.TestCase):
    """The SDK apply's UNEXPECTED-error exit: unknown state and a bounded text.

    The negative injection is at the ``fs_registration_boot.apply_transition``
    boundary, so the REAL ``thread_boot`` registration branch's ``except`` runs
    over a real guest scene (real kernel/ThreadManager/Uc; no ``Runner.run`` mock,
    no skipped guest instruction, no svc/result/native patch).
    """

    def _run(self, error):
        with tempfile.TemporaryDirectory() as td:
            with mock.patch.object(fs_registration_boot, 'apply_transition',
                                   side_effect=error):
                return cli.run_cli(Path(td))

    def _assert_unknown(self, result) -> dict:
        self.assertIn('tool error', result['stdout'])
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        report = result['report']
        assert report is not None
        execution = report['execution']
        self.assertEqual(execution['stop_category'],
                         'fs_user_registration_transaction_unexpected_failure')
        detail = execution['stop_detail']
        self.assertIs(detail.get('terminal'), True)
        for key in ('transaction_committed', 'restoration_confirmed', 'reply_sent',
                    'native_witness'):
            self.assertIsNone(detail.get(key), key)
        self.assertIsNone(report.get('fs_user_registration'),
                          'no committed 0x861 family may be reported')
        pending = result['runner']._pending_fs_user_registration
        self.assertIsNone(pending['rec']['reply_sent'],
                          'the stale pre-apply Svc entry is not left at False')
        self.assertEqual(pending['rec']['reply_state'],
                         'unknown_after_unexpected_apply_failure')
        self.assertLessEqual(len(json.dumps(detail['error']).encode()), 400)
        return detail

    def test_hostile_str_that_raises_cannot_escape_the_stop(self):
        class Hostile(RuntimeError):
            calls = 0

            def __str__(self):
                type(self).calls += 1
                raise RuntimeError('hostile __str__ must not escape')

        detail = self._assert_unknown(self._run(Hostile()))
        self.assertEqual(Hostile.calls, 1)
        self.assertEqual(detail['error'], 'error_text_unavailable')

    def test_huge_unicode_quotes_and_newlines_are_bounded_to_400_json_bytes(self):
        text = ('漢' * 5000) + '"\\\n\t\x00' + ('x' * 5000)
        detail = self._assert_unknown(self._run(RuntimeError(text)))
        self.assertLessEqual(len(json.dumps(detail['error']).encode()), 400)
        self.assertTrue(detail['error'].endswith('...'))


class HappyPathTests(unittest.TestCase):
    def test_the_real_transaction_still_commits_with_the_frozen_program_id(self):
        built, registration = scene()
        outcome = built.execute()
        self.assertIs(outcome.get('ok'), True, outcome)
        self.assertIs(outcome.get('transaction_committed'), True, outcome)
        self.assertEqual(built.ref.program_id, PROGRAM_ID)
        self.assertEqual(bytes(built.uc.mem_read(built.address, 8)).hex(), REPLY_HEX)
        self.assertEqual(registration.completions, 1)
        self.assertEqual(built.state.program_id, PROGRAM_ID)
        self.assertIsNone(built.ref.initialized)
        self.assertIsNone(built.ref.sdk_version)
        self.assertEqual(built.session.server_session.bound_pid, 0xFFFFFFFF)


if __name__ == '__main__':
    unittest.main()
