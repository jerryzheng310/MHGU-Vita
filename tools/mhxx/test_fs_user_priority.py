"""fs:USER ``SetPriority`` (0x862): the ONE shared FS-service-object priority.

Everything here drives the REAL :class:`kernel_3ds.Kernel3DS` object graph (the
real registered SM entry, the real ClientSession/ServerSession pairs, the real
handle table, the real ``ProcessState`` from the real exheader) and - for the
transaction rows - the real Unicorn engine mapped by the real
``code_boot.Runner.setup``, exactly like the accepted 0x861 hardening matrix.

What the model promises (and these tests pin):

  * the priority is the FS SERVICE OBJECT field of azahar ``fs_user.h:770``
    (``u32 priority = -1``): ONE value shared by every session of the ONE
    backend, never a ClientSlot field, never a thread/scheduler priority and
    never an archive priority;
  * the model starts at an explicit UNKNOWN ``None``: the source constructor
    sentinel ``0xFFFFFFFF`` is NEVER adopted and ``0`` is NEVER seeded;
  * the ONE source-backed operation is the exact ``u32`` zero
    (``fs_user.cpp:1106-1115``); the independent expectation is frozen in the
    typed plan and the controller's own answer is never trusted;
  * the reply is byte-identical to the request, so the write is proven by the
    mem_write readback + the kernel-write ledger entry + the model delta;
  * getter 0x863, other values, other descriptors/extra words and unknown bytes
    stay refused with no reply and no Result;
  * no SDK version / ProgramResolver / known program id is required by the
    pinned handler, so a run with ``--fs-user-init none`` still answers 0x862.
"""
from __future__ import annotations

import copy
import struct
import tempfile
import unittest
from pathlib import Path
from typing import Any, Callable

import code_boot
import cro
import fs_priority_boot
import fs_service_3ds
import kernel_3ds
import resource_3ds
import srv_ipc
import threading_3ds
from unicorn import arm_const as arm

import test_code_boot as boot
import test_ndm_service as fixture
from test_fs_user_service import EXHEADER, FS_PROFILE, backend, close_handle, entry
from test_fs_user_service import open_session

TEXT, RODATA, DATA = fixture.TEXT, fixture.RODATA, fixture.DATA
PROGRAM_ID = 0x0004000000000001
TRUSTED_PID = 0x10
REQUEST = (0x08620040, 0x00000000)
REQUEST_HEX = '4000620800000000'
TRAP = TEXT + 0x400
SET_ZERO = fs_service_3ds.FS_USER_PRIORITY_SET_ZERO


# ---------------------------------------------------------------------------
# fixtures
# ---------------------------------------------------------------------------
def make_kernel(*, priority: str = SET_ZERO, fs_user_init: str = 'none',
                controller=None, registration=None,
                service_handles: str = FS_PROFILE,
                threading: str = 'create-preempt-core0') -> kernel_3ds.Kernel3DS:
    kernel = kernel_3ds.Kernel3DS(
        'minimal-srv-connect',
        process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
        thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
        srv_protocol='app-notifications', service_handles=service_handles,
        threading=threading,
        resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
        fs_user_init=fs_user_init,
        fs_user_client_registration=registration,
        fs_user_priority=priority,
        fs_user_priority_controller=controller)
    kernel.allocate_main_thread([])
    return kernel


def snapshot(kernel: kernel_3ds.Kernel3DS, words=REQUEST,
             known=(True, True, True, True), translate=()):
    """The real command-buffer snapshot of one 0x862 request."""
    assert kernel.thread_state is not None
    base = kernel.thread_state.slot_base + kernel_3ds.IPC_COMMAND_BUFFER_OFFSET
    return srv_ipc.RequestSnapshot(
        base, kernel_3ds.IPC_COMMAND_BUFFER_SPAN,
        srv_ipc.IpcWord('header', 0, base, known[0], words[0]),
        (srv_ipc.IpcWord('normal', 0, base + 4, known[1], words[1]),),
        tuple(srv_ipc.IpcWord('translate', index, base + 8 + index * 4,
                              known[2], value)
              for index, value in enumerate(translate)))


