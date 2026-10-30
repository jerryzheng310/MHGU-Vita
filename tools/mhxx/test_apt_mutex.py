"""First APT mutex Acquire: strong identities, scheduler decision, CPU return undo."""
import copy
import json
import struct
import unittest
from unittest import mock

from unicorn import arm_const as arm
from unicorn.unicorn import UcError

import apt_mutex_3ds as model
import apt_mutex_boot as boot
import code_boot
import cro
import kernel_3ds as kernel
import resource_3ds
import thread_boot
from test_apt_lock import acquire_ref, apt_session, lock_backing
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER


def make_kernel(ps=None, enabled=True):
    ps = ps or kernel.ProcessState.from_exheader(EXHEADER.read_bytes())
    k = kernel.Kernel3DS('minimal-srv-connect', process_state=ps, thread_context='kernel-tls',
        fp_context='kernel-enabled-vfp', threading='create-preempt-core0', srv_protocol='app-notifications',
        resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
        service_handles='apt-a', apt_lock='get-lock-attr0', sync_objects='mutex-create-unlocked', mutex_waits='apt-unlocked' if enabled else 'none')
    k.allocate_main_thread([])
    return k


def fixture():
    k = make_kernel()
    ref = acquire_ref(k, apt_session(k))[1]['handle']
    return k, ref


def prepare(k, handle, low=0xFFFFFFFF, high=0xFFFFFFFF):
    return model.prepare(k, handle, low, high)


