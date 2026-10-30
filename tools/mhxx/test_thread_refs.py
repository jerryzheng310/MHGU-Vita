"""SVC27 current-thread references: identity, lifecycle and native stores."""
import copy
import struct
import unittest

import code_boot
import cro
import kernel_3ds as kernel
import resource_3ds
import test_kernel_3ds as fixtures
from test_code_boot import make_crs, make_exheader, synth_code

POLICY = 'current-thread-duplicate'


def make_kernel(**kwargs):
    return fixtures.GetThreadIdDispatchTests()._kernel(handle_ops=POLICY, **kwargs)


def answer(k, svc, inputs):
    result = k.dispatch(svc, 0x13157C, 42, inputs)
    assert result is not None
    return result


def duplicate(k, source: int | None = kernel.CUR_THREAD_HANDLE, **extra):
    return answer(k, 0x27, {'source': source, **extra})


def lookup_ref(k, handle):
    assert k.handles is not None
    ref = k.handles.lookup(handle)
    assert isinstance(ref, kernel.ThreadRef)
    return ref


class ThreadReferenceTests(unittest.TestCase):
    def test_aliases_are_distinct_handles_to_the_same_object_not_copies(self):
        k = make_kernel()
        ts = k.thread_state
        assert k.handles is not None and ts is not None and k.thread_id_allocator is not None
        before = copy.deepcopy(ts.as_record())
        one = duplicate(k)
        two = duplicate(k, one['handle'])
        self.assertNotEqual(one['handle'], two['handle'])
        self.assertIs(lookup_ref(k, one['handle']).backing, ts)
        self.assertIs(lookup_ref(k, two['handle']).backing, ts)
        self.assertEqual(k.thread_id_allocator.issued, [1])
        self.assertEqual(ts.as_record(), before)
        self.assertEqual(k.thread_ref_graph()['open_guest_thread_refs'], 2)
        self.assertEqual(two['source_resolution'], 'open current-owned ThreadRef alias')

    def test_get_thread_id_alias_and_pseudo_share_existing_id(self):
        k = make_kernel()
        ref = duplicate(k)
        for source in (kernel.CUR_THREAD_HANDLE, ref['handle']):
            result = answer(k, 0x37, {'thread': source})
            self.assertEqual(result['thread_id'], 1)
            self.assertIs(result['thread_state'], k.thread_state)
        assert k.thread_id_allocator is not None
        self.assertEqual(k.thread_id_allocator.issued, [1])

    def test_closing_one_then_last_alias_keeps_kernel_thread_tls_and_pseudo(self):
        k = make_kernel()
        ts = k.thread_state
        assert ts is not None and k.handles is not None
        before = copy.deepcopy(ts.as_record())
        a = duplicate(k)
        b = duplicate(k, a['handle'])
        for handle, remaining in ((a['handle'], 1), (b['handle'], 0)):
            entry = lookup_ref(k, handle)
            result = answer(k, 0x23, {'handle': handle})
            self.assertEqual(result['closed_kind'], 'ThreadRef')
            self.assertTrue(entry.closed)
            self.assertIsNone(entry.backing)
            self.assertIs(k.thread_state, ts)
            self.assertEqual(ts.as_record(), before)
            self.assertEqual(k.thread_ref_graph()['open_guest_thread_refs'], remaining)
            self.assertEqual(answer(k, 0x37, {'thread': kernel.CUR_THREAD_HANDLE})['thread_id'], 1)
            if remaining:
                self.assertIs(lookup_ref(k, b['handle']).backing, ts)
        self.assertIn('failclosed', duplicate(k, a['handle']))
        self.assertIn('failclosed', answer(k, 0x23, {'handle': b['handle']}))

    def test_wrong_kinds_unknown_missing_and_process_pseudo_have_no_side_effects(self):
        k = make_kernel()
        assert k.handles is not None
        arb = k.handles.allocate('AddressArbiter', 1, 1)
        conn = k.dispatch(kernel.SVC_CONNECT_TO_PORT, 2, 2, {'port_name': 'srv:'})
        assert conn is not None
        backing = resource_3ds.ResourceLimit(0, 0x10000, 'fixture')
        query = k.handles.allocate('ResourceLimitQuery', 3, 3,
                                  session=kernel.ResourceLimitQuery(backing, 3, 3))
        before = copy.deepcopy(k.handles.as_record())
        for source in (None, 0x123456, kernel.CUR_PROCESS_HANDLE, arb.handle, conn['handle'], query.handle):
            with self.subTest(source=source):
                result = duplicate(k, source)
                self.assertIn('failclosed', result)
                self.assertNotIn('result', result)
                self.assertNotIn('handle', result)
                self.assertEqual(k.handles.as_record(), before)
        self.assertEqual(k.thread_ref_duplicates, 0)
        self.assertIn('failclosed', answer(k, 0x23, {'handle': arb.handle}))

    def test_foreign_state_with_same_tid_and_tls_is_rejected_by_identity(self):
        k, other = make_kernel(), make_kernel()
        assert k.handles is not None and other.thread_state is not None
        ref = k.handles.allocate('ThreadRef', 1, 1,
                                session=kernel.ThreadRef(other.thread_state, kernel.CUR_THREAD_HANDLE, 1, 1))
        before = copy.deepcopy(k.handles.as_record())
        self.assertEqual(duplicate(k, ref.handle)['failclosed']['reason'], 'foreign_thread_backing')
        self.assertEqual(answer(k, 0x37, {'thread': ref.handle})['failclosed']['reason'], 'foreign_thread_backing')
        self.assertEqual(answer(k, 0x23, {'handle': ref.handle})['failclosed']['reason'], 'foreign_thread_backing')
        self.assertEqual(k.handles.as_record(), before)

    def test_capacity_failure_does_not_consume_handle_or_reference(self):
        k = make_kernel(capacity=1)
        first = duplicate(k)
        assert k.handles is not None
        before = copy.deepcopy(k.handles.as_record())
        result = duplicate(k, first['handle'])
        self.assertTrue(result['limit'])
        self.assertNotIn('result', result)
        self.assertEqual(k.handles.as_record(), before)
        self.assertEqual(k.thread_ref_graph()['open_guest_thread_refs'], 1)
        self.assertEqual(k.thread_ref_duplicates, 1)

    def test_r0_residue_is_not_a_kernel_input(self):
        k = make_kernel()
        for outptr in (None, 0, 0xFFFFFFFF):
            result = duplicate(k, r0=outptr, outptr=outptr)
            self.assertEqual(result['result'], 0)
            self.assertTrue(result['same_backing_as_current'])

    def test_feature_off_no_thread_and_get_id_gate_remain_closed(self):
        old = kernel.Kernel3DS('minimal-arbiter', thread_context='kernel-tls')
        old.allocate_main_thread([])
        self.assertIsNone(old.dispatch(0x27, 1, 1, {'source': kernel.CUR_THREAD_HANDLE}))
        k = kernel.Kernel3DS('minimal-arbiter', thread_context='kernel-tls', handle_ops=POLICY)
        self.assertEqual(duplicate(k)['failclosed']['reason'], 'no_thread_context')
        self.assertIsNone(k.thread_state)
        k.allocate_main_thread([])
        result = duplicate(k)
        self.assertIsNone(k.dispatch(0x37, 1, 1, {'thread': result['handle']}))
        with self.assertRaises(ValueError):
            kernel.Kernel3DS('minimal-arbiter', handle_ops=POLICY)


