"""Narrow unlocked mutex object lifecycle and original CPU store evidence."""
import copy
import struct
import unittest

import code_boot
import cro
import kernel_3ds as kernel
import mutex_3ds
import resource_3ds
import system_3ds
from test_code_boot import (
    REAL_EXHEADER_KERNEL_CAPS,
    make_crs,
    make_exheader,
    synth_code,
)
from test_thread_refs import answer, duplicate, make_kernel

POLICY = 'mutex-create-unlocked'


def mutex_kernel(**kwargs):
    backing = resource_3ds.ResourceLimit(0, 0x5000000, 'fixture explicit category0')
    return make_kernel(sync_objects=POLICY, resource_limit_state=backing, **kwargs)


def create(k, initial: int | None = 0, **extra):
    return answer(k, 0x13, {'initial_locked': initial, **extra})


class MutexObjectTests(unittest.TestCase):
    def test_typed_unlocked_identity_owner_count_not_bytes(self):
        k = mutex_kernel()
        assert k.handles is not None and k.mutex_registry is not None and k.thread_state is not None
        before = copy.deepcopy(k.thread_state.as_record())
        one, two = create(k), create(k)
        a, b = k.handles.lookup(one['handle']), k.handles.lookup(two['handle'])
        assert isinstance(a, mutex_3ds.MutexRef) and isinstance(b, mutex_3ds.MutexRef)
        assert a.backing is not None and b.backing is not None
        self.assertIsNot(a.backing, b.backing)
        self.assertIs(a.backing.registry.application, k.resource_limit_state)
        self.assertEqual((a.backing.created_by_thread, a.backing.holding_owner, a.backing.recursion,
                          a.backing.waiters, a.backing.priority), (1, None, 0, (), None))
        self.assertEqual(k.mutex_registry.as_record()['current'], 2)
        self.assertEqual(k.thread_state.as_record(), before)
        assert k.thread_id_allocator is not None
        self.assertEqual(k.thread_id_allocator.issued, [1])

    def test_locked_noncanonical_and_missing_failclosed_no_result_or_state_changes(self):
        k = mutex_kernel()
        assert k.handles is not None and k.mutex_registry is not None
        before = (k.handles.as_record(), k.mutex_registry.as_record())
        for initial in (1, 2, 0xFFFFFFFF, -1, None, False):
            with self.subTest(initial=initial):
                r = create(k, initial)
                self.assertEqual(r['service'], 'CreateMutex')
                self.assertIn('failclosed', r)
                self.assertNotIn('result', r)
                self.assertNotIn('handle', r)
                self.assertEqual((k.handles.as_record(), k.mutex_registry.as_record()), before)
        self.assertIn('failclosed', answer(k, 0x13, {}))

    def test_maximum32_reuse_and_handle_full_or_namespace_failure_have_no_leaks(self):
        k = mutex_kernel()
        assert k.handles is not None and k.mutex_registry is not None
        handles = [create(k)['handle'] for _ in range(32)]
        before = (k.handles.as_record(), k.mutex_registry.as_record())
        self.assertTrue(create(k)['limit'])
        self.assertEqual((k.handles.as_record(), k.mutex_registry.as_record()), before)
        self.assertEqual(answer(k, 0x23, {'handle': handles[0]})['closed_kind'], 'Mutex')
        self.assertEqual(create(k)['result'], 0)
        for full in (True, False):
            k = mutex_kernel(capacity=1)
            assert k.handles is not None and k.mutex_registry is not None
            if full:
                k.handles.allocate('AddressArbiter', 0, 0)
            else:
                k.handles._next_handle = kernel.CUR_THREAD_HANDLE
            before = (k.handles.as_record(), k.mutex_registry.as_record())
            r = create(k)
            self.assertTrue(r['limit'])
            self.assertNotIn('result', r)
            self.assertEqual((k.handles.as_record(), k.mutex_registry.as_record()), before)
            self.assertEqual(k.mutex_creates, 0)

    def test_close_last_ref_only_releases_object_not_thread_alias_or_commit(self):
        k = mutex_kernel()
        assert k.handles is not None and k.mutex_registry is not None and k.thread_state is not None
        assert k.resource_limit_state is not None
        backing_ledger = copy.deepcopy(k.resource_limit_state.as_record())
        ts = copy.deepcopy(k.thread_state.as_record())
        thread_alias = duplicate(k)['handle']
        a = create(k)
        ref = k.handles.lookup(a['handle'])
        assert isinstance(ref, mutex_3ds.MutexRef) and ref.backing is not None
        backing = ref.backing
        # Internal typed handle reference tests count by backing. No DuplicateMutex SVC is implemented.
        alias = k.handles.allocate('Mutex', 1, 1, session=mutex_3ds.MutexRef(backing, 1, 1))
        self.assertEqual(len(k.mutex_registry.live), 1)
        self.assertEqual(backing.guest_refs, 2)
        for handle, remaining in ((a['handle'], 1), (alias.handle, 0)):
            r = answer(k, 0x23, {'handle': handle})
            self.assertEqual(r['closed_kind'], 'Mutex')
            self.assertEqual(len(k.mutex_registry.live), remaining)
            self.assertEqual(backing.destroyed, not remaining)
            self.assertEqual(k.thread_state.as_record(), ts)
            self.assertEqual(k.resource_limit_state.as_record(), backing_ledger)
            self.assertEqual(answer(k, 0x37, {'thread': thread_alias})['thread_id'], 1)
        self.assertIsNone(ref.backing)
        self.assertIn('failclosed', answer(k, 0x23, {'handle': alias.handle}))
        self.assertEqual(k.resource_limit_closes, 0)

    def test_wrong_kind_duplicate_mutex_and_default_off(self):
        k = mutex_kernel()
        assert k.handles is not None
        arb = k.handles.allocate('AddressArbiter', 0, 0)
        self.assertIn('failclosed', answer(k, 0x23, {'handle': arb.handle}))
        m = create(k)
        self.assertIn('failclosed', duplicate(k, m['handle']))
        self.assertIsNone(make_kernel().dispatch(0x13, 0, 0, {'initial_locked': 0}))
        for svc in (0x14, 0x24, 0x25):
            self.assertIsNone(k.dispatch(svc, 0, 0, {'handle': m['handle']}))
        with self.assertRaises(ValueError):
            kernel.Kernel3DS('minimal-arbiter', sync_objects=POLICY)
        with self.assertRaises(ValueError):
            mutex_3ds.MutexRegistry(resource_3ds.ResourceLimit(1, 0x10000, 'wrong category'))

    def test_r0_is_not_kernel_input_and_no_thread_is_not_created(self):
        k = mutex_kernel()
        for outptr in (0, 0xFFFFFFFF, None):
            self.assertEqual(create(k, r0=outptr, outptr=outptr)['result'], 0)
        k.thread_state = None
        self.assertIn('failclosed', create(k))
        self.assertIsNone(k.thread_state)