class ModelTests(unittest.TestCase):
    def test_actual_owner_held_symmetry_priority_reschedule_and_close_held(self):
        k, h = fixture()
        assert k.thread_state is not None and k.thread_manager is not None and k.handles is not None
        thread, manager, backing = k.thread_state, k.thread_manager, lock_backing(k)
        before_handles = copy.deepcopy(k.handles.as_record())
        plan = prepare(k, h)
        self.assertTrue(plan['ok'])
        model.publish(plan)
        self.assertIs(backing.holding_owner, thread)
        self.assertIn(backing, thread.held_mutexes)
        self.assertEqual((backing.recursion, backing.priority, backing.guest_refs), (1, 48, 1))
        self.assertEqual(manager.priorities[1], manager.nominal_priorities[1])
        decision, = manager.mutex_reschedules
        self.assertTrue(decision['requested'])
        self.assertFalse(decision['context_switch'])
        self.assertEqual(decision['other_ready_thread_ids'], [])
        self.assertEqual(manager.current_id, 1)
        self.assertEqual(manager.status[1], 'Running')
        self.assertEqual(k.handles.created, before_handles['created'])
        json.dumps(manager.as_record(k))  # cycle-safe both directions
        result = k.close_handle(h, 1, 1)
        self.assertTrue(result['ok'])
        self.assertEqual(backing.guest_refs, 0)
        self.assertIs(backing.holding_owner, thread)
        self.assertIn(backing, thread.held_mutexes)
        self.assertEqual(backing.recursion, 1)
        self.assertFalse(backing.destroyed)

    def test_held_self_contended_fake_owner_and_inconsistent_held_reject(self):
        for variant in ('self', 'contended', 'numeric', 'heldset', 'recursion', 'priority'):
            k, h = fixture()
            backing = lock_backing(k)
            assert k.thread_state is not None
            if variant == 'self':
                model.publish(prepare(k, h))
            elif variant == 'contended':
                backing.holding_owner = kernel.ThreadState(0x1FF82200, 2, 1)
                backing.recursion = 1
            elif variant == 'numeric':
                backing.__dict__['holding_owner'] = 1  # deliberately corrupt typed state for refusal test
            elif variant == 'heldset':
                k.thread_state.held_mutexes.add(backing)
            elif variant == 'recursion':
                backing.recursion = 1
            else:
                backing.priority = 48
            before = (backing.as_record(), set(k.thread_state.held_mutexes))
            self.assertFalse(prepare(k, h)['ok'])
            self.assertEqual((backing.as_record(), set(k.thread_state.held_mutexes)), before)

    def test_foreign_wrongkind_closed_timeout_padding_and_defaultoff(self):
        k, h = fixture()
        assert k.handles is not None
        other, foreign = fixture()
        assert other.handles is not None
        fake = other.handles.lookup(foreign)
        assert fake is not None
        k.handles.objects[99] = fake
        for handle in (0, 99, kernel.CUR_THREAD_HANDLE, 1, 2):
            self.assertFalse(prepare(k, handle)['ok'])
        for low, high in ((0, 0), (1, 0), (0xFFFFFFFF, 0), (False, 0xFFFFFFFF)):
            self.assertFalse(prepare(k, h, low, high)['ok'])
        self.assertFalse(model.prepare(k, h, 0xFFFFFFFF, 0xFFFFFFFF, 'thumb', 2)['ok'])
        old = lock_backing(k)
        from apt_lock_3ds import ServiceMutexBacking
        backend = k.service_registry['APT:A'].transport.server_backend
        assert isinstance(backend, kernel.APTServerService)
        backend.lock = ServiceMutexBacking()  # same object_key, NOT same actual object
        self.assertFalse(prepare(k, h)['ok'])
        backend.lock = old
        k.handles.close(h)
        self.assertFalse(prepare(k, h)['ok'])
        k, h = fixture()
        k.mutex_waits = 'none'
        self.assertFalse(prepare(k, h)['ok'])

    def test_app_mutex_is_not_accepted_and_no_namespace_or_buffer_changes(self):
        from test_mutex_3ds import create
        k, h = fixture()
        app = create(k)['handle']
        assert k.handles is not None and k.mutex_registry is not None and k.thread_state is not None
        before = copy.deepcopy((k.handles.as_record(), k.mutex_registry.as_record(), k.thread_state.as_record()))
        self.assertFalse(prepare(k, app)['ok'])
        self.assertEqual((k.handles.as_record(), k.mutex_registry.as_record(), k.thread_state.as_record()), before)
        self.assertTrue(prepare(k, h)['ok'])

    def test_inconsistent_current_priority_or_ready_peer_no_state_changes(self):
        for variant in ('current', 'fake_current', 'status', 'ready', 'priority', 'nominal'):
            k, h = fixture()
            manager = k.thread_manager
            assert manager is not None and k.thread_state is not None
            if variant == 'current':
                manager.current_id = 2
            elif variant == 'fake_current':
                k.thread_state = kernel.ThreadState(manager.primary.slot_base, 1, 0)
            elif variant == 'status':
                manager.status[1] = 'Ready'
            elif variant == 'ready':
                manager.threads[2] = kernel.ThreadState(0x1FF82200, 2, 1)
                manager.status[2] = 'Ready'
                manager.priorities[2] = manager.nominal_priorities[2] = 24
            elif variant == 'priority':
                manager.priorities[1] = -1
            else:
                manager.nominal_priorities[1] = 47
            before = lock_backing(k).as_record()
            self.assertFalse(prepare(k, h)['ok'])
            self.assertEqual(lock_backing(k).as_record(), before)
            self.assertEqual(manager.mutex_reschedules, [])