class TinyController(fs_service_3ds.SourceZeroFsUserPriority):
    """A replaceable controller with a DIFFERENT nested opaque snapshot.

    It is deliberately NOT an instance of any concrete provider the model
    special-cases: the transaction only ever calls the public protocol methods
    (``available``/``supports``/``prepare``/``expected_priority``/``apply``/
    ``snapshot``/``same_state``/``restore``/``record_completion``/``as_record``).
    """

    type = 'TinyController'

    #: Bound by a scene that wants to pollute the CPU inside the transaction.
    uc: Any = None

    def __init__(self) -> None:
        super().__init__()
        self.nested: dict = {'opaque': [1, 2, {'v': None}]}
        self.snapshots = 0
        self.restores = 0
        self.applies = 0
        self.prepares = 0
        self.record_calls = 0
        self.apply_hook: Callable[[Any], None] | None = None
        self.prepare_hook: Callable[[Any], None] | None = None
        self.record_hook: Callable[[Any], None] | None = None
        self.raise_on_restore = False
        self.unattested_restore = False
        self.skip_write = False
        self.write_value: int = fs_service_3ds.SET_PRIORITY_ZERO
        self.refuse_from_call: int | None = None
        self.completion_hook: Callable[[Any], None] | None = None

    def prepare(self, plan) -> dict:
        self.prepares += 1
        if self.prepare_hook is not None:
            self.prepare_hook(plan)
        if self.refuse_from_call is not None and self.prepares >= self.refuse_from_call:
            return {'ok': False, 'reason': 'fs_user_priority_controller_refused',
                    'detail': 'the scene refuses before any write'}
        return super().prepare(plan)

    def apply(self, plan) -> dict:
        self.applies += 1
        if self.apply_hook is not None:
            self.apply_hook(plan)
        if self.skip_write:
            return {'ok': True, 'previous': self.owner.fs_user_priority,
                    'written': plan.expected_priority,
                    'readback': self.owner.fs_user_priority, 'host_writes': 1}
        previous = self.owner.fs_user_priority
        self.owner.fs_user_priority = self.write_value
        self.owner.priority_writes += 1
        self.writes += 1
        self.nested['opaque'][2]['v'] = self.writes
        return {'ok': True, 'previous': previous, 'written': self.write_value,
                'readback': self.owner.fs_user_priority, 'host_writes': 1}

    def snapshot(self):
        self.snapshots += 1
        base = fs_service_3ds.SourceZeroFsUserPriority.snapshot(self)
        return {'opaque': True, 'base': base, 'nested': copy.deepcopy(self.nested)}

    def same_state(self, before, after) -> bool:
        try:
            return bool(before == after)
        except Exception:  # noqa: BLE001
            return False

    def restore(self, snapshot) -> bool | None:
        self.restores += 1
        if self.raise_on_restore:
            raise RuntimeError('injected restore failure')
        if self.unattested_restore:
            return None
        if not isinstance(snapshot, dict):
            return False
        self.nested = copy.deepcopy(snapshot['nested'])
        if not isinstance(snapshot['base'], tuple):
            return False
        return fs_service_3ds.SourceZeroFsUserPriority.restore(self, snapshot['base'])

    def record_completion(self) -> None:
        self.owner.priority_writes += 0  # the completion itself writes nothing
        if self.completion_hook is not None:
            self.completion_hook(self)

    def as_record(self) -> dict:
        self.record_calls += 1
        if self.record_hook is not None:
            self.record_hook(self)
        return super().as_record()


class MutableRegistration(fs_service_3ds.CurrentCallerProgramRegistration):
    """The real 0x861 provider, with an injectable side effect + counters."""

    type = 'MutableRegistration'

    def __init__(self, resolver) -> None:
        super().__init__(resolver)
        self.hook: Callable[[Any], None] | None = None
        self.restores = 0

    def snapshot(self):
        base = super().snapshot()
        return (base, self.hook is not None)

    def restore(self, snapshot):
        self.restores += 1
        if not (isinstance(snapshot, tuple) and len(snapshot) == 2):
            return False
        return super().restore(snapshot[0])

    def as_record(self) -> dict:
        record = super().as_record()
        if self.hook is not None:
            record['hook'] = True
        return record


# ---------------------------------------------------------------------------
# A. pure validator
# ---------------------------------------------------------------------------
class ValidatorTests(unittest.TestCase):
    def setUp(self) -> None:
        self.kernel = make_kernel()

    def test_exact_u32_zero_request_is_accepted(self):
        checked = fs_service_3ds.validate_set_priority(snapshot(self.kernel))
        self.assertTrue(checked['ok'], checked)
        self.assertEqual(checked['priority'], 0)
        self.assertEqual(checked['words'], REQUEST)
        self.assertEqual(checked['declared_span_bytes'], 8)
        self.assertTrue(checked['request_equals_reply_bytes'])
        self.assertFalse(checked['reply_sent'])
        self.assertFalse(checked['guest_state_changed'])

    def test_other_u32_values_are_refused(self):
        for value in (1, 2, 0xFFFFFFFF, 0x80000000):
            checked = fs_service_3ds.validate_set_priority(
                snapshot(self.kernel, (0x08620040, value)))
            self.assertFalse(checked['ok'], value)
            self.assertEqual(checked['reason'], 'fs_user_priority_value_unsupported')
            self.assertFalse(checked['reply_sent'])

    def test_bool_is_not_a_legal_int_word(self):
        checked = fs_service_3ds.validate_set_priority(snapshot(self.kernel))
        self.assertTrue(checked['ok'])
        forged = snapshot(self.kernel)
        object.__setattr__(forged.normal_words[0], 'value', False)
        refused = fs_service_3ds.validate_set_priority(forged)
        self.assertFalse(refused['ok'])
        self.assertEqual(refused['reason'],
                         'fs_user_priority_request_not_fully_guest_known')

    def test_other_headers_descriptors_and_extra_words_are_refused(self):
        for header in (0x08610042, 0x08630040, 0x08620042, 0x08010040):
            refused = fs_service_3ds.validate_set_priority(
                snapshot(self.kernel, (header, 0)))
            self.assertFalse(refused['ok'], hex(header))
            self.assertEqual(refused['reason'],
                             'fs_user_priority_header_unsupported')
        refused = fs_service_3ds.validate_set_priority(
            snapshot(self.kernel, translate=(0x20,)))
        self.assertFalse(refused['ok'])
        self.assertEqual(refused['reason'],
                         'fs_user_priority_parameter_count_unsupported')

    def test_partially_known_eight_bytes_are_refused(self):
        for known in ((True, False, True, True), (False, True, True, True)):
            refused = fs_service_3ds.validate_set_priority(
                snapshot(self.kernel, known=known))
            self.assertFalse(refused['ok'], known)
            self.assertEqual(refused['reason'],
                             'fs_user_priority_request_not_fully_guest_known')

    def test_missing_snapshot_is_refused(self):
        refused = fs_service_3ds.validate_set_priority(None)
        self.assertFalse(refused['ok'])
        self.assertEqual(refused['reason'], 'fs_user_priority_missing_request')


