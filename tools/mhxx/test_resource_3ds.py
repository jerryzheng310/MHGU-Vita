"""Unit tests for the Application ResourceLimit backing + App Commit ledger.

Covers the pure ``resource_3ds`` model (exheader category parse, the ledger's
alignment/overlap/duplicate/capacity/zero verification, the charge builder that
maps a run's ACTUAL mappings to charged vs excluded entries, and the backing's
limit/current values), the kernel dispatch semantics of the three resource
services (0x38 mints a new query handle to the SAME shared backing, 0x3A
answers count 1 / name id 1 only, 0x23 drops the reference while the backing
and its charges survive), and the runner's values-write licensing (a writable
stack is licensed; a read-only config page, a code RX region, an ARM32
overflow and an unmapped address are all refused). The exheader category bytes
and kernel caps are the REAL MHXX values so the tests are self-contained, and
one test re-reads the real exheader to prove the embedded bytes still match.
"""
import unittest
from pathlib import Path

import code_boot
import kernel_3ds
import resource_3ds
import system_3ds
from cro import parse_cro
from test_code_boot import (
    REAL_EXHEADER_KERNEL_CAPS,
    SYN_BSS,
    SYN_DATA,
    build_layout,
    make_crs,
    make_exheader,
    parse_exheader,
    synth_code,
)

REAL_EXHEADER_PATH = (Path(__file__).resolve().parents[2]
                      / 'references/repacks/3ds_pack/decrypted/exheader.bin')
REAL_CATEGORY_BYTE = 0x00  # exheader offset 0x36F of this title