def native_fixture(poison=0xD3F9A8, fault=None, enabled=True):
    body = bytearray(0x1E7000)
    for i, word in enumerate((0xE59F0078, 0xE59F1078, 0xE3E02000, 0xE3E03000, 0xE59FC070, 0xE12FFF3C, 0xEF00007F)):
        struct.pack_into('<I', body, i * 4, word)
    struct.pack_into('<III', body, 0x80, 0x2E6020, poison, 0x100DD3)
    body[0xDD2:0xDDC] = bytes.fromhex('10b50068e3f150ef10bd')
    body[0x1E4C78:0x1E4C80] = bytes.fromhex('240000ef1eff2fe1')
    exh = bytearray(make_exheader(text=(0x100000, 0x1E5, 0x1E5000), rodata=(0x2E5000, 1, 0x40),
        data=(0x2E6000, 1, 0x100), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x200:0x240] = EXHEADER.read_bytes()[0x200:0x240]
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    ps = kernel.ProcessState.from_exheader(bytes(exh))
    k = make_kernel(ps, enabled)
    h = acquire_ref(k, apt_session(k))[1]['handle']
    struct.pack_into('<I', body, 0x1E6020, h)
    crs = make_crs([(0x100000, 0x1E5000, 0), (0x2E5000, 0x40, 1), (0x2E6000, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(bytes(body), code_boot.parse_exheader(bytes(exh)), cro.parse_cro('/fixture.crs', crs), None, ps)
    runner = code_boot.Runner(layout, bytes(body), 200, 64, 128, k, 'arm11mpcore', 'kernel-enabled-vfp')
    original = boot.return_verified
    before: dict = {}
    def injected(uc, pc):
        before['architecture'] = thread_boot.snapshot(uc)
        reg_write = uc.reg_write
        attempts = 0
        def write(reg, value):
            nonlocal attempts
            attempts += 1
            if fault == 'r0' and attempts == 1:
                raise UcError(7)
            if fault in ('pc', 'restore') and attempts == 2:
                raise UcError(7)
            if fault == 'restore' and attempts >= 3:
                raise UcError(7)
            return reg_write(reg, value)
        with mock.patch.object(uc, 'reg_write', side_effect=write):
            return original(uc, pc)
    with mock.patch.object(boot, 'return_verified', side_effect=injected):
        result = runner.run()
    return k, runner, result, before


class NativeTests(unittest.TestCase):
    def test_arm_bx_thumb_pop_result_architecture_and_r1_padding_poison(self):
        for poison in (0, 0xD3F9A8, 0x12345678, 0xFFFFFFFF):
            k, runner, r, _ = native_fixture(poison)
            self.assertEqual(r['pc_at_stop'], 0x100018)
            call, = r['apt_mutex']['calls']
            self.assertTrue(call['caller_witness']['verified'])
            self.assertEqual(call['architecture_before']['gpr']['r1'], poison)
            expected = copy.deepcopy(call['architecture_before'])
            expected['gpr'].update({'r0': 0, 'pc': 0x2E4C7C})
            self.assertEqual(call['architecture_after'], expected)
            self.assertEqual([(v.get('pc'), v['mode'], v['r0']) for v in call['native_return'][:2]],
                             [(0x2E4C7C, 'arm', 0), (0x100DDA, 'thumb', 0)])
            self.assertTrue(call['native_return'][2]['pop_completed'])
            self.assertTrue(all(call['conserved_state_checks'].values()))
            self.assertEqual(call['exclusive_generation_before'], call['exclusive_generation_after'])
            self.assertTrue(call['no_context_load_or_monitor_clear'])
            self.assertIs(lock_backing(k).holding_owner, k.thread_state)
            self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R0), 0)

    def test_return_register_failures_restore_full_arch_no_half_owner(self):
        for fault in ('r0', 'pc', 'restore'):
            k, runner, r, before = native_fixture(fault=fault)
            self.assertEqual(r['pc_at_stop'], 0x2E4C78)
            detail = r['stop_detail']
            self.assertEqual(detail['restoration_confirmed'], fault != 'restore')
            self.assertTrue(detail['ownership_unchanged'])
            self.assertEqual(detail['reason'], 'mutex_return_rollback_failed' if fault == 'restore' else 'mutex_return_write_failed_rolled_back')
            if fault != 'restore':
                self.assertEqual(thread_boot.snapshot(runner.uc), before['architecture'])
            self.assertIsNone(lock_backing(k).holding_owner)
            self.assertEqual(lock_backing(k).recursion, 0)
            assert k.thread_state is not None and k.thread_manager is not None
            self.assertEqual(k.thread_state.held_mutexes, set())
            self.assertEqual(k.thread_manager.mutex_reschedules, [])
            self.assertEqual(r['apt_mutex']['calls'], [])

    def test_defaultoff_still_stops_wait_without_owner(self):
        k, _, r, _ = native_fixture(enabled=False)
        self.assertEqual(r['pc_at_stop'], 0x2E4C78)
        self.assertIsNone(lock_backing(k).holding_owner)
        self.assertIsNone(r['apt_mutex'])


if __name__ == '__main__':
    unittest.main()