# ---------------------------------------------------------------------------
# B. typed plan / profiles
# ---------------------------------------------------------------------------
class PlanTests(unittest.TestCase):
    def test_plan_is_built_read_only_and_carries_the_frozen_expectation(self):
        kernel = make_kernel()
        session = open_session(kernel)
        served = backend(kernel)
        prepared = kernel.prepare_fs_user_priority(session, snapshot(kernel))
        self.assertTrue(prepared['ok'], prepared)
        plan = prepared['plan']
        self.assertIs(type(plan), kernel_3ds.FsUserPriorityPlan)
        self.assertTrue(fs_priority_boot.is_priority_plan(kernel, plan))
        self.assertEqual(plan.expected_priority, 0)
        self.assertEqual(plan.request_bytes.hex(), REQUEST_HEX)
        self.assertIs(plan.controller, served.priority_controller)
        self.assertIs(plan.ref, served.handoff_refs[session.server_session.session_id])
        # READ-ONLY: nothing was written and no counter moved.
        self.assertIsNone(served.fs_user_priority)
        self.assertEqual(served.priority_writes, 0)
        self.assertEqual(served.rpc_received, 0)
        self.assertEqual(served.replies_sent, 0)

    def test_sdk_profile_absent_does_not_affect_set_priority(self):
        kernel = make_kernel(fs_user_init='none')
        self.assertEqual(kernel.fs_user_init, 'none')
        session = open_session(kernel)
        prepared = kernel.prepare_fs_user_priority(session, snapshot(kernel))
        self.assertTrue(prepared['ok'], prepared)
        self.assertEqual(prepared['plan'].expected_priority, 0)

    def test_disabled_profile_refuses(self):
        kernel = make_kernel(priority='none')
        session = open_session(kernel)
        prepared = kernel.prepare_fs_user_priority(session, snapshot(kernel))
        self.assertFalse(prepared['ok'])
        self.assertEqual(prepared['reason'], 'fs_user_priority_profile_disabled')

    def test_unowned_session_is_refused(self):
        kernel = make_kernel()
        other = make_kernel()
        session = open_session(other)
        prepared = kernel.prepare_fs_user_priority(session, snapshot(kernel))
        self.assertFalse(prepared['ok'])
        self.assertEqual(prepared['reason'],
                         'fs_user_priority_untrusted_call_context')

    def test_fail_closed_controller_still_gets_a_pure_typed_plan(self):
        kernel = kernel_3ds.Kernel3DS(
            'minimal-srv-connect',
            process_state=kernel_3ds.ProcessState.from_exheader(
                EXHEADER.read_bytes()),
            thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
            srv_protocol='app-notifications', service_handles=FS_PROFILE,
            threading='create-preempt-core0',
            resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
            fs_user_priority=SET_ZERO,
            fs_user_priority_controller=fs_service_3ds.FailClosedFsUserPriority())
        kernel.allocate_main_thread([])
        session = open_session(kernel)
        prepared = kernel.prepare_fs_user_priority(session, snapshot(kernel))
        # The PURE hook builds the typed plan; the fail-closed controller is
        # consulted (and refuses) only in the deferred stopped-engine region.
        self.assertTrue(prepared['ok'], prepared)
        plan = prepared['plan']
        self.assertIs(type(plan), kernel_3ds.FsUserPriorityPlan)
        self.assertIs(plan.controller, backend(kernel).priority_controller)
        self.assertFalse(plan.controller.supports(fs_service_3ds.SET_PRIORITY))

    def test_the_kernel_hook_calls_no_replaceable_controller_method(self):
        controller = TinyController()

        def mutate(plan) -> None:
            controller.owner.fs_user_priority = 7

        controller.prepare_hook = mutate
        kernel = make_kernel(controller=controller)
        session = open_session(kernel)
        prepared = kernel.prepare_fs_user_priority(session, snapshot(kernel))
        self.assertTrue(prepared['ok'], prepared)
        self.assertEqual(controller.prepares, 0)
        self.assertEqual(controller.snapshots, 0)
        self.assertIsNone(backend(kernel).fs_user_priority)

    def test_injected_controller_requires_the_explicit_profile(self):
        with self.assertRaises(ValueError):
            make_kernel(priority='none', controller=TinyController())

    def test_missing_dependencies_are_refused_by_the_kernel(self):
        for kwargs in ({'service_handles': 'apt-a-and-ndm-u'},
                       {'threading': 'none'}):
            with self.assertRaises(ValueError):
                make_kernel(**kwargs)


