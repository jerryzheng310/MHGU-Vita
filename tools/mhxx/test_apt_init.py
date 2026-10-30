"""First-application state model; IPC/CPU integration is not yet implemented."""
import unittest
from dataclasses import replace
from types import SimpleNamespace
from typing import Any
from unittest import mock

import apt_init_3ds as apt
import apt_init_boot
import kernel_3ds
import resource_3ds
import srv_ipc
from test_apt_lock import apt_session
from test_service_handles import EXHEADER


class ApplicationFirstTests(unittest.TestCase):
    def test_process_program_id_from_real_exheader(self):
        process = kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes())
        self.assertEqual(process.program_id, 0x0004000000197100)

    def test_exact_request_and_copy_reply(self):
        address = 0x1000
        snapshot = srv_ipc.RequestSnapshot(
            address, 20, srv_ipc.IpcWord('header', 0, address, True, 0x20080),
            (srv_ipc.IpcWord('normal', 0, address + 4, True, 0x300),
             srv_ipc.IpcWord('normal', 1, address + 8, True, 0)))
        self.assertTrue(apt.valid_request(snapshot))
        for bad in (None, replace(snapshot, span_limit=12),
                    replace(snapshot, header=replace(snapshot.header, value=0x20081)),
                    replace(snapshot, normal_words=(snapshot.normal_words[0],)),
                    replace(snapshot, normal_words=(snapshot.normal_words[0],
                                                    replace(snapshot.normal_words[1], known=False))),
                    replace(snapshot, translate_words=snapshot.normal_words)):
            self.assertFalse(apt.valid_request(bad))
        reply = apt.copy_reply(address, 11, 12)
        self.assertEqual(reply.wire_words, (0x20043, 0, 0x04000000, 11, 12))
        self.assertEqual(len(reply.payload), 20)
        with self.assertRaises(ValueError):
            apt.copy_reply(address, 11, 11)

    def test_actual_backend_peer_and_capacity(self):
        process = kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes())
        k = kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=process,
            thread_context='kernel-tls', fp_context='kernel-enabled-vfp', threading='create-preempt-core0',
            srv_protocol='app-notifications', resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
            service_handles='apt-a', apt_lock='get-lock-attr0', sync_objects='mutex-create-unlocked',
            mutex_waits='apt-unlocked', apt_init='application-first')
        k.allocate_main_thread([])
        session = apt_session(k)
        assert k.thread_state is not None and k.handles is not None
        address = k.thread_state.slot_base + 0x80
        snap = srv_ipc.RequestSnapshot(address, 20, srv_ipc.IpcWord('header', 0, address, True, 0x20080),
            (srv_ipc.IpcWord('normal', 0, address + 4, True, 0x300),
             srv_ipc.IpcWord('normal', 1, address + 8, True, 0)))
        self.assertTrue(k.answer_send_sync_request(session, snap).ok)
        k.handles.capacity = k.handles.open_count + 1
        answer = k.answer_send_sync_request(session, snap)
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'apt_initialize_namespace_full')
        self.assertFalse(apt.prepare(k, None, snap)['ok'])

    def test_transaction_success_and_write_failures(self):
        for fault in ('none', 'partial', 'drop', 'restore_failure', 'slot_failure', 'second_alloc', 'cpu_rollback'):
            process = kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes())
            k = kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=process,
                thread_context='kernel-tls', fp_context='kernel-enabled-vfp', threading='create-preempt-core0',
                srv_protocol='app-notifications', resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
                service_handles='apt-a', apt_lock='get-lock-attr0', sync_objects='mutex-create-unlocked',
                mutex_waits='apt-unlocked', apt_init='application-first')
            k.allocate_main_thread([])
            session = apt_session(k)
            assert k.thread_state is not None and k.handles is not None
            address = k.thread_state.slot_base + 0x80
            snap = srv_ipc.RequestSnapshot(address, 20, srv_ipc.IpcWord('header', 0, address, True, 0x20080),
                (srv_ipc.IpcWord('normal', 0, address + 4, True, 0x300),
                 srv_ipc.IpcWord('normal', 1, address + 8, True, 0)))
            answer = k.answer_send_sync_request(session, snap)
            assert answer.apt_init is not None
            slot = answer.apt_init.slot
            before_slot, before_handles = slot.as_record(), k.handles.as_record()
            storage = bytearray(range(20))
            original = bytes(storage)
            count = 0
            def write(_address, payload, fault=fault, storage=storage):
                nonlocal count
                count += 1
                if count == 1 and fault in ('partial', 'restore_failure'):
                    storage[:5] = payload[:5]
                    raise RuntimeError('partial write')
                if count == 1 and fault == 'drop':
                    return
                if count == 2 and fault == 'restore_failure':
                    raise RuntimeError('restore failure')
                storage[:] = payload
            uc = mock.Mock()
            uc.mem_regions.return_value = [(address, address + 19, 3)]
            uc.cpr_read.return_value = k.thread_state.slot_base
            uc.mem_read.side_effect = lambda _a, _n, storage=storage: bytes(storage)
            uc.mem_write.side_effect = write
            runner = SimpleNamespace(kernel=k, count=1, apt_init_calls=[], srv_ipc_requests=[], events=[])
            rec = {}
            failure = mock.Mock()
            snapshot = {'gpr': {'r0': session.handle, 'pc': 0x2E3F38}}
            allocate = k.handles.allocate
            allocation_calls = []
            def allocate_maybe(*args, fault=fault, allocate=allocate, allocation_calls=allocation_calls, **kwargs):
                allocation_calls.append(1)
                if fault == 'second_alloc' and len(allocation_calls) == 2:
                    raise kernel_3ds.KernelLimitExceeded('injected second allocation failure')
                return allocate(*args, **kwargs)
            cpu_result = ({'ok': False, 'reason': 'injected CPU failure', 'restoration_confirmed': False}
                          if fault == 'cpu_rollback' else {'ok': True})
            with (mock.patch.object(k.handles, 'allocate', side_effect=allocate_maybe),
                  mock.patch.object(apt_init_boot.notification_boot, 'conserved_state', return_value={}),
                  mock.patch.object(apt_init_boot.service_handles_boot, 'blocked_state', return_value={}),
                  mock.patch.object(apt_init_boot.handle_boot, 'registers', return_value={}),
                  mock.patch.object(apt_init_boot.thread_boot, 'snapshot', return_value=snapshot),
                  mock.patch.object(apt_init_boot.apt_mutex_boot, 'return_verified', return_value=cpu_result),
                  mock.patch.object(apt_init_boot, 'prepare_watches'),
                  mock.patch.object(apt_init_boot.notification_boot, 'fail', failure),
                  mock.patch.object(slot, 'initialize', side_effect=RuntimeError('slot failure') if fault == 'slot_failure' else slot.initialize)):
                apt_init_boot.answer_initialize(runner, uc, 0x2E3F38, b'', 'arm', 4, rec, answer, session)
            if fault == 'none':
                self.assertTrue(rec['reply_sent'])
                self.assertEqual(slot.parameter_event.guest_refs, 1)
                self.assertTrue(slot.parameter_event.signaled)
                self.assertEqual(int.from_bytes(storage[8:12], 'little'), 0x04000000)
                self.assertTrue(k.close_handle(session.handle, 1, 1)['ok'])
                for handle in rec['handles']:
                    self.assertEqual(k.close_handle(handle, 1, 1)['closed_kind'], 'ServiceEventRef')
                self.assertTrue(slot.notification_event.service_owned)
                self.assertEqual(slot.notification_event.guest_refs, 0)
                self.assertTrue(slot.parameter_event.service_owned)
                self.assertEqual(slot.parameter_event.guest_refs, 0)
                self.assertTrue(slot.parameter_event.signaled)
            else:
                self.assertEqual(slot.as_record(), before_slot)
                self.assertEqual(k.handles.as_record(), before_handles)
                self.assertEqual(failure.call_args.args[-1], 'apt_initialize_rollback_failed'
                                 if fault in ('restore_failure', 'cpu_rollback')
                                 else 'apt_initialize_write_failed_rolled_back')
                if fault != 'restore_failure':
                    self.assertEqual(bytes(storage), original)

    def test_startup_and_first_wakeup(self):
        slot = apt.ApplicationFirst()
        self.assertTrue(slot.is_first())
        self.assertFalse(slot.notification_event.signaled)
        self.assertFalse(slot.parameter_event.signaled)
        slot.initialize(0x300, 0, 0x0004000000197100)
        self.assertEqual(slot.active_slot, 'Application')
        self.assertTrue(slot.registered)
        self.assertFalse(slot.loaded)
        self.assertEqual(slot.media_type, 0xFFFFFFFF)
        self.assertEqual(slot.pending, {'sender_id': 0, 'destination_id': 0x300,
                                        'signal': 1, 'buffer': b'', 'object': None})
        self.assertFalse(slot.notification_event.signaled)
        self.assertTrue(slot.parameter_event.signaled)
        before = slot.as_record()
        with self.assertRaises(ValueError):
            slot.initialize(0x300, 0, 0x0004000000197100)
        self.assertEqual(slot.as_record(), before)

    def test_unsupported_requests_leave_slot_unchanged(self):
        for args in ((0x301, 0, 1), (0x300, 1, 1), (0x300, 0, 0),
                     (True, 0, 1), (0x300, False, 1), (0x300, 0, True)):
            slot = apt.ApplicationFirst()
            before = slot.as_record()
            with self.assertRaises(ValueError):
                slot.initialize(*args)
            self.assertEqual(slot.as_record(), before)

    def test_reference_close_retains_service_backing(self):
        slot = apt.ApplicationFirst()
        backing = slot.notification_event
        ref = apt.ServiceEventRef(backing, 1, 0, 0)
        backing.guest_refs += 1
        ref.close()
        self.assertIs(slot.notification_event, backing)
        self.assertEqual(backing.guest_refs, 0)
        self.assertTrue(backing.service_owned)
        self.assertFalse(backing.destroyed)
        with self.assertRaises(ValueError):
            ref.close()


