"""Focused physical-ownership tests, before Runner integration."""
import unittest

from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn.unicorn import Uc

import physical_3ds as physical
import resource_3ds

P = physical.PAGE


def binding(va, size, name='fixture'):
    return (physical.Binding(name, va, size, 3),)


class ApplicationPoolTests(unittest.TestCase):
    def test_high_heap_then_low_linear_zero_offset_and_frozen_snapshot(self):
        pool = physical.ApplicationPool.empty(8 * P)
        pool, heap = pool.allocate('heap', 3 * P, False, binding(0x8000000, 3 * P))
        before = pool.as_record()
        candidate, linear = pool.allocate('linear', 5 * P, True, binding(0x30000000, 5 * P))
        self.assertEqual(heap.offset, 5 * P)
        self.assertEqual(linear.offset, 0)
        self.assertEqual(pool.as_record(), before)
        self.assertEqual(candidate.used, 8 * P)
        self.assertEqual(candidate.free_blocks, ())

    def fragmented(self):
        owner = physical.Allocation('middle', 3 * P, 2 * P, 'fixture', binding(0x8000000, 2 * P))
        return physical.ApplicationPool(8 * P, ((0, 3 * P), (5 * P, 8 * P)), (owner,))

    def test_fragmentation_total_free_is_not_continuity(self):
        pool = self.fragmented()
        snapshot = pool.as_record()
        self.assertEqual(snapshot['free_total'], 6 * P)
        with self.assertRaisesRegex(physical.PhysicalError, 'single sufficient'):
            pool.allocate('linear', 4 * P, True, binding(0x30000000, 4 * P))
        with self.assertRaisesRegex(physical.PhysicalError, 'fragmented ordinary'):
            pool.allocate('heap', 4 * P, False, binding(0x9000000, 4 * P))
        self.assertEqual(pool.as_record(), snapshot)

    def test_linear_first_fit_skips_short_low_interval(self):
        pool = self.fragmented()
        pool, _ = pool.allocate('small', P, True, binding(0x30000000, P))
        _, allocated = pool.allocate('next', 3 * P, True, binding(0x30005000, 3 * P))
        self.assertEqual(allocated.offset, 5 * P)

    def test_physical_view_uses_the_cpu_storage_not_a_copy(self):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x8000000, 2 * P, 3)
        pool, allocated = physical.ApplicationPool.empty(4 * P).allocate(
            'heap', 2 * P, False, binding(0x8000000, 2 * P))
        uc.mem_write(0x8000010, b'CPU!')
        self.assertEqual(pool.read_physical(uc, allocated.offset + 0x10, 4), b'CPU!')
        uc.mem_write(0x8000010, b'LIVE')
        self.assertEqual(pool.read_physical(uc, allocated.offset + 0x10, 4), b'LIVE')
        with self.assertRaises(physical.PhysicalError):
            pool.read_physical(uc, 0, 4)

    def mapped(self):
        return [{'kind': k, 'base': va, 'size': size, 'prot': perm}
                for k, va, size, perm in (
                    ('text', 0x100000, 2 * P, 5), ('rodata', 0x102000, P, 1),
                    ('data', 0x103000, P, 3), ('bss', 0x104000, 2 * P, 3),
                    ('stack', 0xFFF0000, P, 3), ('config_page', 0x1FF80000, P, 1),
                    ('tls_page', 0x1FF82000, P, 3))]

    def test_seed_groups_data_bss_once_in_loader_order(self):
        mapped = self.mapped()
        ledger = resource_3ds.ResourceLimit(0, 16 * P, 'fixture')
        ledger.seed(resource_3ds.build_charges_from_mapped(mapped))
        pool = physical.seed_application_pool(mapped, ledger)
        self.assertEqual(pool.used, 7 * P)
        self.assertEqual([a.name for a in pool.allocations], ['text', 'rodata', 'data_bss', 'stack'])
        data = pool.allocations[2]
        self.assertEqual((data.offset, data.size), (10 * P, 3 * P))
        self.assertEqual([b.name for b in data.bindings], ['data', 'bss'])
        self.assertEqual([b['fcram_offset'] for b in data.as_record()['bindings']], [10 * P, 11 * P])

    def test_unproven_history_refused(self):
        mapped = self.mapped()
        ledger = resource_3ds.ResourceLimit(0, 16 * P, 'fixture')
        ledger.seed(resource_3ds.build_charges_from_mapped(mapped))
        for bad in (mapped[1:], [*mapped, mapped[0]],
                    [*mapped, {'kind': 'unknown', 'base': 0x9000000, 'size': P, 'prot': 3}]):
            with self.subTest(bad=bad), self.assertRaises(physical.PhysicalError):
                physical.seed_application_pool(bad, ledger)
        ledger.charge('unknown_history', 0x9000000, P, 3, 'fixture')
        with self.assertRaises(physical.PhysicalError):
            physical.seed_application_pool(mapped, ledger)


if __name__ == '__main__':
    unittest.main()