# ---------------------------------------------------------------------------
# C. the shared service-object state
# ---------------------------------------------------------------------------
class SharedServiceStateTests(unittest.TestCase):
    def test_initial_state_is_unknown_and_never_the_source_sentinel(self):
        kernel = make_kernel()
        served = backend(kernel)
        self.assertIsNone(served.fs_user_priority)
        self.assertEqual(served.priority_writes, 0)
        record = fs_service_3ds.priority_record(served.priority_controller)
        self.assertIsNone(record['priority'])
        self.assertFalse(record['priority_known'])
        self.assertNotIn(record['priority'], (0, 0xFFFFFFFF))
        self.assertFalse(record['getter_implemented'])

    def test_none_to_zero_is_a_real_write_of_the_shared_object(self):
        kernel = make_kernel()
        served = backend(kernel)
        controller = served.priority_controller
        session = open_session(kernel)
        plan = kernel.prepare_fs_user_priority(session, snapshot(kernel))['plan']
        applied = controller.apply(plan)
        self.assertTrue(applied['ok'], applied)
        self.assertIsNone(applied['previous'])
        self.assertEqual(applied['written'], 0)
        self.assertEqual(applied['readback'], 0)
        self.assertEqual(served.fs_user_priority, 0)
        self.assertEqual(served.priority_writes, 1)
        self.assertEqual(controller.as_record()['priority'], 0)

    def test_two_sessions_of_one_backend_see_the_same_service_value(self):
        kernel = make_kernel()
        served = backend(kernel)
        first = open_session(kernel)
        second = open_session(kernel)
        self.assertIsNot(first, second)
        controller = served.priority_controller
        plan = kernel.prepare_fs_user_priority(first, snapshot(kernel))['plan']
        controller.apply(plan)
        # The value lives on the ONE service object, not on either typed ref.
        self.assertEqual(served.fs_user_priority, 0)
        self.assertFalse(hasattr(served.handoff_refs[first.server_session.session_id],
                                 'fs_user_priority'))
        self.assertFalse(hasattr(served.handoff_refs[second.server_session.session_id],
                                 'priority'))
        self.assertEqual(served.handoff_refs[first.server_session.session_id].program_id,
                         None)
        # A second SetPriority from the OTHER session is the same field.
        other = kernel.prepare_fs_user_priority(second, snapshot(kernel))
        self.assertTrue(other['ok'], other)
        again = controller.apply(other['plan'])
        self.assertEqual(again['previous'], 0)
        self.assertEqual(served.fs_user_priority, 0)
        self.assertEqual(served.priority_writes, 2)

    def test_close_and_reconnect_do_not_reset_the_service_value(self):
        kernel = make_kernel()
        served = backend(kernel)
        session = open_session(kernel)
        controller = served.priority_controller
        controller.apply(kernel.prepare_fs_user_priority(
            session, snapshot(kernel))['plan'])
        self.assertEqual(served.fs_user_priority, 0)
        close_handle(kernel, session.handle)
        self.assertNotIn(session.server_session.session_id, served.handoff_refs)
        self.assertEqual(served.fs_user_priority, 0, 'close must not reset it')
        reopened = open_session(kernel)
        self.assertEqual(served.fs_user_priority, 0, 'reconnect must not reset it')
        prepared = kernel.prepare_fs_user_priority(reopened, snapshot(kernel))
        self.assertTrue(prepared['ok'], prepared)
        applied = controller.apply(prepared['plan'])
        self.assertEqual(applied['previous'], 0, 'the inherited value is 0, not None')
        self.assertEqual(served.priority_writes, 2)

    def test_another_kernel_is_isolated(self):
        first = make_kernel()
        second = make_kernel()
        session = open_session(first)
        backend(first).priority_controller.apply(
            first.prepare_fs_user_priority(session, snapshot(first))['plan'])
        self.assertEqual(backend(first).fs_user_priority, 0)
        self.assertIsNone(backend(second).fs_user_priority)
        self.assertEqual(backend(second).priority_writes, 0)
        self.assertIsNot(backend(first).priority_controller,
                         backend(second).priority_controller)

    def test_the_shared_state_is_part_of_every_fs_transaction_boundary(self):
        # The SAME `_boundary`/`_roots` helpers the accepted 0x861 registration
        # uses carry the shared service priority, so a registration resolver that
        # silently changed it is a real, detected delta.
        scene = Scene(fs_user_init='none')
        plan = scene.plan()
        scene_pending = {'session': scene.session,
                         'server_session': scene.session.server_session,
                         'ref': scene.ref, 'address': scene.address}
        boundary = fs_priority_boot.shared._boundary(scene.kernel, scene.uc,
                                                     scene_pending)
        self.assertEqual(boundary['priority'],
                         {'value': None, 'writes': 0})
        self.assertEqual(boundary['members']['priority_controller'],
                         id(scene.backend.priority_controller))
        self.assertEqual(boundary['members']['priority_controller_type'],
                         'TinyController')
        pending = {'session': scene.session,
                   'server_session': scene.session.server_session,
                   'ref': scene.ref, 'address': scene.address,
                   'trap_pc': TRAP, 'trap_mode': 'arm', 'trap_size': 4,
                   'trap_raw': fs_priority_boot.SVC32_RAW,
                   'next_raw': b'\0' * 8,
                   'request_bytes': plan.request_bytes}
        roots = fs_priority_boot.shared._roots(scene.kernel, scene.runner,
                                               scene.uc, pending)
        self.assertIsNone(roots['values']['priority'])
        self.assertEqual(roots['values']['priority_writes'], 0)
        self.assertIs(roots['objects']['priority_controller'],
                      scene.backend.priority_controller)