WRAPPER = bytes.fromhex('04002de5130000ef00209de5001082e504d08de21eff2fe1')
# Original 82FFC8..82FFE4, with BL relocated. Original two loads/stores retained.
CALLER = bytes.fromhex('0d00a0e100108de55c05e4eba01fb0e10200001a00209de50000a0e3002084e5')


def run_fixture(policy=POLICY, initial=0, invalid_outptr=False, close=False):
    body = bytearray(0x200)
    struct.pack_into('<III', body, 0, 0xE59F4070, 0xE3A01000 | initial, 0xE24DD004)
    body[0xC:0xC + len(CALLER)] = CALLER
    struct.pack_into('<I', body, 0x14, 0xEB000039)  # actual BL100100 (witness)
    struct.pack_into('<I', body, 0x2C, 0xEF00007F)  # next unknown after caller STR
    if close:
        struct.pack_into('<III', body, 0x2C, 0xE1A00002, 0xEF000023, 0xEF00007F)
    struct.pack_into('<I', body, 0x78, 0x102020)
    if invalid_outptr:
        struct.pack_into('<I', body, 0xC, 0xE3A00000)
    body[0x100:0x100 + len(WRAPPER)] = WRAPPER
    code = synth_code(bytes(body))
    exh = make_exheader(text=(0x100000, 1, 0x200), kernel_caps=REAL_EXHEADER_KERNEL_CAPS)
    exh_bytes = bytearray(exh)
    exh_bytes[0x20E] = 0x30  # explicit Dev2 Application capacity, valid process context
    exh = bytes(exh_bytes)
    ps = kernel.ProcessState.from_exheader(exh)
    crs = make_crs([(0x100000, 0x200, 0), (0x101000, 0x40, 1), (0x102000, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(code, code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None, ps)
    k = kernel.Kernel3DS('minimal-srv-connect', thread_context='kernel-tls', process_state=ps,
                        sync_objects=policy, resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
                        resource_limits='application-commit',
                        system_state=system_3ds.select_profile(exh, 'old3ds-exheader'))
    k.allocate_main_thread([])
    assert k.handles is not None
    k.handles.allocate('AddressArbiter', 0, 0)  # returned handle != objectid or TID
    runner = code_boot.Runner(layout, code, 200, 64, 64, k)
    return k, runner, runner.run()


class NativeMutexTests(unittest.TestCase):
    def test_original_two_str_readback_no_other_register_or_shared_state_changes(self):
        k, runner, r = run_fixture()
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['pc_at_stop'], 0x10002C)
        call = r['sync_objects']['create_calls'][0]
        self.assertTrue(call['shared_state_unchanged'])
        self.assertTrue(call['all_stores_observed'])
        self.assertTrue(call['all_store_readbacks_match'])
        self.assertEqual([s['matching_store']['pc'] for s in call['native_stores']], [0x10010C, 0x100028])
        self.assertEqual([s['matching_store']['instruction_bytes'] for s in call['native_stores']], ['001082e5', '002084e5'])
        self.assertEqual(int.from_bytes(runner.uc.mem_read(0x102020, 4), 'little'), call['new_handle'])
        self.assertNotEqual(call['new_handle'], 1)
        handled = next(s for s in r['handled_svcs'] if s['name'] == 'CreateMutex')
        self.assertEqual(handled['outptr_at_svc'], call['outptr_r0_observer_only'])
        for name, before in call['registers_before'].items():
            if name not in ('r0', 'r1', 'pc'):
                self.assertEqual(call['registers_after'][name], before, name)
        self.assertEqual(r['watch_observation_policy']['active'], 0)
        self.assertEqual(k.mutex_creates, 1)

    def test_native_close_uses_mutex_record_not_resource_ledger_fields(self):
        k, _, r = run_fixture(close=True)
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['pc_at_stop'], 0x100034)
        self.assertEqual(k.mutex_closes, 1)
        self.assertEqual(k.resource_limit_closes, 0)
        self.assertEqual(r['sync_objects']['registry_at_end']['current'], 0)
        call = r['sync_objects']['close_calls'][0]
        self.assertTrue(call['shared_state_unchanged'])
        self.assertGreater(call['shared_state_before']['app_commit'], 0)
        self.assertEqual(call['shared_state_before']['app_commit'], call['shared_state_after']['app_commit'])

    def test_default_off_locked_refusal_and_bad_outptr_fault_at_native_store(self):
        k, _, r = run_fixture('none')
        self.assertEqual(r['stop_detail']['svc_immediate'], 0x13)
        self.assertIsNone(r['sync_objects'])
        self.assertEqual(k.mutex_creates, 0)
        k, _, r = run_fixture(initial=1)
        self.assertEqual(r['stop_category'], 'sync_objects_failclosed')
        self.assertEqual(k.mutex_creates, 0)
        k, _, r = run_fixture(invalid_outptr=True)
        self.assertEqual(r['stop_category'], 'unmapped_access')
        self.assertEqual(r['pc_at_stop'], 0x10010C)
        self.assertEqual(k.mutex_creates, 1)
        self.assertFalse(r['sync_objects']['create_calls'][0]['all_stores_observed'])


if __name__ == '__main__':
    unittest.main()