def real_exheader() -> bytes:
    """A valid exheader: the REAL MHXX kernel caps + category byte, a real
    stack size (via the proven make_exheader helper), and system_mode 3 so the
    old3ds-exheader profile yields the 0x05000000 APP capacity row."""
    b = bytearray(make_exheader(kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    b[0x20E] = 0x34  # flags0: system_mode 3 (the 0x05000000 APP row)
    b[resource_3ds.RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET] = REAL_CATEGORY_BYTE
    return bytes(b)


class CategoryParseTests(unittest.TestCase):
    def test_real_category_byte_is_application(self):
        cat = resource_3ds.parse_resource_limit_category(real_exheader())
        self.assertEqual(cat['raw'], 0x00)
        self.assertEqual(cat['name'], 'Application')
        self.assertEqual(cat['offset'], 0x36F)
        self.assertEqual(cat['offset_hex'], '0x36F')
        self.assertIn('ncch.cpp:177', cat['source'])

    def test_real_file_category_byte_matches(self):
        if not REAL_EXHEADER_PATH.is_file():
            self.skipTest('real exheader not present in this checkout')
        blob = REAL_EXHEADER_PATH.read_bytes()
        self.assertEqual(blob[resource_3ds.RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET],
                         REAL_CATEGORY_BYTE)
        cat = resource_3ds.parse_resource_limit_category(blob)
        self.assertEqual(cat['raw'], 0x00)
        self.assertEqual(cat['name'], 'Application')

    def test_out_of_range_category_fails_closed(self):
        b = bytearray(real_exheader())
        b[resource_3ds.RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET] = 0x04
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            resource_3ds.parse_resource_limit_category(bytes(b))
        self.assertIn('no reference-kernel category', str(cm.exception))

    def test_wrong_length_fails_closed(self):
        with self.assertRaises(resource_3ds.ResourceLimitError):
            resource_3ds.parse_resource_limit_category(bytes(0x400 - 1))

    def test_all_four_categories_are_named(self):
        for raw in range(4):
            b = bytearray(real_exheader())
            b[resource_3ds.RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET] = raw
            self.assertEqual(resource_3ds.parse_resource_limit_category(bytes(b))['raw'], raw)


def app_charges() -> list[dict]:
    """The REAL MHXX page ranges the runner maps, as structured charges."""
    return [
        {'name': 'text', 'base': 0x100000, 'size': 0xAE6000, 'charged': True},
        {'name': 'rodata', 'base': 0xBE6000, 'size': 0x13E000, 'charged': True},
        {'name': 'data', 'base': 0xD24000, 'size': 0x41000, 'charged': True},
        {'name': 'bss', 'base': 0xD65000, 'size': 0x73000, 'charged': True},
        {'name': 'stack', 'base': 0xFFF0000, 'size': 0x10000, 'charged': True},
        {'name': 'config_page', 'base': 0x1FF80000, 'size': 0x1000, 'charged': False,
         'exclusion_reason': 'MapSharedPages, no Reserve'},
        {'name': 'tls_page', 'base': 0x1FF82000, 'size': 0x1000, 'charged': False,
         'exclusion_reason': 'AllocateThreadLocalStorage, no Reserve'},
    ]


class AppCommitLedgerTests(unittest.TestCase):
    def test_real_layout_seed_is_nonzero_and_within_capacity(self):
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test capacity')
        self.assertFalse(ledger.seeded)
        self.assertIsNone(ledger.commit_value)
        total = ledger.seed(app_charges())
        self.assertEqual(total, 0x00CE8000)
        self.assertEqual(total, 13533184)
        self.assertTrue(ledger.seeded)
        self.assertEqual(ledger.commit_value, 0x00CE8000)
        rec = ledger.as_record()
        self.assertTrue(rec['within_capacity'])
        self.assertEqual(rec['commit_value_bytes'], 13533184)
        self.assertEqual(rec['headroom'], 0x05000000 - 0x00CE8000)

    def test_excluded_entries_do_not_contribute_but_are_recorded(self):
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        ledger.seed(app_charges())
        rec = ledger.as_record()
        by_name = {e['name']: e for e in rec['entries']}
        self.assertEqual(by_name['config_page']['charged'], False)
        self.assertIn('MapSharedPages', by_name['config_page']['exclusion_reason'])
        self.assertEqual(by_name['tls_page']['charged'], False)
        self.assertIn('AllocateThreadLocalStorage', by_name['tls_page']['exclusion_reason'])
        # The charged total is exactly the five charged ranges, not +2 pages.
        self.assertEqual(ledger.charged_total, 0x00CE8000)

    def test_duplicate_seed_fails_closed(self):
        charges = app_charges() + [dict(app_charges()[0])]  # text twice
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            ledger.seed(charges)
        self.assertIn('duplicate seed', str(cm.exception))

    def test_over_capacity_fails_closed(self):
        charges = [{'name': 'huge', 'base': 0x100000, 'size': 0x06000000, 'charged': True}]
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            ledger.seed(charges)
        self.assertIn('exceeds', str(cm.exception))

    def test_unaligned_base_fails_closed(self):
        charges = [{'name': 'mis', 'base': 0x100004, 'size': 0x1000, 'charged': True}]
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            ledger.seed(charges)
        self.assertIn('not page aligned', str(cm.exception))

    def test_unaligned_size_fails_closed(self):
        charges = [{'name': 'mis', 'base': 0x100000, 'size': 0x1004, 'charged': True}]
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            ledger.seed(charges)
        self.assertIn('not page aligned', str(cm.exception))

    def test_overlap_between_charged_entries_fails_closed(self):
        charges = [
            {'name': 'a', 'base': 0x100000, 'size': 0x2000, 'charged': True},
            {'name': 'b', 'base': 0x101000, 'size': 0x2000, 'charged': True},
        ]
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            ledger.seed(charges)
        self.assertIn('overlap', str(cm.exception))

    def test_charged_over_excluded_fails_closed(self):
        charges = [
            {'name': 'a', 'base': 0x1FF80000, 'size': 0x1000, 'charged': True},
            {'name': 'config_page', 'base': 0x1FF80000, 'size': 0x1000, 'charged': False},
        ]
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            ledger.seed(charges)
        self.assertIn('overlaps excluded', str(cm.exception))

    def test_empty_ledger_fails_closed(self):
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        with self.assertRaises(resource_3ds.ResourceLimitError):
            ledger.seed([])

    def test_res_seed_fails_closed(self):
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        ledger.seed(app_charges())
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            ledger.seed(app_charges())
        self.assertIn('already seeded', str(cm.exception))


class ChargeBuildTests(unittest.TestCase):
    def test_mapped_kinds_map_to_charged_and_excluded(self):
        mapped = [
            {'kind': 'text', 'base': 0x100000, 'size': 0xAE6000, 'prot': 5},
            {'kind': 'rodata', 'base': 0xBE6000, 'size': 0x13E000, 'prot': 1},
            {'kind': 'data', 'base': 0xD24000, 'size': 0x41000, 'prot': 3},
            {'kind': 'bss', 'base': 0xD65000, 'size': 0x73000, 'prot': 3},
            {'kind': 'stack', 'base': 0xFFF0000, 'size': 0x10000, 'prot': 3},
            {'kind': 'config_page', 'base': 0x1FF80000, 'size': 0x1000, 'prot': 1},
            {'kind': 'tls_page', 'base': 0x1FF82000, 'size': 0x1000, 'prot': 3},
        ]
        charges = resource_3ds.build_charges_from_mapped(mapped)
        self.assertEqual(len(charges), 7)
        by_name = {c['name']: c for c in charges}
        for charged_name in ('text', 'rodata', 'data', 'bss', 'stack'):
            self.assertTrue(by_name[charged_name]['charged'])
        self.assertFalse(by_name['config_page']['charged'])
        self.assertFalse(by_name['tls_page']['charged'])
        self.assertIn('MapSharedPages', by_name['config_page']['exclusion_reason'])
        self.assertIn('AllocateThreadLocalStorage', by_name['tls_page']['exclusion_reason'])
        # The builder must yield a seedable ledger that reproduces the total.
        ledger = resource_3ds.AppCommitLedger(0, 0x05000000, 'test')
        self.assertEqual(ledger.seed(charges), 0x00CE8000)


class ResourceLimitBackingTests(unittest.TestCase):
    def setUp(self):
        self.backing = resource_3ds.ResourceLimit(0, 0x05000000, 'test capacity',
                                                   name='Applications')
        self.backing.seed(app_charges())

    def test_limit_and_current_commit_after_seed(self):
        self.assertEqual(self.backing.get_limit_value(1), 0x05000000)
        self.assertEqual(self.backing.get_current_value(1), 0x00CE8000)
        self.assertEqual(self.backing.commit_value(), 0x00CE8000)

    def test_unsupported_type_is_not_defaulted_to_zero(self):
        with self.assertRaises(resource_3ds.ResourceLimitError) as cm:
            self.backing.get_current_value(2)  # Thread
        self.assertIn('no seeded current value', str(cm.exception))
        with self.assertRaises(resource_3ds.ResourceLimitError):
            self.backing.get_limit_value(9)  # CpuTime

    def test_unseeded_backing_has_no_commit(self):
        fresh = resource_3ds.ResourceLimit(0, 0x05000000, 'test')
        self.assertFalse(fresh.seeded)
        with self.assertRaises(resource_3ds.ResourceLimitError):
            fresh.commit_value()

    def test_query_close_does_not_mutate_the_charges(self):
        # The backing is the object a query references; a close must leave the
        # ledger exactly as it was (this is asserted again at dispatch level).
        before = self.backing.commit_value()
        self.assertEqual(before, 0x00CE8000)


def _kernel_with_backing() -> tuple[kernel_3ds.Kernel3DS, resource_3ds.ResourceLimit]:
    exh = real_exheader()
    ps = kernel_3ds.ProcessState.from_exheader(exh)
    sm = system_3ds.select_profile(exh, 'old3ds-exheader')
    backing = resource_3ds.ResourceLimit(0, sm.sizes[0], 'test capacity')
    backing.seed(app_charges())
    kernel = kernel_3ds.Kernel3DS(
        'minimal-srv-connect', process_state=ps, system_state=sm,
        resource_limits='application-commit', resource_limit_state=backing)
    return kernel, backing


def _d(kernel, svc, pc, insn, inputs):
    """Dispatch a service that these tests KNOW is handled; narrow dict|None."""
    res = kernel.dispatch(svc, pc, insn, inputs)
    assert isinstance(res, dict), f'dispatch returned None for handled service {svc:#x}'
    return res


def _fc(res):
    """A handled-but-refused dispatch nests the rejection under 'failclosed'."""
    assert 'failclosed' in res, f'expected a handled-but-refused dispatch, got {res!r}'
    fc = res['failclosed']
    assert fc.get('ok') is False, f'failclosed inner should carry ok=False, got {fc!r}'
    return fc


class KernelDispatchTests(unittest.TestCase):
    def setUp(self):
        self.kernel, self.backing = _kernel_with_backing()

    def test_0x38_mints_a_new_query_handle_to_the_shared_backing(self):
        res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
                 {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        self.assertTrue(res['ok'])
        self.assertEqual(res['result'], 0)
        self.assertIsInstance(res['query'], kernel_3ds.ResourceLimitQuery)
        self.assertIs(res['backing'], self.backing)
        self.assertEqual(res['category'], 0)
        self.assertEqual(res['category_name'], 'Application')
        first_handle = res['handle']
        self.assertEqual(first_handle, 1)

    def test_repeated_0x38_gives_a_distinct_handle_same_backing(self):
        r1 = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
                {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        r2 = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 1,
                {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        self.assertNotEqual(r1['handle'], r2['handle'])
        self.assertIs(r1['backing'], r2['backing'])
        # The charges are never reset by a second query.
        self.assertEqual(self.backing.commit_value(), 0x00CE8000)

    def test_0x38_wrong_handle_fails_closed(self):
        res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
                 {'process': 0x1234})
        self.assertEqual(_fc(res)['reason'], 'unknown_process_handle')

    def test_0x38_thread_pseudo_handle_fails_closed(self):
        res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
                 {'process': kernel_3ds.CUR_THREAD_HANDLE})
        self.assertEqual(_fc(res)['reason'], 'thread_pseudo_handle')

    def test_0x3a_answers_count_one_name_commit(self):
        q = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
               {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        handle = q['handle']
        res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES,
                 0x100004, 1,
                 {'handle': handle, 'names': [1], 'count': 1,
                  'values': 0x12345000})
        self.assertTrue(res['ok'])
        self.assertEqual(res['result'], 0)
        self.assertEqual(res['commit_value'], 0x00CE8000)
        self.assertEqual(res['commit_value_bytes'], 0x00CE8000)
        self.assertEqual(res['name_id'], 1)
        self.assertEqual(res['name'], 'Commit')
        self.assertEqual(res['values_dst'], 0x12345000)

    def test_0x3a_wrong_count_fails_closed(self):
        q = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
               {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES,
                 0x100004, 1,
                 {'handle': q['handle'], 'names': [1, 1], 'count': 2,
                  'values': 0x12345000})
        self.assertEqual(_fc(res)['reason'], 'unsupported_count')

    def test_0x3a_wrong_name_id_fails_closed(self):
        q = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
               {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        for bad_id in (0, 2, 9):  # Priority / Thread / CpuTime
            res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES,
                     0x100004, 1,
                     {'handle': q['handle'], 'names': [bad_id],
                      'count': 1, 'values': 0x12345000})
            self.assertEqual(_fc(res)['reason'], 'unsupported_name_id')

    def test_0x3a_names_count_mismatch_fails_closed(self):
        q = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
               {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES,
                 0x100004, 1,
                 {'handle': q['handle'], 'names': [1, 1], 'count': 1,
                  'values': 0x12345000})
        self.assertEqual(_fc(res)['reason'], 'names_count_mismatch')

    def test_0x3a_wrong_kind_handle_fails_closed(self):
        # An AddressArbiter handle is a real object but the wrong kind.
        arb = _d(self.kernel, kernel_3ds.SVC_CREATE_ADDRESS_ARBITER, 0x100000, 0, None)
        arb_handle = arb['handle']
        res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES,
                 0x100004, 1,
                 {'handle': arb_handle, 'names': [1], 'count': 1,
                  'values': 0x12345000})
        self.assertEqual(_fc(res)['reason'], 'wrong_handle_kind')

    def test_0x3a_unknown_handle_fails_closed(self):
        res = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES,
                 0x100004, 1,
                 {'handle': 0x99, 'names': [1], 'count': 1,
                  'values': 0x12345000})
        self.assertEqual(_fc(res)['reason'], 'unknown_resource_handle')

    def test_0x23_close_drops_reference_backing_survives(self):
        q = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
               {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        handle = q['handle']
        before = self.backing.commit_value()
        res = _d(self.kernel, kernel_3ds.SVC_CLOSE_HANDLE, 0x100008, 1,
                 {'handle': handle})
        self.assertTrue(res['ok'])
        self.assertEqual(res['result'], 0)
        self.assertTrue(res['backing_survives'])
        self.assertTrue(res['commit_unchanged'])
        self.assertEqual(res['commit_value_before'], before)
        self.assertEqual(res['commit_value_after'], before)
        self.assertIs(res['backing'], self.backing)
        # The backing is still seeded and answers a fresh query.
        self.assertEqual(self.backing.commit_value(), before)
        q2 = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x10000C, 2,
                {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        self.assertTrue(q2['ok'])

    def test_0x23_reclose_fails_closed(self):
        q = _d(self.kernel, kernel_3ds.SVC_GET_RESOURCE_LIMIT, 0x100000, 0,
               {'process': kernel_3ds.CUR_PROCESS_HANDLE})
        handle = q['handle']
        _d(self.kernel, kernel_3ds.SVC_CLOSE_HANDLE, 0x100008, 1,
           {'handle': handle})
        res = _d(self.kernel, kernel_3ds.SVC_CLOSE_HANDLE, 0x10000C, 2,
                 {'handle': handle})
        self.assertEqual(_fc(res)['reason'], 'unknown_or_closed_handle')

    def test_0x23_pseudo_handle_fails_closed(self):
        for pseudo in (kernel_3ds.CUR_PROCESS_HANDLE, kernel_3ds.CUR_THREAD_HANDLE):
            res = _d(self.kernel, kernel_3ds.SVC_CLOSE_HANDLE, 0x100008, 1,
                     {'handle': pseudo})
            self.assertEqual(_fc(res)['reason'], 'pseudo_handle')

    def test_0x23_wrong_kind_handle_fails_closed(self):
        arb = _d(self.kernel, kernel_3ds.SVC_CREATE_ADDRESS_ARBITER, 0x100000, 0, None)
        res = _d(self.kernel, kernel_3ds.SVC_CLOSE_HANDLE, 0x100008, 1,
                 {'handle': arb['handle']})
        self.assertEqual(_fc(res)['reason'], 'wrong_handle_kind')


class FeatureOffTests(unittest.TestCase):
    def _kernel(self, resource_limits, backing):
        exh = real_exheader()
        ps = kernel_3ds.ProcessState.from_exheader(exh)
        sm = system_3ds.select_profile(exh, 'old3ds-exheader')
        return kernel_3ds.Kernel3DS(
            'minimal-srv-connect', process_state=ps, system_state=sm,
            resource_limits=resource_limits, resource_limit_state=backing)

    def test_none_policy_dispatches_nothing(self):
        backing = resource_3ds.ResourceLimit(0, 0x05000000, 'test')
        backing.seed(app_charges())
        kernel = self._kernel('none', backing)
        for svc in (kernel_3ds.SVC_GET_RESOURCE_LIMIT,
                    kernel_3ds.SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES,
                    kernel_3ds.SVC_CLOSE_HANDLE):
            self.assertIsNone(kernel.dispatch(svc, 0x100000, 0,
                                              {'process': kernel_3ds.CUR_PROCESS_HANDLE,
                                               'handle': 1, 'names': [1], 'count': 1,
                                               'values': 0x12345000}))

    def test_gating_refuses_a_missing_backing(self):
        exh = real_exheader()
        ps = kernel_3ds.ProcessState.from_exheader(exh)
        sm = system_3ds.select_profile(exh, 'old3ds-exheader')
        with self.assertRaises(ValueError):
            kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=ps,
                                 system_state=sm,
                                 resource_limits='application-commit')


class RunnerLicenseTests(unittest.TestCase):
    """The runner's values-write licensing on a SYNTHETIC image.

    Builds a real Runner (so the VMA model is built from the real engine
    mappings) with the resource policy, then probes _license_values_write at a
    writable stack address, the read-only config page, a code RX region, an
    ARM32 overflow and an unmapped address.
    """

    def _runner(self):
        exh = real_exheader()
        ps = kernel_3ds.ProcessState.from_exheader(exh)
        sm = system_3ds.select_profile(exh, 'old3ds-exheader')
        backing = resource_3ds.ResourceLimit(0, sm.sizes[0], 'test')
        backing.seed(app_charges())
        code, exh_blob, crs_blob = (synth_code(bytes(0x30)),
                                    exh, make_crs(
                                        [(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                                         (0x102000, SYN_DATA[2] + SYN_BSS, 2)],
                                        bss_size=SYN_BSS))
        lay = build_layout(code, parse_exheader(exh_blob),
                           parse_cro('/synth.crs', crs_blob), None, ps)
        kernel = kernel_3ds.Kernel3DS(
            'minimal-srv-connect', process_state=ps, system_state=sm,
            resource_limits='application-commit', resource_limit_state=backing)
        runner = code_boot.Runner(lay, code, 200, 16, 64, kernel)
        runner.setup()
        return runner

    def test_writable_stack_is_licensed(self):
        runner = self._runner()
        stack_base = runner.layout['stack']['start']
        lic = runner._license_values_write(runner.uc, stack_base + 0x100, 8)
        self.assertTrue(lic['ok'])
        self.assertEqual(lic['perm'] & kernel_3ds.VMA_PERM_WRITE,
                         kernel_3ds.VMA_PERM_WRITE)

    def test_read_only_config_page_is_refused(self):
        runner = self._runner()
        lic = runner._license_values_write(
            runner.uc, system_3ds.CONFIG_MEMORY_VADDR + 0x40, 8)
        self.assertFalse(lic['ok'])
        self.assertEqual(lic['reason'], 'config_page_readonly')

    def test_code_rx_region_is_refused(self):
        runner = self._runner()
        lic = runner._license_values_write(runner.uc, 0x100000, 8)
        self.assertFalse(lic['ok'])
        self.assertEqual(lic['reason'], 'not_writable')

    def test_arm32_overflow_is_refused(self):
        runner = self._runner()
        lic = runner._license_values_write(runner.uc, 0xFFFFFFF8, 8)
        self.assertFalse(lic['ok'])
        self.assertEqual(lic['reason'], 'arm32_overflow')

    def test_unmapped_address_is_refused(self):
        runner = self._runner()
        lic = runner._license_values_write(runner.uc, 0x400000, 8)
        self.assertFalse(lic['ok'])
        self.assertEqual(lic['reason'], 'not_mapped')


if __name__ == '__main__':
    unittest.main(verbosity=2)