# ---------------------------------------------------------------------------
# D. the real stopped-engine transaction (real Unicorn, real kernel)
# ---------------------------------------------------------------------------
class RecordingResolver(kernel_3ds.KernelProcessStateCallerResolver):
    type = 'RecordingResolver'


class Scene:
    """A real kernel + real Unicorn scene with ONE prepared 0x862 request."""

    def __init__(self, controller=None, *, fs_user_init: str = 'none',
                 registration=None, session_handles: bool = True) -> None:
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
        self.controller = controller or TinyController()
        self.kernel = kernel_3ds.Kernel3DS(
            'minimal-srv-connect', process_state=state, thread_context='kernel-tls',
            srv_protocol='app-notifications', service_handles=FS_PROFILE,
            threading='create-preempt-core0', fp_context='kernel-enabled-vfp',
            resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
            fs_user_init=fs_user_init, fs_user_client_registration=registration,
            fs_user_priority=SET_ZERO,
            fs_user_priority_controller=self.controller)
        self.kernel.allocate_main_thread([])
        self.runner = code_boot.Runner(layout, body, 400, 64, 128, self.kernel,
                                       fp_context='none')
        self.runner.setup()
        self.uc = self.runner.uc
        primary = self.kernel.thread_state
        identity = self.kernel.process_identity
        assert primary is not None and identity is not None
        self.primary: kernel_3ds.ThreadState = primary
        self.identity: kernel_3ds.ProcessIdentity = identity
        self.manager: threading_3ds.ThreadManager = self._manager()
        self.handles: kernel_3ds.HandleTable = self._handles()
        self.session = self._open_session()
        self.address = self.primary.slot_base + 0x80
        self.uc.mem_write(self.address,
                          b''.join(word.to_bytes(4, 'little') for word in REQUEST))
        self.primary.record_write(self.address, 8)
        start = TRAP - fs_priority_boot.SPEC.svc_offset * 4
        self.uc.mem_write(start, fs_priority_boot.SPEC.raw)
        self.uc.mem_write(start + len(fs_priority_boot.SPEC.raw),
                          fs_priority_boot.SPEC.literal.to_bytes(4, 'little'))
        self.uc.reg_write(arm.UC_ARM_REG_PC, TRAP)
        self.uc.reg_write(arm.UC_ARM_REG_R0, self.session.handle)
        self.uc.reg_write(arm.UC_ARM_REG_R1, 0)
        self.uc.reg_write(arm.UC_ARM_REG_R4, self.address)
        self.uc.reg_write(arm.UC_ARM_REG_LR, TEXT + 0x300)
        self.cpu = fs_priority_boot.shared._cpu(self.uc)

    def _manager(self) -> threading_3ds.ThreadManager:
        manager = self.kernel.thread_manager
        assert manager is not None
        return manager

    def _handles(self) -> kernel_3ds.HandleTable:
        handles = self.kernel.handles
        assert handles is not None
        return handles

    def _open_session(self):
        reg = self.kernel.service_registry.get(fs_service_3ds.SERVICE_NAME)
        assert reg is not None
        transport = reg.transport
        connection = transport.connect(self.kernel.owner_record(), 1, 1,
                                       self.identity.pid)
        assert connection['ok'], connection
        client = connection['client']
        self.handles.allocate('ClientSession', 1, 1, session=client)
        return client

    @property
    def backend(self) -> kernel_3ds.FsUserBackend:
        reg = self.kernel.service_registry.get(fs_service_3ds.SERVICE_NAME)
        assert reg is not None
        served = reg.transport.server_backend
        assert isinstance(served, kernel_3ds.FsUserBackend)
        return served

    @property
    def ref(self):
        assert self.backend.handoff_refs is not None
        return self.backend.handoff_refs[self.session.server_session.session_id]

    def _snapshot(self):
        base = self.address
        return srv_ipc.RequestSnapshot(
            base, kernel_3ds.IPC_COMMAND_BUFFER_SPAN,
            srv_ipc.IpcWord('header', 0, base, True, REQUEST[0]),
            (srv_ipc.IpcWord('normal', 0, base + 4, True, REQUEST[1]),),
            ())

    def plan(self):
        prepared = self.kernel.prepare_fs_user_priority(self.session,
                                                        self._snapshot())
        assert prepared['ok'], prepared
        return prepared['plan']

    def reset(self) -> None:
        """Put the REAL engine back on the trap scene of one 0x862 request."""
        self.runner._pending_fs_user_priority = None
        self.uc.mem_write(self.address,
                          b''.join(word.to_bytes(4, 'little') for word in REQUEST))
        self.uc.reg_write(arm.UC_ARM_REG_PC, TRAP)
        self.uc.reg_write(arm.UC_ARM_REG_R0, self.session.handle)
        self.uc.reg_write(arm.UC_ARM_REG_R1, 0)
        self.uc.reg_write(arm.UC_ARM_REG_R4, self.address)
        self.uc.reg_write(arm.UC_ARM_REG_LR, TEXT + 0x300)

    def execute(self, *, plan=None, tamper=None) -> dict:
        self.reset()
        plan = plan if plan is not None else self.plan()
        answer = kernel_3ds.SyncRequestAnswer(True, session=self.session)
        answer.fs_user_priority = plan
        record: dict = {}
        fs_priority_boot.request(self.runner, self.uc, TRAP,
                                 fs_priority_boot.SVC32_RAW, 'arm', 4,
                                 record, answer, self.session)
        pending = getattr(self.runner, '_pending_fs_user_priority', None)
        if pending is None:
            return {'ok': False, 'reason': record.get('reason'),
                    'transaction_committed': False, 'request_refused': True}
        if tamper is not None:
            tamper(pending)
        return fs_priority_boot.apply_transition(self.runner, self.uc)


