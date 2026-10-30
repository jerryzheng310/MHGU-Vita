"""Focused real Kernel3DS/ClientSession/ThreadState/Unicorn read-only model tests.

No Runner, synthetic guest execution or original game is run by these fixtures.
"""
import struct
import unittest
from dataclasses import replace
from typing import Any

import apt_glance_3ds as glance
import apt_init_3ds
import kernel_3ds as k3
import resource_3ds
import srv_ipc
import thread_boot
from test_apt_lock import apt_session
from test_service_handles import EXHEADER
from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc


def freeze(value):
    """Snapshot graph values recursively, retaining identities of real objects."""
    if isinstance(value, dict):
        return {key: freeze(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return tuple(freeze(item) for item in value)
    if isinstance(value, (set, frozenset)):
        return frozenset(freeze(item) for item in value)
    if isinstance(value, bytearray):
        return bytes(value)
    if value is None or type(value) in (int, bool, str, bytes, float):
        return value
    return ('object_identity', id(value))


class GlanceTests(unittest.TestCase):
    def setUp(self):
        process = k3.ProcessState.from_exheader(EXHEADER.read_bytes())
        self.k = k3.Kernel3DS('minimal-srv-connect', process_state=process,
            thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
            threading='create-preempt-core0', srv_protocol='app-notifications',
            resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
            service_handles='apt-a', apt_lock='get-lock-attr0',
            sync_objects='mutex-create-unlocked', mutex_waits='apt-unlocked',
            apt_init='application-first')
        self.ts = self.k.allocate_main_thread([])
        self.session = apt_session(self.k)
        self.entry = self.k.service_registry['APT:A']
        backend = self.entry.transport.server_backend
        assert isinstance(backend, k3.APTServerService)
        self.backend: k3.APTServerService = backend
        slot = self.backend.application
        assert slot is not None and process.program_id is not None and self.k.handles is not None
        self.slot: apt_init_3ds.ApplicationFirst = slot
        # Actual existing first-application state, not a reconstructed pending plan.
        self.slot.initialize(0x300, 0, process.program_id)
        for event in (self.slot.notification_event, self.slot.parameter_event):
            ref = apt_init_3ds.ServiceEventRef(event, self.session.owner_pid, 0, 0)
            self.k.handles.allocate('ServiceEventRef', 0, 0, session=ref)
            event.guest_refs += 1
        self.uc: Any = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.mem_map(self.ts.page_start, 0x1000, 3)
        self.uc.mem_map(0x08000000, 0x3000, 3)
        self.uc.mem_map(0x00100000, 0x1000, 5)
        self.uc.mem_write(self.ts.page_start, b'\x95' * 0x1000)
        self.uc.mem_write(0x08000000, b'\xa7' * 0x3000)
        self.target = 0x08000FF0  # fixture only, deliberately crosses a page; never a capture claim
        self.address = self.ts.slot_base + 0x80
        self.table = self.ts.slot_base + 0x180
        self.uc.mem_write(self.address, struct.pack('<3I', *glance.REQUEST_WORDS))
        self.ts.record_write(self.address, 12)
        self.uc.mem_write(self.table, struct.pack('<2I', glance.STATIC_DESCRIPTOR, self.target))
        self.ts.record_write(self.table, 4)
        self.ts.record_kernel_write(self.table + 4, 4, 'fixture actual pointer write')
        self.uc.cpr_write(15, 0, 13, 0, 3, 0, False, self.ts.slot_base)
        self.uc.reg_write(arm.UC_ARM_REG_PC, 0x2E3F38)
        self.uc.reg_write(arm.UC_ARM_REG_R0, self.session.handle)
        self.uc.reg_write(arm.UC_ARM_REG_R7, 0xAABBCCDD)
        self.rebuild_vma()
        self.snap = srv_ipc.RequestSnapshot(self.address, 0x100,
            srv_ipc.IpcWord('header', 0, self.address, True, glance.REQUEST_WORDS[0]),
            tuple(srv_ipc.IpcWord('normal', i, self.address + 4 + i * 4, True, v)
                  for i, v in enumerate(glance.REQUEST_WORDS[1:])))

    def rebuild_vma(self, target_perm=3, target_state: int | None = k3.MEMSTATE_PRIVATE, target_size=0x3000):
        mm = k3.GuestMemoryMap()
        mm.register(self.ts.page_start, 0x1000, 3, k3.MEMSTATE_PRIVATE, 'actual fixture TLS')
        mm.register(0x08000000, target_size, target_perm, target_state, 'actual fixture target')
        mm.register(0x00100000, 0x1000, 5, k3.MEMSTATE_CODE, 'actual fixture code')
        mm.finalize()
        self.k.attach_memory_map(mm)

    def boundary(self):
        k, uc, slot, ts = self.k, self.uc, self.slot, self.ts
        assert k.handles is not None and k.thread_manager is not None
        # Both value snapshots and actual references, including all bytes/masks/events.
        return freeze({
            'cpu': thread_boot.snapshot(uc),
            'memory': [(lo, hi, perm, bytes(uc.mem_read(lo, hi - lo + 1)))
                       for lo, hi, perm in uc.mem_regions()],
            'slot': vars(slot),
            'refs': (slot.pending, slot.notification_event, slot.parameter_event,
                     k.thread_state, self.session, self.backend, k.handles, k.thread_manager),
            'events': [dict(vars(e)) for e in (slot.notification_event, slot.parameter_event)],
            'thread': ts.as_record(),
            'thread_fields': vars(ts),
            'kernel_fields': vars(k),
            'lock': vars(self.backend.lock) if self.backend.lock else None,
            'namespace': tuple((h, id(obj), repr(vars(obj))) for h, obj in k.handles.objects.items()),
            'handles': (k.handles._next_handle, k.handles.created, k.handles.closed),
            'manager': vars(k.thread_manager),
            'backend': vars(self.backend),
            'session': vars(self.session),
            'server_session': vars(self.session.server_session),
            'port': vars(self.session.port),
            'resource': vars(k.resource_limit_state) if k.resource_limit_state else None,
            'counters': k.sync_requests_answered,
            'vma': k.memory_map.as_record() if k.memory_map else None,
        })

    def unchanged_call(self, *, session=None, snapshot=None):
        before = self.boundary()
        result = glance.prepare(self.k, self.session if session is None else session,
                                self.snap if snapshot is None else snapshot, self.uc)
        after = self.boundary()
        self.assertEqual(before, after)
        self.assertFalse(result['reply_sent'])
        if not result['ok']:
            self.assertNotIn('plan', result)
            self.assertNotIn('result', result)
            self.assertNotIn('reply', result)
        return result

    def reject(self, reason=None, **kwargs):
        result = self.unchanged_call(**kwargs)
        self.assertFalse(result['ok'], result)
        if reason:
            self.assertEqual(result['reason'], reason)

    def test_exact_reply_null_handle_padding_and_actual_identities(self):
        result = self.unchanged_call()
        self.assertTrue(result['ok'], result)
        plan = result['plan']
        self.assertIsInstance(plan, glance.GlancePlan)
        for attr, expected in (('kernel', self.k), ('session', self.session), ('backend', self.backend),
                               ('slot', self.slot), ('pending', self.slot.pending), ('thread', self.ts),
                               ('uc', self.uc), ('snapshot', self.snap)):
            self.assertIs(getattr(plan, attr), expected)
        words = (0xE0104, 0, 0, 1, 0, 0x10, 0, 0x04000002, self.target)
        self.assertEqual(plan.reply.wire_words, words)
        self.assertEqual(plan.reply.payload, struct.pack('<9I', *words))
        self.assertEqual(plan.reply.byte_length, 36)
        self.assertEqual(plan.reply.address, self.address)
        reply_record = plan.reply.as_record()
        self.assertIn('hle_ipc.cpp', reply_record['source'])
        self.assertNotIn('Luma', reply_record['source'])
        self.assertEqual(reply_record['scope'], 'read-only Glance reply plan; not sent')
        header = srv_ipc.IpcHeader(words[0])
        self.assertEqual((header.command_id, header.normal_words, header.translate_words), (14, 4, 4))
        self.assertEqual(plan.expected_table, struct.pack('<2I', 0x04000002, self.target))
        self.assertEqual(plan.table_address, self.table)
        self.assertEqual(plan.target_address, self.target)
        self.assertEqual(plan.expected_target_before, b'\xa7' * 4096)
        self.assertEqual(plan.static_payload, bytes(4096))
        self.assertEqual((plan.actual_size, plan.null_guest_handle, plan.handles_to_allocate), (0, 0, 0))
        self.assertEqual(plan.table_provenance, (b'\1' * 4 + bytes(4), bytes(4) + b'\1' * 4))
        self.assertEqual(plan.request_provenance, (b'\1' * 12, bytes(12)))
        self.assertTrue(plan.preserve_pending and plan.preserve_events)
        self.assertIn(self.slot.parameter_event, plan.expected_identities)
        self.assertTrue(all(glance.COMMIT in source or glance.LIBCTRU_COMMIT in source
                            for source in plan.source_references))
        self.assertFalse(hasattr(glance, 'complete'))

    def test_dynamic_pointer_and_event_state_not_inferred(self):
        for target in (0x08000004, 0x08001FFF):
            with self.subTest(target=target):
                self.uc.mem_write(self.table + 4, struct.pack('<I', target))
                self.slot.notification_event.signaled = True
                self.slot.parameter_event.signaled = False
                result = self.unchanged_call()
                self.assertTrue(result['ok'], result)
                self.assertEqual(result['plan'].target_address, target)
                self.assertEqual(result['plan'].reply.wire_words[-1], target)

    def test_foreign_same_name_backend_and_owner_and_closed(self):
        other = GlanceTests()
        other.setUp()
        self.reject(session=other.session)
        self.session.owner_pid += 1
        self.reject('foreign_apt_backend')
        self.session.owner_pid -= 1
        self.session.server_session.owner_pid += 1
        self.reject('foreign_apt_backend')
        self.session.server_session.owner_pid -= 1
        original = self.entry.transport.server_backend
        self.entry.transport.server_backend = k3.APTServerService('get-lock-attr0', 'application-first')
        self.reject('foreign_apt_backend')
        self.entry.transport.server_backend = original
        self.session.closed = True
        self.reject('foreign_apt_backend')
        self.session.closed = False
        self.session.server_session.closed = True
        self.reject('foreign_apt_backend')

    def test_unknown_and_noncanonical_request_and_stale_uc(self):
        for snap in (replace(self.snap, span_limit=12),
                     replace(self.snap, header=replace(self.snap.header, known=False)),
                     replace(self.snap, header=replace(self.snap.header, value=0xE0081)),
                     replace(self.snap, header=replace(self.snap.header, index=1)),
                     replace(self.snap, normal_words=(self.snap.normal_words[0],)),
                     replace(self.snap, translate_words=(self.snap.normal_words[0],)),
                     replace(self.snap, normal_words=(replace(self.snap.normal_words[0], value=True), self.snap.normal_words[1])),
                     replace(self.snap, normal_words=(self.snap.normal_words[0], replace(self.snap.normal_words[1], value=0x800))),
                     replace(self.snap, normal_words=(self.snap.normal_words[0], replace(self.snap.normal_words[1], known=False)))):
            with self.subTest(snap=snap):
                self.reject('invalid_glance_request', snapshot=snap)
        self.uc.mem_write(self.address + 4, struct.pack('<I', 0x301))
        self.reject('stale_request_snapshot')

    def test_known_masks_are_not_engine_zero(self):
        for address, attr in ((self.address, 'initialized'), (self.table, 'initialized'),
                              (self.table + 4, 'kernel_written')):
            mask = getattr(self.ts, attr)
            offset = address - self.ts.slot_base
            original = mask[offset]
            mask[offset] = 0
            self.reject('unknown_request_or_static_table_bytes')
            mask[offset] = original
        self.uc.mem_write(self.table, bytes(8))
        self.ts.initialized[0x180:0x188] = bytes(8)
        self.ts.kernel_written[0x180:0x188] = bytes(8)
        self.reject('unknown_request_or_static_table_bytes')

    def test_descriptors_and_pointer_ranges(self):
        for desc in (0, (4095 << 14) | 2, (4097 << 14) | 2, glance.STATIC_DESCRIPTOR | (1 << 10), 0x4000003):
            self.uc.mem_write(self.table, struct.pack('<2I', desc, self.target))
            self.reject('unsupported_static_descriptor')
        for target in (0, 0xFFFFF001, 0xFFFFFFFF):
            self.uc.mem_write(self.table, struct.pack('<2I', glance.STATIC_DESCRIPTOR, target))
            self.reject('invalid_static_target_range')
        for target in (0x06000000, 0x08002800, 0x00100000):
            self.uc.mem_write(self.table, struct.pack('<2I', glance.STATIC_DESCRIPTOR, target))
            self.reject('static_target_not_mapped_guest_rw')

    def test_full_range_uc_and_vma_permissions(self):
        self.uc.mem_protect(0x08001000, 0x1000, 1)
        self.reject('static_target_not_mapped_guest_rw')
        self.uc.mem_protect(0x08001000, 0x1000, 3)
        for perm, state, size in ((1, k3.MEMSTATE_PRIVATE, 0x3000),
                                 (7, k3.MEMSTATE_PRIVATE, 0x3000),
                                 (3, None, 0x3000), (3, k3.MEMSTATE_PRIVATE, 0x1000)):
            self.rebuild_vma(perm, state, size)
            self.reject('static_target_not_mapped_guest_rw')
        self.rebuild_vma()
        self.uc.mem_unmap(0x08001000, 0x1000)
        self.reject('static_target_not_mapped_guest_rw')

    def test_current_tls_and_nonexclusive_identity(self):
        self.uc.cpr_write(15, 0, 13, 0, 3, 0, False, self.ts.slot_base + 0x200)
        self.reject('current_tpidruro_mismatch')
        self.uc.cpr_write(15, 0, 13, 0, 3, 0, False, self.ts.slot_base)
        manager = self.k.thread_manager
        assert manager is not None
        manager.status[self.ts.thread_id] = 'Ready'
        self.reject('invalid_current_thread_tls')
        manager.status[self.ts.thread_id] = 'Running'
        manager.current_id += 1
        self.reject('invalid_current_thread_tls')
        manager.current_id -= 1
        manager.threads[99] = self.ts
        self.reject('nonexclusive_tls_slots')
        del manager.threads[99]
        self.ts.slot_index = 1
        self.reject('nonexclusive_tls_slots')

    def test_overlap_current_page_table_reply_other_slot(self):
        for target in (self.ts.page_start - 0x800, self.ts.slot_base, self.address, self.table,
                       self.ts.slot_base + 0x200, self.ts.page_start + 0xFFF):
            self.uc.mem_write(self.table + 4, struct.pack('<I', target))
            self.reject('static_target_overlaps_tls_page')

    def test_pending_variants_and_missing_slot(self):
        original = self.slot.pending
        assert original is not None
        for key, values in (('sender_id', (1, False)), ('destination_id', (0x301,)),
                            ('signal', (0, 8, 9, 2, True)), ('buffer', (b'x',)),
                            ('object', (self.slot.parameter_event,))):
            for value in values:
                self.slot.pending = {**original, key: value}
                self.reject('unsupported_pending_parameter')
        self.slot.pending = None
        self.reject('unsupported_pending_parameter')
        self.slot.pending = original
        self.slot.registered = False
        self.reject('unsupported_application_state')

    def test_owned_secondary_current_thread_not_hardcoded_main_tls(self):
        manager = self.k.thread_manager
        allocator = self.k.thread_id_allocator
        assert manager is not None and allocator is not None
        primary = self.ts
        tid = allocator.allocate()
        child = k3.ThreadState(primary.slot_base + 0x200, tid, 1,
                               {'source': 'fixture actual kernel ThreadIdAllocator'})
        manager.threads[tid] = child
        manager.status[primary.thread_id] = 'Ready'
        manager.status[tid] = 'Running'
        manager.priorities[tid] = 24
        manager.nominal_priorities[tid] = 24
        manager.current_id = tid
        self.k.thread_state = child
        self.ts = child
        self.address, self.table = child.slot_base + 0x80, child.slot_base + 0x180
        self.uc.mem_write(self.address, struct.pack('<3I', *glance.REQUEST_WORDS))
        self.uc.mem_write(self.table, struct.pack('<2I', glance.STATIC_DESCRIPTOR, self.target))
        child.record_write(self.address, 12)
        child.record_write(self.table, 8)
        self.uc.cpr_write(15, 0, 13, 0, 3, 0, False, child.slot_base)
        self.snap = replace(self.snap, command_buffer=self.address,
            header=replace(self.snap.header, address=self.address),
            normal_words=tuple(replace(w, address=self.address + 4 + 4 * i)
                               for i, w in enumerate(self.snap.normal_words)))
        result = self.unchanged_call()
        self.assertTrue(result['ok'], result)
        self.assertIs(result['plan'].thread, child)
        self.assertTrue(any(obj is primary for obj in result['plan'].expected_identities))
        # A different real ThreadState claiming the same slot must fail closed.
        duplicate = k3.ThreadState(child.slot_base, allocator.allocate(), 1)
        manager.threads[duplicate.thread_id] = duplicate
        self.reject('nonexclusive_tls_slots')

    def test_null_handle_needs_no_namespace_capacity_and_kernel_known_is_distinct(self):
        handles = self.k.handles
        assert handles is not None
        handles.capacity = handles.open_count
        handles._next_handle = 0xFFFFFFFF
        self.ts.initialized[0x80:0x8C] = bytes(12)
        self.ts.record_kernel_write(self.address, 12, 'fixture actual request bytes already written')
        self.ts.initialized[0x180:0x184] = bytes(4)
        self.ts.record_kernel_write(self.table, 4, 'fixture actual descriptor bytes already written')
        result = self.unchanged_call()
        self.assertTrue(result['ok'], result)
        self.assertEqual(result['plan'].request_provenance, (bytes(12), b'\1' * 12))
        self.assertEqual(result['plan'].table_provenance, (bytes(8), b'\1' * 8))
        self.assertEqual(result['plan'].handles_to_allocate, 0)

    def test_actual_closed_service_reference_and_tls_permissions(self):
        self.uc.mem_protect(self.ts.page_start, 0x1000, 1)
        self.reject('tls_reply_or_table_not_rw')
        self.uc.mem_protect(self.ts.page_start, 0x1000, 3)
        result = self.k.close_handle(self.session.handle, 0, 0)
        self.assertTrue(result['ok'], result)
        self.reject('foreign_apt_backend')

    def test_plan_only_expected_identity_not_late_validation_token(self):
        plan = self.unchanged_call()['plan']
        original = self.slot.pending
        assert original is not None
        self.slot.pending = dict(original)
        fresh = self.unchanged_call()['plan']
        self.assertIs(plan.pending, original)
        self.assertIsNot(plan.pending, fresh.pending)
        self.assertEqual(plan.reply.payload, fresh.reply.payload)
        self.assertTrue(any('stale-plan' in s for s in plan.unsupported_cases))


if __name__ == '__main__':
    unittest.main()