class TransactionBoundaryTests(unittest.TestCase):
    """Real Unicorn, namespace, blocked child and service-owned mutex rollback."""

    def make_fixture(self, sync_events='none'):
        from unicorn import arm_const as arm

        import apt_mutex_3ds
        import test_create_thread
        from test_apt_lock import acquire_ref, lock_backing

        real_kernel = kernel_3ds.Kernel3DS

        class AptKernel(real_kernel):
            def __init__(self, *args, **kwargs):
                kwargs.update(process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
                              service_handles='apt-a', apt_lock='get-lock-attr0',
                              sync_objects='mutex-create-unlocked', mutex_waits='apt-unlocked',
                              apt_init='application-first', sync_events=sync_events)
                super().__init__(*args, **kwargs)

            def allocate_main_thread(self, *args, **kwargs):
                result = super().allocate_main_thread(*args, **kwargs)
                assert self.handles is not None
                for _ in range(5):
                    self.handles.allocate('AddressArbiter', 0, 0)
                return result

        with mock.patch.object(test_create_thread.kernel, 'Kernel3DS', AptKernel):
            k, runner, result = test_create_thread.fixture(waiting=True, wait_policy='notification-infinite')
        self.assertEqual(result['stop_category'], 'svc_unhandled')
        assert k.thread_manager is not None and k.thread_state is not None and k.handles is not None
        wait = k.thread_manager.waits[2]
        service = k.srv_service()
        assert service is not None and service.notification_registry is not None
        self.assertIs(wait.backing, service.notification_registry.records[16].semaphore)
        from notification_3ds import SemaphoreRef
        semaphore_ref = k.handles.objects[6]
        assert isinstance(semaphore_ref, SemaphoreRef)
        self.assertIs(semaphore_ref.backing, wait.backing)
        self.assertEqual(wait.original_handle, 6)
        self.assertEqual(k.thread_manager.status[2], 'WaitSynchAny')
        session = apt_session(k)
        lock_handle = acquire_ref(k, session)[1]['handle']
        lock_plan = apt_mutex_3ds.prepare(k, lock_handle, 0xffffffff, 0xffffffff)
        self.assertTrue(lock_plan['ok'], lock_plan)
        apt_mutex_3ds.publish(lock_plan)
        self.assertIs(lock_backing(k).holding_owner, k.thread_state)
        self.assertIn(lock_backing(k), k.thread_state.held_mutexes)
        uc = runner.uc
        assert uc is not None
        pc = 0x2e3f38
        uc.reg_write(arm.UC_ARM_REG_R0, session.handle)
        uc.reg_write(arm.UC_ARM_REG_PC, pc)
        uc.reg_write(arm.UC_ARM_REG_R7, 0x12345678)
        address = k.thread_state.slot_base + 0x80
        uc.mem_write(address, bytes.fromhex('800002000003000000000000aabbccddeeff1122'))
        k.thread_state.record_write(address, 12)
        k.thread_state.record_kernel_write(address + 16, 1, 'fixture known', pc)
        snap = srv_ipc.RequestSnapshot(address, 20, srv_ipc.IpcWord('header', 0, address, True, 0x20080),
            (srv_ipc.IpcWord('normal', 0, address + 4, True, 0x300),
             srv_ipc.IpcWord('normal', 1, address + 8, True, 0)))
        answer = k.answer_send_sync_request(session, snap)
        self.assertTrue(answer.ok, answer.reason)
        self.assertIsNotNone(answer.apt_init)
        runner.stopped = False  # fixture halted at synthetic SVC; enable production failclosed reporting
        return k, runner, session, answer, pc

    def boundary(self, k, runner, session, answer):
        import copy

        import apt_mutex_3ds
        import service_handles_boot
        import thread_boot
        from test_apt_lock import lock_backing
        assert k.thread_state is not None and k.thread_manager is not None and k.handles is not None
        slot = answer.apt_init.slot
        ts, handles, uc = k.thread_state, k.handles, runner.uc
        backend = apt.apt_lock_3ds.owned_backend(k, session)
        assert backend is not None
        service = k.srv_service()
        assert service is not None and service.notification_registry is not None
        record = service.notification_registry.records[16]
        wait = k.thread_manager.waits[2]
        return {'cpu': thread_boot.snapshot(uc), 'tls': bytes(uc.mem_read(ts.slot_base, ts.slot_size)),
                'guestmask': bytes(ts.initialized), 'kernelmask': bytes(ts.kernel_written),
                'knownmask': bytes(ts._known_mask()), 'writes': copy.deepcopy(ts.kernel_writes),
                'namespace': dict(handles.objects), 'next': handles._next_handle,
                'created': handles.created, 'closed': handles.closed,
                'slot': copy.deepcopy(slot.as_record()),
                'event_objects': (slot.notification_event, slot.parameter_event),
                'semaphore': copy.deepcopy(record.semaphore.as_record()),
                'notification': copy.deepcopy(record.as_record()),
                'wait': wait, 'wait_context': bytes(wait.context),
                'blocked': service_handles_boot.blocked_state(k, uc),
                'mutex': copy.deepcopy(apt_mutex_3ds.graph(k, lock_backing(k))),
                'held': set(ts.held_mutexes), 'manager': copy.deepcopy(k.thread_manager.as_record(k)),
                'counters': (backend.requests_received, backend.replies_sent, session.replies_sent,
                             session.server_session.requests_serviced, k.sync_requests_answered)}

    def run_failure(self, fault):
        from unicorn import arm_const as arm
        k, runner, session, answer, pc = self.make_fixture()
        assert k.handles is not None and k.thread_state is not None and k.thread_manager is not None
        assert k.process_state is not None and runner.uc is not None and answer.apt_init is not None
        handles, process, plan, uc, manager = k.handles, k.process_state, answer.apt_init, runner.uc, k.thread_manager
        slot = plan.slot
        before = self.boundary(k, runner, session, answer)
        self.assertFalse(slot.registered)
        self.assertIsNone(slot.pending)
        self.assertFalse(slot.parameter_event.signaled)
        self.assertEqual([event.guest_refs for event in before['event_objects']], [0, 0])
        self.assertTrue(all(event.service_owned for event in before['event_objects']))
        allocated = []
        attempts = []
        allocate = k.handles.allocate
        def allocate_fault(*args, **kwargs):
            attempts.append(args[0])
            if fault == 'second_alloc' and len(allocated) == 1:
                self.assertIs(handles.objects[allocated[0].handle], allocated[0])
                self.assertEqual(slot.notification_event.guest_refs, 1)
                self.assertEqual(slot.parameter_event.guest_refs, 0)
                raise kernel_3ds.KernelLimitExceeded('injected second allocation failure')
            ref = allocate(*args, **kwargs)
            allocated.append(ref)
            return ref
        def partial_initialize(target, app_id, attributes, title_id):
            self.assertIs(target, slot)
            self.assertEqual((app_id, attributes, title_id), (0x300, 0, process.program_id))
            self.assertEqual(len(allocated), 2)
            self.assertEqual([event.guest_refs for event in before['event_objects']], [1, 1])
            reply = apt.copy_reply(plan.address, allocated[0].handle, allocated[1].handle)
            self.assertEqual(bytes(uc.mem_read(plan.address, 20)), reply.payload)
            self.assertEqual(uc.reg_read(arm.UC_ARM_REG_R0), 0)
            self.assertEqual(uc.reg_read(arm.UC_ARM_REG_PC), pc + 4)
            target.app_id = app_id
            target.registered = True
            target.pending = {'sender_id': 0, 'destination_id': app_id, 'signal': 1, 'buffer': b'', 'object': None}
            target.parameter_event.signaled = True
            raise RuntimeError('injected after partial slot and signal')
        rec: dict[str, Any] = {'mode': 'arm'}
        original_initialize = apt.ApplicationFirst.initialize
        with (mock.patch.object(k.handles, 'allocate', side_effect=allocate_fault),
              mock.patch.object(apt.ApplicationFirst, 'initialize',
                                new=partial_initialize if fault == 'partial_slot' else original_initialize)):
            apt_init_boot.answer_initialize(runner, runner.uc, pc, b'\x32\x00\x00\xef', 'arm', 4, rec, answer, session)
        self.assertEqual(len(allocated), 1 if fault == 'second_alloc' else 2)
        self.assertEqual(attempts, ['ServiceEventRef', 'ServiceEventRef'])
        self.assertEqual(rec['reply_write_failure']['error'],
                         'injected second allocation failure' if fault == 'second_alloc'
                         else 'injected after partial slot and signal')
        self.assertEqual(runner.stop_category, 'srv_ipc_failclosed')
        self.assertFalse(rec['reply_sent'])
        self.assertEqual(rec['reason'], 'apt_initialize_write_failed_rolled_back')
        self.assertTrue(rec['reply_write_failure']['restoration_confirmed'])
        self.assertFalse(plan.committed)
        after = self.boundary(k, runner, session, answer)
        self.assertEqual(after, before)
        for handle, obj in before['namespace'].items():
            self.assertIs(k.handles.objects[handle], obj)
        self.assertIs(manager.waits[2], before['wait'])
        self.assertIs(slot.notification_event, before['event_objects'][0])
        self.assertIs(slot.parameter_event, before['event_objects'][1])
        self.assertEqual([event.guest_refs for event in before['event_objects']], [0, 0])
        self.assertFalse(slot.parameter_event.signaled)
        self.assertIsNone(slot.pending)
        self.assertFalse(slot.registered)

    def test_application_event_create_close_preserves_real_apt_and_blocked_child(self):
        import copy

        from unicorn import arm_const as arm

        import event_boot
        import notification_boot
        import service_handles_boot

        k, runner, session, answer, pc = self.make_fixture(sync_events='event-create-oneshot')
        assert runner.uc is not None and answer.apt_init is not None and k.event_registry is not None
        assert k.thread_manager is not None and k.handles is not None and k.thread_state is not None
        assert k.resource_limit_state is not None
        uc, slot = runner.uc, answer.apt_init.slot
        rec: dict[str, Any] = {'mode': 'arm'}
        apt_init_boot.answer_initialize(runner, uc, pc, b'\x32\x00\x00\xef', 'arm', 4, rec, answer, session)
        self.assertTrue(rec['reply_sent'])
        self.assertEqual(len(rec['handles']), 2)
        slot_before = copy.deepcopy(slot.as_record())
        refs = (slot.notification_event, slot.parameter_event)
        for handle, backing in zip(rec['handles'], refs, strict=True):
            service_ref = k.handles.lookup(handle)
            self.assertIsInstance(service_ref, apt.ServiceEventRef)
            assert isinstance(service_ref, apt.ServiceEventRef)
            self.assertIs(service_ref.backing, backing)
            self.assertFalse(event_boot.is_event_handle(k, handle))
        self.assertTrue(slot.registered)
        self.assertIsNotNone(slot.pending)
        self.assertEqual([b.signaled for b in refs], [False, True])
        self.assertEqual([b.guest_refs for b in refs], [1, 1])
        self.assertTrue(all(b.service_owned and not b.destroyed for b in refs))
        self.assertEqual(k.thread_manager.status[2], 'WaitSynchAny')
        sem = k.thread_manager.waits[2].backing
        self.assertEqual(sem.count, 0)
        before_shared = notification_boot.conserved_state(runner, uc)
        before_blocked = service_handles_boot.blocked_state(k, uc)
        before_manager = copy.deepcopy(k.thread_manager.as_record(k))
        before_sem = copy.deepcopy(sem.as_record())
        before_tls = bytes(uc.mem_read(k.thread_state.slot_base, k.thread_state.slot_size))
        before_app = copy.deepcopy(k.resource_limit_state.as_record())
        self.assertEqual(k.event_registry.as_record()['current'], 0)
        uc.reg_write(arm.UC_ARM_REG_R0, 0xdeadbeef)
        uc.reg_write(arm.UC_ARM_REG_R1, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, pc)
        with mock.patch.object(uc, 'mem_write', side_effect=AssertionError('unexpected guest write')):
            created = event_boot.create(k, uc, pc, 'arm', 4, runner.count)
        self.assertTrue(created['ok'], created)
        self.assertEqual(k.event_registry.as_record()['current'], 1)
        self.assertEqual(slot.as_record(), slot_before)
        self.assertEqual(notification_boot.conserved_state(runner, uc), before_shared)
        self.assertEqual(service_handles_boot.blocked_state(k, uc), before_blocked)
        self.assertEqual(k.thread_manager.as_record(k), before_manager)
        self.assertEqual(sem.as_record(), before_sem)
        self.assertEqual(k.resource_limit_state.as_record(), before_app)
        self.assertEqual(bytes(uc.mem_read(k.thread_state.slot_base, k.thread_state.slot_size)), before_tls)
        uc.reg_write(arm.UC_ARM_REG_R0, created['handle'])
        uc.reg_write(arm.UC_ARM_REG_PC, pc)
        with mock.patch.object(uc, 'mem_write', side_effect=AssertionError('unexpected guest write')):
            closed = event_boot.close(k, uc, pc, 'arm', 4)
        self.assertTrue(closed['ok'], closed)
        self.assertEqual(k.event_registry.as_record()['current'], 0)
        self.assertEqual(slot.as_record(), slot_before)
        self.assertIs(slot.notification_event, refs[0])
        self.assertIs(slot.parameter_event, refs[1])
        self.assertEqual(notification_boot.conserved_state(runner, uc), before_shared)
        self.assertEqual(service_handles_boot.blocked_state(k, uc), before_blocked)
        self.assertEqual(k.thread_manager.as_record(k), before_manager)
        self.assertEqual(sem.as_record(), before_sem)
        self.assertEqual(k.resource_limit_state.as_record(), before_app)
        self.assertEqual(bytes(uc.mem_read(k.thread_state.slot_base, k.thread_state.slot_size)), before_tls)
        self.assertEqual([b.guest_refs for b in refs], [1, 1])
        self.assertTrue(all(b.service_owned and not b.destroyed for b in refs))

    def test_partial_kernel_write_record_failure_atomic(self):
        from unicorn import arm_const as arm
        k, runner, session, answer, pc = self.make_fixture()
        assert k.thread_state is not None and k.handles is not None and answer.apt_init is not None
        assert runner.uc is not None
        ts, handles, plan, uc = k.thread_state, k.handles, answer.apt_init, runner.uc
        before = self.boundary(k, runner, session, answer)
        real_record = ts.record_kernel_write
        scene: dict[str, Any] = {}

        def record_then_fail(address, size, reason, record_pc):
            scene['args'] = (address, size, reason, record_pc)
            scene['payload'] = bytes(uc.mem_read(address, 20))
            scene['allocated'] = [handles.objects[h] for h in (before['next'], before['next'] + 1)]
            scene['slot'] = plan.slot.as_record()
            scene['cpu'] = (uc.reg_read(arm.UC_ARM_REG_R0), uc.reg_read(arm.UC_ARM_REG_PC))
            real_record(address + 12, 4, 'injected partial', record_pc)
            scene['mask'] = bytes(ts.kernel_written)
            scene['writes'] = list(ts.kernel_writes)
            raise RuntimeError('injected partial kernel provenance failure')

        rec: dict[str, Any] = {'mode': 'arm'}
        with mock.patch.object(ts, 'record_kernel_write', side_effect=record_then_fail):
            apt_init_boot.answer_initialize(runner, uc, pc, b'\x32\x00\x00\xef', 'arm', 4, rec, answer, session)
        self.assertEqual(scene['args'], (plan.address, 20, 'APT Initialize COPY2', pc))
        self.assertEqual(scene['payload'], apt.copy_reply(plan.address, before['next'], before['next'] + 1).payload)
        self.assertEqual(scene['cpu'], (0, pc + 4))
        self.assertEqual([obj.type for obj in scene['allocated']], ['ServiceEventRef', 'ServiceEventRef'])
        self.assertTrue(scene['slot']['registered'])
        self.assertIsNotNone(scene['slot']['pending'])
        self.assertTrue(scene['slot']['parameter_event']['signaled'])
        self.assertEqual(scene['slot']['notification_event']['guest_refs'], 1)
        self.assertEqual(scene['slot']['parameter_event']['guest_refs'], 1)
        self.assertNotEqual(scene['mask'], before['kernelmask'])
        self.assertEqual(len(scene['writes']), len(before['writes']) + 1)
        self.assertEqual(scene['writes'][-1]['reason'], 'injected partial')
        self.assertEqual(rec['reply_write_failure']['error'], 'injected partial kernel provenance failure')
        self.assertTrue(rec['reply_write_failure']['restoration_confirmed'])
        self.assertEqual(rec['reason'], 'apt_initialize_write_failed_rolled_back')
        self.assertFalse(rec['reply_sent'])
        self.assertFalse(plan.committed)
        self.assertEqual(runner.stop_category, 'srv_ipc_failclosed')
        self.assertEqual(self.boundary(k, runner, session, answer), before)
        for handle, obj in before['namespace'].items():
            self.assertIs(handles.objects[handle], obj)

    def cpu_return_failure(self, fail_restore):
        from unicorn import arm_const as arm
        from unicorn.unicorn import UcError
        k, runner, session, answer, pc = self.make_fixture()
        assert k.handles is not None and answer.apt_init is not None and runner.uc is not None
        handles, plan, uc = k.handles, answer.apt_init, runner.uc
        before = self.boundary(k, runner, session, answer)
        original_write = uc.reg_write
        calls = []
        scene: dict[str, Any] = {}

        def fail_writes(reg, value):
            calls.append((reg, value))
            if reg == arm.UC_ARM_REG_PC and value == pc + 4:
                scene['r0_at_pc_failure'] = uc.reg_read(arm.UC_ARM_REG_R0)
                scene['payload'] = bytes(uc.mem_read(plan.address, 20))
                scene['refs'] = [handles.objects[h] for h in (before['next'], before['next'] + 1)]
                scene['guest_refs'] = (plan.slot.notification_event.guest_refs, plan.slot.parameter_event.guest_refs)
                raise UcError(7)
            if fail_restore and reg == arm.UC_ARM_REG_R0 and value == session.handle:
                raise UcError(7)
            return original_write(reg, value)

        rec: dict[str, Any] = {'mode': 'arm'}
        with mock.patch.object(uc, 'reg_write', side_effect=fail_writes):
            apt_init_boot.answer_initialize(runner, uc, pc, b'\x32\x00\x00\xef', 'arm', 4, rec, answer, session)
        self.assertEqual(calls, [(arm.UC_ARM_REG_R0, 0), (arm.UC_ARM_REG_PC, pc + 4),
                                 (arm.UC_ARM_REG_R0, session.handle), (arm.UC_ARM_REG_PC, pc),
                                 (arm.UC_ARM_REG_R0, session.handle), (arm.UC_ARM_REG_PC, pc)])
        self.assertNotEqual(session.handle, 0)
        self.assertEqual(scene['r0_at_pc_failure'], 0)
        self.assertEqual(scene['payload'], apt.copy_reply(plan.address, before['next'], before['next'] + 1).payload)
        self.assertEqual([ref.type for ref in scene['refs']], ['ServiceEventRef', 'ServiceEventRef'])
        self.assertEqual(scene['guest_refs'], (1, 1))
        self.assertFalse(rec['reply_sent'])
        self.assertEqual(runner.stop_category, 'srv_ipc_failclosed')
        self.assertFalse(plan.committed)
        failure = rec['reply_write_failure']
        self.assertFalse(failure['cpu']['ok'])
        self.assertEqual(failure['cpu']['restoration_confirmed'], not fail_restore)
        self.assertEqual(failure['restoration_confirmed'], not fail_restore)
        self.assertEqual(rec['reason'], 'apt_initialize_rollback_failed' if fail_restore
                         else 'apt_initialize_write_failed_rolled_back')
        after = self.boundary(k, runner, session, answer)
        if fail_restore:
            self.assertEqual(after['cpu']['gpr']['r0'], 0)
            self.assertNotEqual(after['cpu'], before['cpu'])
            del after['cpu']
            del before['cpu']
        self.assertEqual(after, before)
        for handle, obj in before['namespace'].items():
            self.assertIs(handles.objects[handle], obj)

    def reply_restore_failure(self, silent_partial):
        k, runner, session, answer, pc = self.make_fixture()
        assert k.handles is not None and k.thread_state is not None and k.thread_manager is not None
        assert answer.apt_init is not None and runner.uc is not None
        handles, ts, manager, plan, uc = k.handles, k.thread_state, k.thread_manager, answer.apt_init, runner.uc
        before = self.boundary(k, runner, session, answer)
        old_reply = bytes(uc.mem_read(plan.address, 20))
        expected = apt.copy_reply(plan.address, before['next'], before['next'] + 1).payload
        self.assertNotEqual(old_reply[:8], expected[:8])
        self.assertNotEqual(old_reply[16:20], expected[16:20])
        original_write = uc.mem_write
        writes = []
        scene: dict[str, Any] = {}

        def partial_write(address, payload):
            writes.append((address, bytes(payload)))
            if len(writes) == 1:
                scene['refs'] = [handles.objects[h] for h in (before['next'], before['next'] + 1)]
                scene['guest_refs'] = (plan.slot.notification_event.guest_refs, plan.slot.parameter_event.guest_refs)
                original_write(address, payload[:8])
                original_write(address + 16, payload[16:20])
                scene['partial'] = bytes(uc.mem_read(address, 20))
                raise RuntimeError('injected partial reply write')
            if len(writes) == 2:
                if silent_partial:
                    original_write(address, payload[:16])
                    return
                raise RuntimeError('injected reply restoration failure')
            raise AssertionError('unexpected extra reply write')

        rec: dict[str, Any] = {'mode': 'arm'}
        with mock.patch.object(uc, 'mem_write', side_effect=partial_write):
            apt_init_boot.answer_initialize(runner, uc, pc, b'\x32\x00\x00\xef', 'arm', 4, rec, answer, session)
        self.assertEqual(writes, [(plan.address, expected), (plan.address, old_reply)])
        self.assertEqual([ref.type for ref in scene['refs']], ['ServiceEventRef', 'ServiceEventRef'])
        self.assertEqual(scene['guest_refs'], (1, 1))
        self.assertEqual(scene['partial'], expected[:8] + old_reply[8:16] + expected[16:20])
        actual = bytes(uc.mem_read(plan.address, 20))
        self.assertEqual(actual, (old_reply[:16] if silent_partial else scene['partial'][:16]) + expected[16:20])
        self.assertNotEqual(actual, old_reply)
        self.assertEqual(rec['reason'], 'apt_initialize_rollback_failed')
        self.assertFalse(rec['reply_sent'])
        self.assertEqual(runner.stop_category, 'srv_ipc_failclosed')
        failure = rec['reply_write_failure']
        self.assertEqual(failure['error'], 'injected partial reply write')
        self.assertFalse(failure['restoration_confirmed'])
        self.assertIsNone(failure['cpu'])
        self.assertEqual(failure['restore_errors'], ['reply restoration readback mismatch'] if silent_partial
                         else ['reply restoration: injected reply restoration failure'])
        self.assertFalse(plan.committed)
        after = self.boundary(k, runner, session, answer)
        offset = plan.address - ts.slot_base
        before_tls, after_tls = before.pop('tls'), after.pop('tls')
        self.assertEqual(after_tls[:offset], before_tls[:offset])
        self.assertEqual(after_tls[offset + 20:], before_tls[offset + 20:])
        self.assertEqual(after_tls[offset:offset + 20], actual)
        self.assertEqual(after, before)  # full CPU, masks, slot, namespace, waits, mutex, sem and counters
        self.assertEqual(after['cpu']['gpr']['r0'], session.handle)
        self.assertEqual(after['cpu']['gpr']['pc'], pc)
        for handle, obj in before['namespace'].items():
            self.assertIs(handles.objects[handle], obj)
        self.assertIs(manager.waits[2], before['wait'])
        self.assertIs(plan.slot.notification_event, before['event_objects'][0])
        self.assertIs(plan.slot.parameter_event, before['event_objects'][1])
        self.assertEqual([event.guest_refs for event in before['event_objects']], [0, 0])
        self.assertTrue(all(event.service_owned for event in before['event_objects']))
        self.assertFalse(plan.slot.registered)
        self.assertIsNone(plan.slot.pending)
        self.assertFalse(plan.slot.notification_event.signaled)
        self.assertFalse(plan.slot.parameter_event.signaled)

    def test_partial_reply_write_restore_throws(self):
        self.reply_restore_failure(False)

    def test_partial_reply_write_restore_silent_short(self):
        self.reply_restore_failure(True)

    def test_cpu_return_pc_failure_restored(self):
        self.cpu_return_failure(False)

    def test_cpu_return_pc_and_restore_failure_unconfirmed(self):
        self.cpu_return_failure(True)

    def test_second_real_event_allocation_failure_atomic(self):
        self.run_failure('second_alloc')

    def test_partial_slot_and_event_signal_failure_atomic(self):
        self.run_failure('partial_slot')


if __name__ == '__main__':
    unittest.main()