class CommitTests(unittest.TestCase):
    def test_none_to_zero_commits_one_receipted_eight_byte_write(self):
        scene = Scene()
        outcome = scene.execute()
        self.assertTrue(outcome['ok'], outcome)
        self.assertIs(outcome['transaction_committed'], True)
        self.assertEqual(scene.backend.fs_user_priority, 0)
        self.assertEqual(scene.backend.priority_writes, 1)
        self.assertEqual(bytes(scene.uc.mem_read(scene.address, 8)).hex(), REQUEST_HEX)
        record = outcome['history']
        self.assertEqual(record['kind'], 'fs_user_set_priority')
        self.assertIsNone(record['service_state']['priority_before'])
        self.assertEqual(record['service_state']['priority_after'], 0)
        self.assertTrue(record['service_state']['priority_after_is_the_sealed_expectation'])
        self.assertTrue(record['reply']['request_equals_reply_bytes'])
        self.assertEqual(record['reply']['payload_hex'], REQUEST_HEX)
        receipt = record['reply']['kernel_write_receipt']
        self.assertEqual(receipt['size'], 8)
        self.assertIn(receipt['newly_marked_bytes'], (0, 8))
        self.assertTrue(record['boundary']['post_is_expected'])
        self.assertTrue(record['boundary']['cpu_exact'])
        self.assertEqual(record['unchanged']['sdk_program_id'][0],
                         record['unchanged']['sdk_program_id'][1])
        self.assertEqual(record['unchanged']['program_id_bindings'][0],
                         record['unchanged']['program_id_bindings'][1])
        # The ONE register delta is the ABI return.
        self.assertEqual(scene.uc.reg_read(arm.UC_ARM_REG_R0), 0)
        self.assertEqual(scene.uc.reg_read(arm.UC_ARM_REG_PC), TRAP + 4)
        self.assertLess(record['serialized_bytes'], 64 * 1024 - 512)

    def test_a_second_zero_to_zero_is_still_a_real_write(self):
        scene = Scene()
        self.assertTrue(scene.execute()['ok'])
        self.assertEqual(scene.backend.fs_user_priority, 0)
        again = scene.execute()
        self.assertTrue(again['ok'], again)
        self.assertEqual(again['history']['service_state']['priority_before'], 0)
        self.assertEqual(again['history']['service_state']['priority_after'], 0)
        self.assertEqual(scene.backend.priority_writes, 2)
        self.assertEqual(len(scene.runner.fs_user_priority_records), 2)
        self.assertEqual(bytes(scene.uc.mem_read(scene.address, 8)).hex(), REQUEST_HEX)

    def test_no_other_fs_or_thread_state_is_touched(self):
        scene = Scene(fs_user_init=fs_service_3ds.FS_INIT_POLICY_SDK_CALLER,
                      registration=MutableRegistration(RecordingResolver()))
        state = scene.kernel.process_state
        assert state is not None
        before_program_id = state.program_id
        before_ref = (scene.ref.program_id, scene.ref.initialized,
                      scene.ref.archives, scene.ref.sdk_version)
        before_pid = (scene.session.owner_pid,
                      scene.session.server_session.bound_pid,
                      scene.session.server_session.pid_bindings)
        before_status = dict(scene.manager.status)
        before_priorities = dict(scene.manager.priorities)
        outcome = scene.execute()
        self.assertTrue(outcome['ok'], outcome)
        self.assertEqual(state.program_id, before_program_id)
        self.assertEqual((scene.ref.program_id, scene.ref.initialized,
                          scene.ref.archives, scene.ref.sdk_version), before_ref)
        self.assertEqual((scene.session.owner_pid,
                          scene.session.server_session.bound_pid,
                          scene.session.server_session.pid_bindings), before_pid)
        self.assertEqual(dict(scene.manager.status), before_status)
        self.assertEqual(dict(scene.manager.priorities), before_priorities)
        self.assertEqual(scene.backend.program_id_bindings, 0)