# Original caller B137C4..B1381C; only BL relocation/literals and next
# boundary are fixture-adjusted. STR/loads and the wrapper are verbatim.
CALLER = bytes.fromhex(
    '38402de90050a0e340409fe540009fe5005084e500508de5001090e50d00a0e1'
    '6377d8eba01fb0e1ab41df1b00009de520209fe520109fe5000084e50450c4e5'
    '0400a0e10550c4e53840bde880dfdfea7cf5d300eccbc80000001000')
WRAPPER = bytes.fromhex('04002de5270000ef00209de5001082e504d08de21eff2fe1')


def run_fixture(policy=POLICY, invalid_outptr=False):
    body = bytearray(0x200)
    body[:len(CALLER)] = CALLER
    struct.pack_into('<I', body, 0x20, 0xEB000036)  # BL 100100
    struct.pack_into('<I', body, 0x4C, 0xEF00007F)  # next unsupported boundary
    struct.pack_into('<II', body, 0x50, 0x102020, 0x101000)
    if invalid_outptr:
        struct.pack_into('<I', body, 0x1C, 0xE3A00000)  # guest supplies invalid C outptr
    body[0x100:0x100 + len(WRAPPER)] = WRAPPER
    code = bytearray(synth_code(bytes(body)))
    struct.pack_into('<I', code, 0x1000, kernel.CUR_THREAD_HANDLE)
    exh = make_exheader(text=(0x100000, 1, 0x200))
    crs = make_crs([(0x100000, 0x200, 0), (0x101000, 0x40, 1), (0x102000, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(bytes(code), code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None)
    k = kernel.Kernel3DS('minimal-arbiter', thread_context='kernel-tls',
                        thread_queries='current-id', handle_ops=policy)
    k.allocate_main_thread([])
    assert k.handles is not None
    k.handles.allocate('AddressArbiter', 0, 0)  # distinct handle2 versus TID1
    runner = code_boot.Runner(layout, bytes(code), 200, 64, 64, k)
    return k, runner, runner.run()


class NativeDuplicateTests(unittest.TestCase):
    def test_original_wrapper_and_caller_store_with_readback(self):
        k, runner, result = run_fixture()
        self.assertEqual(result['stop_category'], 'svc_unhandled')
        self.assertEqual(result['pc_at_stop'], 0x10004C)
        call = result['handle_ops']['duplicate_calls'][0]
        self.assertEqual(call['new_handle'], 2)
        self.assertTrue(call['same_backing_as_current'])
        self.assertTrue(call['shared_state_unchanged'])
        self.assertTrue(call['all_stores_observed'])
        self.assertTrue(call['all_store_readbacks_match'])
        self.assertEqual([s['matching_store']['pc'] for s in call['native_stores']], [0x10010C, 0x100038])
        self.assertEqual([s['matching_store']['instruction_bytes'] for s in call['native_stores']], ['001082e5', '000084e5'])
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(0x102020, 4)))[0], 2)
        assert k.handles is not None
        ref = lookup_ref(k, 2)
        self.assertIs(ref.backing, k.thread_state)
        self.assertEqual(result['watch_observation_policy']['active'], 0)

    def test_default_off_stops_at_the_same_original_svc(self):
        k, runner, result = run_fixture('none')
        self.assertEqual(result['stop_detail']['svc_immediate'], 0x27)
        self.assertEqual(result['pc_at_stop'], 0x100104)
        self.assertIsNone(result['handle_ops'])
        self.assertEqual(k.thread_ref_duplicates, 0)
        self.assertEqual(bytes(runner.uc.mem_read(0x102020, 4)), bytes(4))

    def test_bad_c_outptr_is_left_for_the_original_guest_store_to_fault(self):
        k, _, result = run_fixture(invalid_outptr=True)
        self.assertEqual(k.thread_ref_duplicates, 1)
        self.assertEqual(result['stop_category'], 'unmapped_access')
        self.assertEqual(result['pc_at_stop'], 0x10010C)
        self.assertFalse(result['handle_ops']['duplicate_calls'][0]['all_stores_observed'])


if __name__ == '__main__':
    unittest.main()