class HardeningTests(unittest.TestCase):
    def test_a_wrong_actual_value_is_caught_and_rolled_back(self):
        controller = TinyController()
        controller.write_value = 1
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertTrue(outcome.get('restoration_confirmed'), outcome)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.backend.priority_writes, 0)
        self.assertEqual(controller.restores, 1)
        self.assertEqual(bytes(scene.uc.mem_read(scene.address, 8)).hex(), REQUEST_HEX)

    def test_a_skipped_write_is_caught_and_rolled_back(self):
        controller = TinyController()
        controller.skip_write = True
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIsNone(scene.backend.fs_user_priority)

    def test_a_controller_mutating_in_prepare_is_caught_by_the_boundary(self):
        controller = TinyController()

        def mutate(plan) -> None:
            if controller.prepares >= 1:
                controller.owner.fs_user_priority = 9

        controller.prepare_hook = mutate
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.backend.priority_writes, 0)

    def test_a_completion_tampering_the_shared_state_is_caught_and_restored(self):
        controller = TinyController()

        def mutate(self_controller) -> None:
            self_controller.owner.fs_user_priority = 5

        controller.completion_hook = mutate
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertTrue(outcome.get('restoration_confirmed'), outcome)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.runner.fs_user_priority_records, [])
        self.assertIs(scene.backend.priority_controller,
                      scene.controller)

    def test_a_tampered_sealed_expectation_is_refused_by_the_hook(self):
        scene = Scene()
        plan = scene.plan()
        plan.expected_priority = 5
        outcome = scene.execute(plan=plan)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertEqual(outcome['reason'], 'fs_user_priority_plan_changed')
        self.assertIsNone(scene.backend.fs_user_priority)

    def test_a_sealed_expectation_retampered_after_the_hook_is_a_stale_plan(self):
        scene = Scene()

        def tamper(pending) -> None:
            pending['plan'].expected_priority = 5

        outcome = scene.execute(tamper=tamper)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertEqual(outcome['reason'], 'stale_fs_user_priority_transaction_plan')
        self.assertIsNone(scene.backend.fs_user_priority)

    def test_a_controller_raising_after_touching_the_inactive_sdk_provider_is_restored(self):
        registration = MutableRegistration(RecordingResolver())
        scene = Scene(fs_user_init=fs_service_3ds.FS_INIT_POLICY_SDK_CALLER,
                      registration=registration)
        resolver = registration.resolver
        assert isinstance(resolver, kernel_3ds.KernelProcessStateCallerResolver)

        def mutate(plan) -> None:
            if scene.controller.prepares >= 1:
                resolver.resolutions += 1
                raise RuntimeError('injected failure after touching the resolver')

        # The mutation happens INSIDE the protected transaction, and the controller
        # then raises: the inactive provider's opaque state and public record are
        # compared and restored exactly once by the contained recovery path.
        scene.controller.prepare_hook = mutate
        outcome = scene.execute()
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertEqual(resolver.resolutions, 0, 'the resolver counter was restored')
        self.assertEqual(registration.restores, 1, 'restored exactly once')
        self.assertIsNone(scene.backend.fs_user_priority)

    def test_a_pure_controller_refusal_restores_nothing(self):
        controller = TinyController()
        # The Kernel hook is pure; the FIRST controller.prepare call is the one in
        # the deferred protected region.
        controller.refuse_from_call = 1
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertTrue(outcome.get('restoration_confirmed'), outcome)
        self.assertEqual(outcome.get('provider_restore_calls'), 0)
        self.assertEqual(controller.restores, 0)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.runner.fs_user_priority_records, [])
        self.assertIs(outcome.get('boundary_unchanged'), True, outcome)
        self.assertIs(outcome.get('roots_unchanged'), True, outcome)
        self.assertIs(outcome.get('boundary_unchanged_after_provider_reads'), True)
        self.assertIs(outcome.get('inactive_providers_unchanged'), True)

    def test_an_unattested_restore_is_reported_as_none_never_false(self):
        controller = TinyController()
        controller.write_value = 1
        controller.unattested_restore = True
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertIsNone(outcome.get('transaction_committed'), outcome)
        self.assertFalse(outcome.get('restoration_confirmed'))
        self.assertIsNone(scene.backend.fs_user_priority)

    def test_a_raising_restore_is_reported_as_none_never_false(self):
        controller = TinyController()
        controller.write_value = 1
        controller.raise_on_restore = True
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertIsNone(outcome.get('transaction_committed'), outcome)
        self.assertFalse(outcome.get('restoration_confirmed'))

    def test_cpu_other_than_r0_pc_is_restored(self):
        controller = TinyController()
        controller.write_value = 1
        scene = Scene(controller)
        engine = scene.uc
        controller.uc = engine

        def pollute(plan) -> None:
            engine.reg_write(arm.UC_ARM_REG_R7, 0xDEADBEEF)
            engine.cpr_write(15, 0, 13, 0, 3, 0, True, 0x12345678)

        controller.apply_hook = pollute
        outcome = scene.execute()
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertTrue(outcome.get('restoration_confirmed'), outcome)
        self.assertEqual(scene.uc.reg_read(arm.UC_ARM_REG_R7),
                         scene.cpu['gpr']['r7'])
        self.assertEqual(scene.uc.cpr_read(15, 0, 13, 0, 3, 0, False),
                         scene.cpu['tpidruro'])
        self.assertTrue(outcome['monitor']['trust_revoked'])
        self.assertFalse(outcome['monitor']['trusted'])


class CapacityAndRecordTests(unittest.TestCase):
    def test_capacity_is_eight_and_each_record_fits_with_headroom(self):
        self.assertEqual(fs_priority_boot.RECORD_CAPACITY, 8)
        scene = Scene()
        for _ in range(8):
            outcome = scene.execute()
            self.assertTrue(outcome['ok'], outcome)
            self.assertLess(outcome['record_bytes'], 64 * 1024 - 512)
        ninth = scene.execute()
        self.assertFalse(ninth['ok'])
        self.assertEqual(ninth['reason'], 'fs_user_priority_evidence_capacity')
        self.assertIs(ninth['transaction_committed'], False)


class ReportTests(unittest.TestCase):
    def test_the_report_family_is_data_only_and_bounded(self):
        scene = Scene()
        self.assertTrue(scene.execute()['ok'])
        family = fs_priority_boot.record(scene.runner)
        assert family is not None
        self.assertEqual(family['kind'], 'fs_user_service_priority')
        self.assertEqual(family['profile'], SET_ZERO)
        self.assertEqual(family['service_priority'], 0)
        self.assertEqual(family['priority_writes'], 1)
        self.assertEqual(family['transaction_count'], 1)
        self.assertEqual(family['capacity'], 8)
        self.assertTrue(family['priority_backend']['implemented'])
        self.assertFalse(family['priority_backend']['getter_implemented'])

    def test_no_family_when_nothing_committed(self):
        class Bare:
            fs_user_priority_records: list = []
            kernel = None
        self.assertIsNone(fs_priority_boot.record(Bare()))


class DefaultOffTests(unittest.TestCase):
    def test_default_off_keeps_the_published_refusal(self):
        kernel = make_kernel(priority='none')
        session = open_session(kernel)
        answer = kernel.answer_fs_user_priority(
            session, snapshot(kernel), entry(kernel), backend(kernel), True,
            fs_service_3ds.SET_PRIORITY)
        # The disabled profile never reaches the priority seam.
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'fs_user_priority_profile_disabled')
        self.assertIsNone(getattr(answer, 'fs_user_priority', None))

    def test_cli_missing_dependencies_exit_2(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            code = root / 'code'
            code.write_bytes(bytes(0x3000))
            exheader = root / 'exheader'
            exheader.write_bytes(boot.make_exheader(
                text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                data=(DATA, 1, 0x1000), bss=0x60,
                kernel_caps=boot.REAL_EXHEADER_KERNEL_CAPS))
            crs = root / 'crs'
            crs.write_bytes(boot.make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1),
                                          (DATA, 0x1060, 2)], bss_size=0x60))
            args = ['--code', str(code), '--exheader', str(exheader),
                    '--crs', str(crs), '--out', str(root / 'out'),
                    '--fs-user-priority', 'set-zero']
            import contextlib
            import io
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                exit_code = code_boot.main(args)
        self.assertEqual(exit_code, code_boot.EXIT_TOOL_ERROR)
        self.assertIn('--fs-user-priority set-zero requires', err.getvalue())


if __name__ == '__main__':
    unittest.main()
