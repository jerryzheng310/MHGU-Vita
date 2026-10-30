"""Unit tests for kernel_3ds.py -- pure host object/handle tests, no Unicorn.

These verify the in-scope kernel adaptation's object state and lifecycle in
isolation: unique handle allocation, type lookup, capacity fail-closed,
close invalidation, and that an unknown SVC writes nothing. They are NOT the
original-image execution result (that is a real run of the CLI on the real
.code with --kernel minimal-arbiter, reported under
docs/evidence/runtime/code-boot-arbiter/).
"""
import struct
import sys
import unittest
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))

import kernel_3ds
import srv_ipc
import system_3ds
from kernel_3ds import (
    CUR_PROCESS_HANDLE,
    CUR_THREAD_HANDLE,
    FCRAM_PADDR,
    HEAP_VADDR_END,
    LINEAR_HEAP_VADDR_LEGACY,
    LINEAR_HEAP_VADDR_NEW,
    MEMORY_STATE_NAMES,
    MEMSTATE_CODE,
    MEMSTATE_FREE,
    MEMSTATE_LOCKED,
    MEMSTATE_PRIVATE,
    PORT_NAME_MAX_LENGTH,
    PROCESS_INFO_TYPE_LINEAR_BASE_ADDR_OFFSET,
    REGION_MEMORY_STATE,
    SRV_HOST_PID_START,
    SRV_PORT_MAX_SESSIONS,
    SRV_PORT_NAME,
    SRV_PROTOCOLS,
    SRV_SESSION_UNBOUND_PID,
    SVC_CONNECT_TO_PORT,
    SVC_CREATE_ADDRESS_ARBITER,
    SVC_GET_PROCESS_INFO,
    SVC_GET_THREAD_ID,
    SVC_QUERY_MEMORY,
    SVC_SEND_SYNC_REQUEST,
    SVC_WAIT_FOR_ADDRESS_ARBITER,
    THREAD_ID_START,
    THREAD_QUERIES,
    TLS_DEFAULT_PAGE_BASE,
    TLS_PAGE_SIZE,
    TLS_PAGE_SLOTS,
    TLS_SLOT_SIZE,
    VMMANAGER_MAX_ADDRESS,
    AddressArbiter,
    ClientSession,
    GuestMemoryMap,
    HandleTable,
    Kernel3DS,
    KernelLimitExceeded,
    MemoryMapError,
    NamedPort,
    ProcessIdentity,
    ProcessState,
    ProcessStateError,
    ServerSession,
    SrvServerService,
    SyntheticPidAllocator,
    ThreadIdAllocator,
    ThreadState,
)


def create(k: Kernel3DS, pc: int, insn: int) -> dict:
    """Dispatch a CreateAddressArbiter and narrow the result to a dict."""
    r = k.dispatch(SVC_CREATE_ADDRESS_ARBITER, pc, insn)
    assert r is not None  # 0x21 is handled in minimal-arbiter mode
    return r


def table(k: Kernel3DS) -> HandleTable:
    """Narrow the kernel's handle table (always present in minimal-arbiter)."""
    t = k.handles
    assert t is not None
    return t


class AllocateUniquenessTests(unittest.TestCase):
    """Each CreateAddressArbiter allocation yields a unique, real object."""

    def test_handles_are_unique_and_sequential(self):
        k = Kernel3DS('minimal-arbiter')
        h1 = create(k, 0x1000, 10)['handle']
        h2 = create(k, 0x2000, 20)['handle']
        self.assertNotEqual(h1, h2)
        self.assertEqual((h1, h2), (1, 2))

    def test_each_allocation_is_a_distinct_real_object(self):
        k = Kernel3DS('minimal-arbiter')
        r1 = create(k, 0x1000, 10)
        r2 = create(k, 0x2000, 20)
        self.assertIsNot(r1['object'], r2['object'])
        self.assertIsInstance(r1['object'], AddressArbiter)
        # Real creation-point state is carried by each object.
        self.assertEqual(r1['object'].create_pc, 0x1000)
        self.assertEqual(r1['object'].create_insn_count, 10)
        self.assertEqual(r2['object'].create_pc, 0x2000)
        self.assertEqual(r2['object'].create_insn_count, 20)
        # Not a fixed constant: the handle is the object's own identifier.
        self.assertEqual(r1['handle'], r1['object'].handle)
        self.assertEqual(r2['handle'], r2['object'].handle)

    def test_result_is_success_zero(self):
        k = Kernel3DS('minimal-arbiter')
        r = create(k, 0x1000, 5)
        self.assertEqual(r['result'], 0)  # R0 = Result = success (bit31 clear)


class LookupByTypeTests(unittest.TestCase):
    """lookup() returns the right object by handle and never an arbitrary one."""

    def test_lookup_by_handle_returns_the_object(self):
        k = Kernel3DS('minimal-arbiter')
        r = create(k, 0x1000, 5)
        found = table(k).lookup(r['handle'])
        assert found is not None
        self.assertIs(found, r['object'])
        self.assertEqual(found.type, 'AddressArbiter')

    def test_lookup_unknown_handle_returns_none(self):
        k = Kernel3DS('minimal-arbiter')
        self.assertIsNone(table(k).lookup(999))
        self.assertIsNone(table(k).lookup(0))
        self.assertIsNone(table(k).lookup(-1))


class CapacityFailClosedTests(unittest.TestCase):
    """Exhausting the handle table fails closed; no guessed Result code."""

    def test_capacity_exhaustion_raises_kernel_limit(self):
        t = HandleTable(capacity=2)
        t.allocate('AddressArbiter', 0x1, 1)
        t.allocate('AddressArbiter', 0x2, 2)
        with self.assertRaises(KernelLimitExceeded):
            t.allocate('AddressArbiter', 0x3, 3)

    def test_dispatch_reports_limit_not_a_result(self):
        k = Kernel3DS('minimal-arbiter', capacity=1)
        first = create(k, 0x1, 1)
        self.assertIn('handle', first)  # first allocation succeeds
        second = k.dispatch(SVC_CREATE_ADDRESS_ARBITER, 0x2, 2)
        assert second is not None
        self.assertTrue(second['limit'])
        self.assertNotIn('result', second)  # no fabricated Result code
        self.assertNotIn('handle', second)


class CloseInvalidationTests(unittest.TestCase):
    """Closing a handle invalidates it; it is never returned again."""

    def test_close_invalidates_handle(self):
        k = Kernel3DS('minimal-arbiter')
        r = create(k, 0x1000, 5)
        table(k).close(r['handle'])
        self.assertTrue(r['object'].closed)
        self.assertIsNone(table(k).lookup(r['handle']))  # expired -> None

    def test_close_unknown_handle_raises(self):
        k = Kernel3DS('minimal-arbiter')
        with self.assertRaises(KeyError):
            table(k).close(42)

    def test_close_frees_capacity(self):
        t = HandleTable(capacity=1)
        o1 = t.allocate('AddressArbiter', 0x1, 1)
        with self.assertRaises(KernelLimitExceeded):
            t.allocate('AddressArbiter', 0x2, 2)
        t.close(o1.handle)  # free the slot
        o2 = t.allocate('AddressArbiter', 0x3, 3)  # now succeeds
        self.assertIsNotNone(o2)
        self.assertEqual(t.open_count, 1)


class UnknownSvcNoWriteTests(unittest.TestCase):
    """A SVC the kernel does not implement is not handled: dispatch returns
    None and mutates nothing (no object, no Result, no handle)."""

    def test_unimplemented_svc_returns_none(self):
        k = Kernel3DS('minimal-arbiter')
        before_created = table(k).created
        self.assertIsNone(k.dispatch(SVC_WAIT_FOR_ADDRESS_ARBITER, 0x1000, 5))
        self.assertIsNone(k.dispatch(0x1, 0x1000, 5))  # an arbitrary other svc
        self.assertIsNone(k.dispatch(None, 0x1000, 5))
        self.assertEqual(table(k).created, before_created)  # nothing allocated

    def test_none_mode_dispatches_nothing(self):
        k = Kernel3DS('none')
        self.assertIsNone(k.handles)
        self.assertIsNone(k.dispatch(SVC_CREATE_ADDRESS_ARBITER, 0x1000, 5))
        self.assertIsNone(k.dispatch(SVC_WAIT_FOR_ADDRESS_ARBITER, 0x1000, 5))

    def test_invalid_mode_rejected(self):
        with self.assertRaises(ValueError):
            Kernel3DS('bogus')


class ThreadStateMaskTests(unittest.TestCase):
    """The TLS slot byte mask: only bytes the guest actually wrote count."""

    def test_mask_starts_empty(self):
        ts = ThreadState(0x1ff82000, 1, 0)
        self.assertEqual(ts.initialized_bytes, 0)
        self.assertEqual(ts.is_initialized(0x1ff82000, 4), False)

    def test_record_write_marks_exact_bytes(self):
        ts = ThreadState(0x1ff82000, 1, 0)
        n = ts.record_write(0x1ff82010, 4)
        self.assertEqual(n, 4)
        self.assertEqual(ts.initialized_bytes, 4)
        self.assertEqual(ts.is_initialized(0x1ff82010, 4), True)
        # A read spanning written and unwritten bytes is NOT initialized.
        self.assertEqual(ts.is_initialized(0x1ff82010, 8), False)
        self.assertEqual(ts.is_initialized(0x1ff8200c, 4), False)

    def test_record_write_clips_to_slot(self):
        ts = ThreadState(0x1ff82000, 1, 0)
        # Caller guarantees slot-only accesses; the clip is a safety net that
        # never marks bytes outside the 0x200 block.
        ts.record_write(0x1ff821fc, 8)  # 4 bytes in, 4 bytes past the slot
        self.assertEqual(ts.initialized_bytes, 4)
        self.assertEqual(ts.initialized[-4:], b'\x01' * 4)

    def test_covers_classification(self):
        ts = ThreadState(0x1ff82000, 1, 0)
        self.assertEqual(ts.covers(0x1ff82000, 4), 'slot')
        self.assertEqual(ts.covers(0x1ff821fc, 4), 'slot')   # last 4 bytes
        self.assertEqual(ts.covers(0x1ff821fc, 8), 'slot_plus_other')  # crosses slot end
        self.assertEqual(ts.covers(0x1ff82200, 4), 'slot_plus_other')  # slot 1
        self.assertEqual(ts.covers(0x1ff82000, 0x200), 'slot')
        self.assertEqual(ts.covers(0x1ff82000, 0x204), 'slot_plus_other')
        self.assertEqual(ts.covers(0x1ff83000, 4), 'none')
        self.assertEqual(ts.covers(0x1ff81ff0, 16), 'none')  # ends at page_start: no page byte touched

    def test_as_record_reports_mask(self):
        ts = ThreadState(TLS_DEFAULT_PAGE_BASE, 1, 0)
        ts.record_write(0x10 + TLS_DEFAULT_PAGE_BASE, 4)
        rec = ts.as_record()
        self.assertEqual(rec['slot_base'], TLS_DEFAULT_PAGE_BASE)
        self.assertEqual(rec['slot_size'], TLS_SLOT_SIZE)
        self.assertEqual(rec['page_size'], TLS_PAGE_SIZE)
        self.assertEqual(rec['unallocated_slots_on_page'], TLS_PAGE_SLOTS - 1)
        self.assertEqual(rec['initialized_bytes'], 4)
        self.assertEqual(rec['initialized_range_bytes'], [['0x10', '0x14']])


class ThreadContextAllocationTests(unittest.TestCase):
    """The guest kernel's TLS page allocation: a host-chosen free VA, never a
    captured real-3DS address, never overlapping the mapped image."""

    def test_allocation_requires_tls_context(self):
        k = Kernel3DS('minimal-arbiter')
        with self.assertRaises(ValueError):
            k.allocate_main_thread([])

    def test_thread_context_requires_arbiter_mode(self):
        with self.assertRaises(ValueError):
            Kernel3DS('none', thread_context='kernel-tls')

    def test_unknown_thread_context_rejected(self):
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter', thread_context='bogus')

    def test_default_page_when_free(self):
        k = Kernel3DS('minimal-arbiter', thread_context='kernel-tls')
        ts = k.allocate_main_thread([])
        self.assertEqual(ts.slot_base, TLS_DEFAULT_PAGE_BASE)
        self.assertEqual(ts.page_start, TLS_DEFAULT_PAGE_BASE)
        self.assertEqual(ts.slot_index, 0)
        self.assertEqual(ts.thread_id, 1)
        self.assertIn('NOT a', k.thread_state_page_note)

    def test_overlap_moves_page_down(self):
        k = Kernel3DS('minimal-arbiter', thread_context='kernel-tls')
        ts = k.allocate_main_thread([(TLS_DEFAULT_PAGE_BASE, TLS_DEFAULT_PAGE_BASE + 0x1000)])
        self.assertNotEqual(ts.page_start, TLS_DEFAULT_PAGE_BASE)
        self.assertEqual(ts.page_start, TLS_DEFAULT_PAGE_BASE - TLS_PAGE_SIZE)
        # The chosen page must not overlap the offending range.
        lo, hi = TLS_DEFAULT_PAGE_BASE, TLS_DEFAULT_PAGE_BASE + 0x1000
        self.assertFalse(lo < ts.page_start + TLS_PAGE_SIZE and ts.page_start < hi)

    def test_partial_overlap_of_candidate_moves_page(self):
        k = Kernel3DS('minimal-arbiter', thread_context='kernel-tls')
        ts = k.allocate_main_thread([(TLS_DEFAULT_PAGE_BASE + 0x800, TLS_DEFAULT_PAGE_BASE + 0x1000)])
        self.assertEqual(ts.page_start, TLS_DEFAULT_PAGE_BASE - TLS_PAGE_SIZE)

    def test_no_overlap_with_stack_and_data(self):
        # The real image's ranges (text/rodata/data/BSS/stack) never touch the
        # default candidate, so the candidate is kept.
        used = [(0x100000, 0x101000), (0x101000, 0x102000), (0x102000, 0x103000),
                (0x103000, 0x113000)]
        k = Kernel3DS('minimal-arbiter', thread_context='kernel-tls')
        ts = k.allocate_main_thread(used)
        self.assertEqual(ts.page_start, TLS_DEFAULT_PAGE_BASE)


class GuestMemoryMapTests(unittest.TestCase):
    """The host VMA model: tiling, merge rule, free gaps, and the three
    fail-closed refusals (unknown state, out of window, u32 overflow).

    The fixture mirrors the real image's shape at a small scale: text RX Code
    next to rodata R Code (same state, different permission -> NOT merged),
    then data+bss RW Private which ARE merged into one VMA."""

    def _map(self) -> GuestMemoryMap:
        mm = GuestMemoryMap()
        mm.register(0x100000, 0x1000, 5, MEMSTATE_CODE, 'text')      # RX Code
        mm.register(0x101000, 0x1000, 1, MEMSTATE_CODE, 'rodata')    # R  Code
        mm.register(0x102000, 0x1000, 3, MEMSTATE_PRIVATE, 'data')   # RW Private
        mm.register(0x103000, 0x1000, 3, MEMSTATE_PRIVATE, 'bss')    # RW Private
        mm.finalize()
        return mm

    def test_state_values_are_the_authoritative_set(self):
        # vm_manager.h MemoryState: 0..11 and no Stack/RO/Data/TLS value.
        self.assertEqual(set(MEMORY_STATE_NAMES), set(range(12)))
        self.assertEqual(MEMORY_STATE_NAMES[MEMSTATE_FREE], 'Free')
        self.assertEqual(MEMORY_STATE_NAMES[MEMSTATE_CODE], 'Code')
        self.assertEqual(MEMORY_STATE_NAMES[MEMSTATE_PRIVATE], 'Private')
        self.assertEqual(MEMORY_STATE_NAMES[MEMSTATE_LOCKED], 'Locked')

    def test_region_state_table_covers_every_host_region(self):
        for kind in ('text', 'rodata', 'data', 'bss', 'stack', 'tls_page'):
            self.assertIn(kind, REGION_MEMORY_STATE)
            state, source = REGION_MEMORY_STATE[kind]
            self.assertIn(state, MEMORY_STATE_NAMES)
            self.assertTrue(source)

    def test_tiling_covers_the_window_without_holes_or_overlap(self):
        mm = self._map()
        self.assertEqual(sum(v['size'] for v in mm.vmas), mm.window)
        # Adjacent pairs: vmas[1:] is intentionally one shorter.
        for a, b in zip(mm.vmas, mm.vmas[1:], strict=False):
            self.assertEqual(a['base'] + a['size'], b['base'])

    def test_contiguous_same_permission_and_state_merges(self):
        r = self._map().resolve(0x102500)
        self.assertTrue(r['ok'])
        # One VMA spanning data+bss, not one page, and not split.
        self.assertEqual((r['base'], r['size']), (0x102000, 0x2000))
        self.assertEqual((r['perm'], r['state']), (3, MEMSTATE_PRIVATE))
        self.assertEqual(r['vma']['origins'], ['data', 'bss'])
        self.assertFalse(r['is_free_gap'])

    def test_different_permission_is_not_merged(self):
        mm = self._map()
        text, rodata = mm.resolve(0x100500), mm.resolve(0x101500)
        # Same MemoryState (Code) but RX vs R: two distinct VMAs.
        self.assertEqual((text['base'], text['size'], text['perm']), (0x100000, 0x1000, 5))
        self.assertEqual((rodata['base'], rodata['size'], rodata['perm']),
                         (0x101000, 0x1000, 1))
        self.assertEqual(text['state'], rodata['state'])

    def test_query_at_a_vma_boundary_resolves_the_upper_vma(self):
        mm = self._map()
        r = mm.resolve(0x101000)
        self.assertEqual((r['base'], r['perm']), (0x101000, 1))
        # 0x103000 is inside the merged data+bss VMA whose base is 0x102000.
        r = mm.resolve(0x103000)
        self.assertEqual((r['base'], r['size']), (0x102000, 0x2000))

    def test_free_gap_is_a_vma_with_perm_zero_state_free(self):
        mm = self._map()
        r = mm.resolve(0x5000)
        self.assertTrue(r['ok'])
        self.assertTrue(r['is_free_gap'])
        self.assertEqual((r['base'], r['size'], r['perm'], r['state']),
                         (0, 0x100000, 0, MEMSTATE_FREE))
        tail = mm.resolve(0x104000)
        self.assertEqual((tail['base'], tail['size']),
                         (0x104000, mm.window - 0x104000))

    def test_overlapping_region_rejected(self):
        mm = GuestMemoryMap()
        mm.register(0x100000, 0x2000, 5, MEMSTATE_CODE, 'text')
        with self.assertRaises(MemoryMapError):
            mm.register(0x101000, 0x1000, 3, MEMSTATE_PRIVATE, 'overlap')

    def test_non_page_granular_region_rejected(self):
        mm = GuestMemoryMap()
        with self.assertRaises(MemoryMapError):
            mm.register(0x100800, 0x1000, 5, MEMSTATE_CODE, 'unaligned')
        with self.assertRaises(MemoryMapError):
            mm.register(0x100000, 0x100, 5, MEMSTATE_CODE, 'small')

    def test_region_outside_window_rejected(self):
        mm = GuestMemoryMap()
        with self.assertRaises(MemoryMapError):
            mm.register(VMMANAGER_MAX_ADDRESS, 0x1000, 5, MEMSTATE_CODE, 'past window')

    def test_state_outside_authoritative_set_rejected(self):
        mm = GuestMemoryMap()
        with self.assertRaises(MemoryMapError):
            mm.register(0x100000, 0x1000, 3, 12, 'bogus state')

    def test_register_after_finalize_rejected(self):
        mm = self._map()
        with self.assertRaises(MemoryMapError):
            mm.register(0x200000, 0x1000, 3, MEMSTATE_PRIVATE, 'late')

    def test_unknown_state_fails_closed(self):
        mm = GuestMemoryMap()
        mm.register(0x100000, 0x1000, 3, None, 'unproven-state region')
        mm.finalize()
        r = mm.resolve(0x100100)
        self.assertFalse(r['ok'])
        self.assertEqual(r['reason'], 'unknown_state')
        self.assertIsNone(r['vma']['state'])
        # The free gap around it is still answerable.
        self.assertTrue(mm.resolve(0x5000)['ok'])

    def test_out_of_window_fails_closed(self):
        mm = self._map()
        self.assertEqual(mm.resolve(VMMANAGER_MAX_ADDRESS)['reason'], 'out_of_window')
        self.assertEqual(mm.resolve(-1)['reason'], 'out_of_window')
        # The last in-window byte is answerable (no off-by-one at the top).
        self.assertTrue(mm.resolve(VMMANAGER_MAX_ADDRESS - 1)['ok'])

    def test_u32_size_overflow_fails_closed(self):
        # A window that reaches 2^32 makes an extent ending at 2^32 impossible
        # to express in the u32 MemInfo.size field; refuse instead of writing 0.
        mm = GuestMemoryMap(window=1 << 32)
        mm.register(0xFFFFF000, 0x1000, 3, MEMSTATE_PRIVATE, 'top page')
        mm.finalize()
        r = mm.resolve(0xFFFFF000)
        self.assertFalse(r['ok'])
        self.assertEqual(r['reason'], 'size_overflow')


class KernelMemoryQueryTests(unittest.TestCase):
    """SVC 0x02 QueryMemory dispatch: R2 input, six register outputs, and the
    fail-closed refusals. The kernel writes no guest memory."""

    def _map(self) -> GuestMemoryMap:
        mm = GuestMemoryMap()
        mm.register(0x100000, 0x1000, 5, MEMSTATE_CODE, 'text')
        mm.register(0x101000, 0x1000, 1, MEMSTATE_CODE, 'rodata')
        mm.register(0x102000, 0x2000, 3, MEMSTATE_PRIVATE, 'data+bss')
        mm.finalize()
        return mm

    def _kernel(self, mm: GuestMemoryMap | None = None) -> Kernel3DS:
        k = Kernel3DS('minimal-memory-query')
        k.attach_memory_map(mm or self._map())
        return k

    def test_answer_comes_from_the_r2_address(self):
        k = self._kernel()
        r = k.dispatch(SVC_QUERY_MEMORY, 0x1000, 7, {'address': 0x101234})
        assert r is not None
        self.assertEqual(r['service'], 'QueryMemory')
        self.assertEqual(r['query_addr'], 0x101234)
        # R0=Result, R1=base, R2=size, R3=permission, R4=state, R5=flags.
        self.assertEqual(r['result'], 0)
        self.assertEqual(r['base'], 0x101000)
        self.assertEqual(r['size'], 0x1000)
        self.assertEqual(r['perm'], 1)
        self.assertEqual(r['state'], MEMSTATE_CODE)
        self.assertEqual(r['page_flags'], 0)

    def test_free_gap_answer(self):
        r = self._kernel().dispatch(SVC_QUERY_MEMORY, 0x1000, 7, {'address': 0x200000})
        assert r is not None
        self.assertEqual((r['base'], r['size'], r['perm'], r['state']),
                         (0x104000, VMMANAGER_MAX_ADDRESS - 0x104000, 0, MEMSTATE_FREE))
        self.assertTrue(r['vma']['is_free_gap'])

    def test_svc02_still_stops_in_arbiter_mode(self):
        k = Kernel3DS('minimal-arbiter')
        self.assertIsNone(k.dispatch(SVC_QUERY_MEMORY, 0x1000, 7, {'address': 0x100000}))
        self.assertIsNone(Kernel3DS('none').dispatch(
            SVC_QUERY_MEMORY, 0x1000, 7, {'address': 0x100000}))

    def test_missing_map_fails_closed(self):
        k = Kernel3DS('minimal-memory-query')
        r = k.dispatch(SVC_QUERY_MEMORY, 0x1000, 7, {'address': 0x100000})
        assert r is not None
        self.assertEqual(r['failclosed']['reason'], 'no_memory_map')
        self.assertNotIn('result', r)

    def test_missing_input_address_fails_closed(self):
        r = self._kernel().dispatch(SVC_QUERY_MEMORY, 0x1000, 7)
        assert r is not None
        self.assertEqual(r['failclosed']['reason'], 'missing_input')
        self.assertNotIn('result', r)

    def test_unknown_state_fails_closed(self):
        mm = GuestMemoryMap()
        mm.register(0x100000, 0x1000, 3, None, 'unproven-state region')
        mm.finalize()
        r = self._kernel(mm).dispatch(SVC_QUERY_MEMORY, 0x1000, 7,
                                      {'address': 0x100010})
        assert r is not None
        self.assertEqual(r['failclosed']['reason'], 'unknown_state')
        self.assertNotIn('result', r)

    def test_out_of_window_fails_closed(self):
        r = self._kernel().dispatch(SVC_QUERY_MEMORY, 0x1000, 7,
                                    {'address': VMMANAGER_MAX_ADDRESS})
        assert r is not None
        self.assertEqual(r['failclosed']['reason'], 'out_of_window')
        self.assertNotIn('result', r)

    def test_svc21_is_inherited_by_the_query_mode(self):
        k = self._kernel()
        r = k.dispatch(SVC_CREATE_ADDRESS_ARBITER, 0x1000, 3)
        assert r is not None
        self.assertEqual(r['service'], 'CreateAddressArbiter')
        self.assertEqual(r['handle'], 1)
        self.assertEqual(k.query_count, 0)

    def test_attach_requires_the_query_mode_and_a_finalized_map(self):
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter').attach_memory_map(self._map())
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-memory-query').attach_memory_map(GuestMemoryMap())

    def test_kernel_tls_is_allowed_with_the_query_mode(self):
        k = Kernel3DS('minimal-memory-query', thread_context='kernel-tls')
        ts = k.allocate_main_thread([])
        self.assertEqual(ts.slot_base, TLS_DEFAULT_PAGE_BASE)


class FpContextPolicyTests(unittest.TestCase):
    """The FP launch policy is a host guest-kernel policy recorded on the
    guest thread -- never a captured real-3DS CPACR/FPEXC/FPSCR state."""

    def test_fp_policy_requires_kernel_tls(self):
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter', fp_context='kernel-enabled-vfp')
        with self.assertRaises(ValueError):
            Kernel3DS('none', fp_context='kernel-enabled-vfp')

    def test_unknown_fp_policy_rejected(self):
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter', thread_context='kernel-tls',
                      fp_context='bogus')

    def test_thread_starts_without_fp_context(self):
        ts = ThreadState(TLS_DEFAULT_PAGE_BASE, 1, 0)
        self.assertIsNone(ts.as_record()['fp_context'])

    def test_record_fp_context_requires_an_allocated_thread(self):
        k = Kernel3DS('minimal-arbiter', thread_context='kernel-tls',
                      fp_context='kernel-enabled-vfp')
        with self.assertRaises(ValueError):
            k.record_fp_context({'actual': 'none'})

    def test_record_fp_context_attaches_policy_and_actual_readback(self):
        k = Kernel3DS('minimal-arbiter', thread_context='kernel-tls',
                      fp_context='kernel-enabled-vfp')
        ts = k.allocate_main_thread([])
        actual = {'before': {'cpacr': 0xc0000000, 'fpexc': 0, 'fpscr': 0},
                  'after': {'cpacr': 0xc0f00000, 'fpexc': 0x40000000, 'fpscr': 0},
                  'applied': True}
        rec = k.record_fp_context(actual)
        self.assertEqual(rec['policy'], 'kernel-enabled-vfp')
        self.assertIn('NOT a real-hardware capture', rec['provenance'])
        self.assertIn('CP10/CP11', rec['policy_source'])
        self.assertEqual(rec['after']['cpacr'], 0xc0f00000)
        # The same record is on the thread and survives as_record().
        self.assertIs(ts.fp_context, rec)
        self.assertEqual(ts.as_record()['fp_context']['policy'], 'kernel-enabled-vfp')
        # The record is one-shot: a second policy application is refused.
        with self.assertRaises(ValueError):
            k.record_fp_context(actual)

    def test_no_fp_policy_records_nothing(self):
        k = Kernel3DS('minimal-arbiter', thread_context='kernel-tls')
        k.allocate_main_thread([])
        with self.assertRaises(ValueError):
            k.record_fp_context({'actual': 'none'})



# The 28 ARM11 kernel-capability words of THIS title's REAL exheader
# (references/repacks/3ds_pack/decrypted/exheader.bin @0x370, sha256
# 92a234ed...). Word[11] @0x39C = 0xFC00022E is the kernel-release-version
# descriptor; 0xFFFFFFFF words are padding.
REAL_KERNEL_CAPS = (
    0xF0FA9F4E, 0xF1FFBFFF, 0xF2003FE7, 0xFF81FF50, 0xFF81FF58, 0xFF81FF70,
    0xFF81FF78, 0xFF91F000, 0xFF91F600, 0xFF000101, 0xFE000200, 0xFC00022E,
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
)


def make_exheader_blob(caps=REAL_KERNEL_CAPS, stack_size=0x10000) -> bytes:
    """A 0x400-byte exheader carrying a real capability block and stack size."""
    assert len(caps) == 28
    b = bytearray(0x400)
    struct.pack_into('<I', b, 0x1C, stack_size)
    struct.pack_into('<28I', b, 0x370, *caps)
    return bytes(b)


def caps_with_release(descriptor: int, index: int = 11,
                      caps=REAL_KERNEL_CAPS) -> tuple:
    out = list(caps)
    out[index] = descriptor
    return tuple(out)


class ProcessStateFromExheaderTests(unittest.TestCase):
    """ProcessState is built ONLY from the real exheader's kernel-capability
    release descriptor and declared stack_size; missing/conflicting data fails
    closed instead of guessing a version or a linear base."""

    def test_release_descriptor_is_parsed_from_the_real_caps(self):
        ps = ProcessState.from_exheader(make_exheader_blob())
        self.assertEqual(ps.raw_descriptor, 0xFC00022E)
        self.assertEqual(ps.descriptor_index, 11)
        self.assertEqual(ps.descriptor_offset, 0x39C)
        self.assertEqual(ps.kernel_version, 0x22E)
        self.assertEqual(ps.linear_base, LINEAR_HEAP_VADDR_NEW)
        self.assertEqual(ps.fcram_paddr, FCRAM_PADDR)
        self.assertEqual(ps.offset_u32, 0xF0000000)
        self.assertEqual(ps.offset_low, 0xF0000000)
        self.assertEqual(ps.offset_high, 0)
        rec = ps.as_record()
        self.assertEqual(rec['raw_descriptor'], '0xfc00022e')
        self.assertEqual(rec['descriptor_offset'], '0x39c')
        self.assertEqual(rec['kernel_version'], '0x22e')
        self.assertIn('NOT a real-hardware capture', rec['provenance'])
        # The azahar high word is reported as such; no real-kernel claim.
        self.assertIn('NOT claimed', rec['offset_high_word_note'])

    def test_missing_release_descriptor_fails_closed(self):
        caps = tuple(0xFFFFFFFF for _ in range(28))
        with self.assertRaises(ProcessStateError):
            ProcessState.from_exheader(make_exheader_blob(caps))

    def test_conflicting_release_descriptors_fail_closed(self):
        caps = caps_with_release(0xFC00022B, index=3)
        with self.assertRaises(ProcessStateError):
            ProcessState.from_exheader(make_exheader_blob(caps))

    def test_bad_exheader_size_fails_closed(self):
        with self.assertRaises(ProcessStateError):
            ProcessState.from_exheader(make_exheader_blob()[:-16])

    def test_nested_release_type_bits_are_required(self):
        # 0xFF00022E has type 0xFF0: (type & 0xFE0) != 0xFC0, so it is NOT a
        # release descriptor even though it carries a plausible low half.
        caps = caps_with_release(0xFF00022E)
        with self.assertRaises(ProcessStateError):
            ProcessState.from_exheader(make_exheader_blob(caps))

    def test_linear_base_both_kernel_version_branches(self):
        legacy = ProcessState.from_exheader(
            make_exheader_blob(caps_with_release(0xFC00022B)))
        self.assertEqual(legacy.kernel_version, 0x22B)
        self.assertEqual(legacy.linear_base, LINEAR_HEAP_VADDR_LEGACY)
        boundary = ProcessState.from_exheader(
            make_exheader_blob(caps_with_release(0xFC00022C)))
        self.assertEqual(boundary.linear_base, LINEAR_HEAP_VADDR_NEW)
        self.assertEqual(LINEAR_HEAP_VADDR_LEGACY, 0x14000000)
        self.assertEqual(LINEAR_HEAP_VADDR_NEW, 0x30000000)

    def test_u32_subtraction_then_widen_high_word(self):
        for kv, base, expected in (
                (0x22B, LINEAR_HEAP_VADDR_LEGACY, 0x0C000000),
                (0x22E, LINEAR_HEAP_VADDR_NEW, 0xF0000000)):
            ps = ProcessState.from_exheader(
                make_exheader_blob(caps_with_release(0xFC000000 | kv)))
            self.assertEqual(ps.linear_base, base)
            self.assertEqual(ps.offset_u32, (FCRAM_PADDR - base) & 0xFFFFFFFF)
            self.assertEqual(ps.offset_u32, expected)
            # u32 arithmetic first, THEN zero-extension into s64: the high word
            # is 0 even for the wrapping 0xF0000000 case (never 0xFFFFFFFF).
            self.assertEqual(ps.offset_low, expected)
            self.assertEqual(ps.offset_high, 0)

    def test_canonical_stack_range(self):
        ps = ProcessState.from_exheader(make_exheader_blob(stack_size=0x10000))
        self.assertEqual(HEAP_VADDR_END, 0x10000000)
        self.assertEqual((ps.stack_start, ps.stack_end),
                         (0x0FFF0000, HEAP_VADDR_END))
        small = ProcessState.from_exheader(make_exheader_blob(stack_size=0x2000))
        self.assertEqual((small.stack_start, small.stack_end),
                         (0x0FFFE000, HEAP_VADDR_END))

    def test_bad_stack_size_fails_closed(self):
        for bad in (0, 0x1001, 0x08000000 + 0x1000):
            with self.assertRaises(ProcessStateError):
                ProcessState.from_exheader(make_exheader_blob(stack_size=bad))

    def test_get_process_info_current_process_type20(self):
        ps = ProcessState.from_exheader(make_exheader_blob())
        self.assertEqual(CUR_PROCESS_HANDLE, 0xFFFF8001)
        self.assertEqual(PROCESS_INFO_TYPE_LINEAR_BASE_ADDR_OFFSET, 20)
        res = ps.get_process_info(CUR_PROCESS_HANDLE,
                                  PROCESS_INFO_TYPE_LINEAR_BASE_ADDR_OFFSET)
        self.assertTrue(res['ok'])
        self.assertEqual(res['result'], 0)
        self.assertEqual((res['low'], res['high']), (0xF0000000, 0))
        self.assertEqual(res['process_handle'], CUR_PROCESS_HANDLE)
        self.assertEqual(res['info_type'], 20)

    def test_get_process_info_unknown_handle_fails_closed(self):
        ps = ProcessState.from_exheader(make_exheader_blob())
        # An AddressArbiter handle (1, 2, ...) is not a process; neither is 0
        # nor a near-miss of the pseudo handle.
        for handle in (0, 1, 0x0000FFFF, 0xFFFF8000):
            res = ps.get_process_info(handle,
                                      PROCESS_INFO_TYPE_LINEAR_BASE_ADDR_OFFSET)
            self.assertFalse(res['ok'])
            self.assertEqual(res['reason'], 'unknown_process_handle')
            self.assertNotIn('low', res)
            self.assertNotIn('result', res)

    def test_get_process_info_other_types_fail_closed(self):
        ps = ProcessState.from_exheader(make_exheader_blob())
        for info_type in (0, 19, 21, 0xFFFF):
            res = ps.get_process_info(CUR_PROCESS_HANDLE, info_type)
            self.assertFalse(res['ok'])
            self.assertEqual(res['reason'], 'unsupported_type')
            self.assertNotIn('low', res)
        self.assertEqual(ps.get_process_info(None, 20)['reason'], 'missing_input')
        self.assertEqual(ps.get_process_info(CUR_PROCESS_HANDLE, None)['reason'],
                         'missing_input')


class KernelProcessInfoDispatchTests(unittest.TestCase):
    """The process-info kernel mode answers exactly one request shape."""

    def _ps(self):
        return ProcessState.from_exheader(make_exheader_blob())

    def test_dispatch_type20_returns_the_two_words(self):
        ps = self._ps()
        k = Kernel3DS('minimal-process-info', process_state=ps)
        self.assertIs(k.process_state, ps)
        r = k.dispatch(SVC_GET_PROCESS_INFO, 0x12c258, 1,
                       {'process': CUR_PROCESS_HANDLE, 'type': 20})
        assert r is not None
        self.assertEqual(r['service'], 'GetProcessInfo')
        self.assertEqual((r['result'], r['low'], r['high']), (0, 0xF0000000, 0))
        self.assertEqual(k.process_info_count, 1)

    def test_dispatch_other_requests_fail_closed_not_success(self):
        k = Kernel3DS('minimal-process-info', process_state=self._ps())
        wrong_handle = k.dispatch(SVC_GET_PROCESS_INFO, 0x12c258, 1,
                                  {'process': 1, 'type': 20})
        assert wrong_handle is not None
        self.assertIn('failclosed', wrong_handle)
        self.assertEqual(wrong_handle['failclosed']['reason'],
                         'unknown_process_handle')
        other_type = k.dispatch(SVC_GET_PROCESS_INFO, 0x12c258, 2,
                                {'process': CUR_PROCESS_HANDLE, 'type': 19})
        assert other_type is not None
        self.assertIn('failclosed', other_type)
        self.assertNotIn('low', other_type)
        self.assertEqual(k.process_info_count, 0)

    def test_svc_2b_stays_unhandled_without_the_process_info_mode(self):
        for mode in ('minimal-arbiter', 'minimal-memory-query'):
            k = Kernel3DS(mode)
            self.assertIsNone(k.dispatch(SVC_GET_PROCESS_INFO, 0x12c258, 1,
                                         {'process': CUR_PROCESS_HANDLE, 'type': 20}))

    def test_process_info_mode_and_state_are_required_together(self):
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-process-info')
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter', process_state=self._ps())
        # kernel-tls is allowed with the process-info mode.
        k = Kernel3DS('minimal-process-info', thread_context='kernel-tls',
                      process_state=self._ps())
        self.assertEqual(k.thread_context, 'kernel-tls')


class SrvNamedPortRegistrationTests(unittest.TestCase):
    """minimal-srv-connect registers exactly ONE named port with a real
    server-side object; no other name exists in this guest kernel."""

    def _ps(self):
        return ProcessState.from_exheader(make_exheader_blob())

    def _kernel(self, **kw):
        return Kernel3DS('minimal-srv-connect', process_state=self._ps(), **kw)

    def test_exactly_the_srv_port_is_registered(self):
        k = self._kernel()
        self.assertEqual(sorted(k.named_ports), [SRV_PORT_NAME])
        port = k.named_ports[SRV_PORT_NAME]
        self.assertIsInstance(port, NamedPort)
        self.assertEqual(port.name, 'srv:')
        self.assertEqual((port.client_port_name, port.server_port_name),
                         ('srv:_Client', 'srv:_Server'))
        self.assertEqual(port.max_sessions, SRV_PORT_MAX_SESSIONS)
        self.assertIn('srv.cpp:293', port.max_sessions_source)
        self.assertIn('NOT a verified retail-kernel constant',
                      port.max_sessions_source)
        self.assertIsInstance(port.server_backend, SrvServerService)
        self.assertEqual(port.server_backend.commands_implemented, ())
        self.assertEqual((port.active_sessions, port.total_connections,
                          port.pending_sessions), (0, 0, []))

    def test_registration_is_explicit_and_unique(self):
        k = self._kernel()
        with self.assertRaises(ValueError):
            k.register_named_port('srv:', 1, 'test', server_backend=SrvServerService())
        # Negative case: a backend-less port must be rejected at runtime. The
        # None is passed through an Any-typed local on purpose -- the real
        # signature stays non-optional (register_named_port raises TypeError),
        # so this is a runtime-guard test, not a relaxed API.
        no_backend: Any = None
        with self.assertRaises(TypeError):
            k.register_named_port('other:', 1, 'test', server_backend=no_backend)
        with self.assertRaises(ValueError):
            k.register_named_port('toolongname12', 1, 'test',
                                  server_backend=SrvServerService())
        self.assertEqual(sorted(k.named_ports), [SRV_PORT_NAME])
        self.assertEqual(PORT_NAME_MAX_LENGTH, 11)

    def test_named_ports_exist_only_in_the_srv_mode(self):
        for mode in ('minimal-arbiter', 'minimal-memory-query',
                     'minimal-process-info'):
            if mode == 'minimal-process-info':
                k = Kernel3DS(mode, process_state=self._ps())
            else:
                k = Kernel3DS(mode)
            self.assertEqual(k.named_ports, {})
            with self.assertRaises(ValueError):
                k.register_named_port('x:', 1, 'test', server_backend=SrvServerService())


class SrvConnectToPortTests(unittest.TestCase):
    """SVC 0x2D creates a real paired session, binds the guest handle to the
    ClientSession OBJECT, and refuses everything it cannot prove."""

    def _ps(self):
        return ProcessState.from_exheader(make_exheader_blob())

    def _kernel(self, **kw):
        return Kernel3DS('minimal-srv-connect', process_state=self._ps(), **kw)

    def _connect(self, k, name='srv:', name_validation=None):
        r = k.dispatch(SVC_CONNECT_TO_PORT, 0x12defc, 351613,
                       {'port_name': name,
                        'name_validation': name_validation or {'ok': True, 'name': name}})
        assert r is not None
        return r

    def test_connect_returns_object_backed_handle_with_both_ends(self):
        k = self._kernel()
        r = self._connect(k)
        self.assertEqual(r['service'], 'ConnectToPort')
        self.assertEqual(r['result'], 0)
        session = r['session']
        self.assertIsInstance(session, ClientSession)
        self.assertEqual(r['handle'], session.handle)
        self.assertEqual(r['handle'], 1)
        # The handle resolves to the SAME session object (no bare integer).
        assert k.handles is not None
        self.assertIs(k.handles.lookup(r['handle']), session)
        server = session.server_session
        self.assertIsInstance(server, ServerSession)
        self.assertIs(server.client_session, session)
        self.assertEqual(server.port_name, 'srv:')
        self.assertEqual(server.owner, session.owner)
        # Port state: one active session, handed to the bound service object.
        # client_port.cpp:35-39: the HLE-handler branch DELIVERS the server
        # session, it does not also queue it for AcceptSession -- so the
        # accept-pending list stays empty.
        port = r['port']
        self.assertEqual(port.active_sessions, 1)
        self.assertEqual(port.total_connections, 1)
        self.assertEqual(port.pending_sessions, [])
        self.assertEqual(port.as_record()['pending_session_ids'], [])
        self.assertTrue(server.handed_to_backend)
        self.assertFalse(server.accepted)
        self.assertFalse(server.as_record()['pending_for_accept'])
        self.assertEqual(port.server_backend.handed_server_sessions,
                         [server.session_id])
        self.assertEqual(port.server_backend.connected_clients,
                         [session.session_id])
        self.assertEqual(session.replies_sent, 0)
        self.assertFalse(session.closed)
        self.assertEqual(k.connect_count, 1)

    def test_owner_process_state_is_traceable(self):
        k = self._kernel()
        r = self._connect(k)
        owner = r['session'].owner
        self.assertEqual(owner['process_handle_pseudo_current'], '0xffff8001')
        self.assertEqual(owner['kernel_version'], '0x22e')
        self.assertEqual(owner['linear_base'], '0x30000000')
        self.assertIn('REAL exheader', owner['process_state_source'])

    def test_unknown_port_name_creates_no_session(self):
        k = self._kernel()
        r = self._connect(k, name='srv:pm')
        self.assertIn('failclosed', r)
        self.assertEqual(r['failclosed']['reason'], 'unknown_named_port')
        self.assertEqual(r['failclosed']['registered_ports'], ['srv:'])
        self.assertNotIn('result', r)
        self.assertNotIn('handle', r)
        assert k.handles is not None
        self.assertEqual(k.handles.open_count, 0)
        port = k.named_ports[SRV_PORT_NAME]
        self.assertEqual((port.active_sessions, port.total_connections,
                          port.sessions), (0, 0, []))

    def test_missing_name_input_is_refused(self):
        k = self._kernel()
        r = k.dispatch(SVC_CONNECT_TO_PORT, 0x12defc, 1, None)
        assert r is not None
        self.assertEqual(r['failclosed']['reason'], 'missing_port_name')
        assert k.handles is not None
        self.assertEqual(k.handles.open_count, 0)

    def test_capacity_reached_is_refused_without_extra_session(self):
        k = self._kernel()
        k.register_named_port('tiny:', 1, 'test policy', server_backend=SrvServerService())
        first = k.dispatch(SVC_CONNECT_TO_PORT, 0x1, 1, {'port_name': 'tiny:'})
        assert first is not None and first['result'] == 0
        second = self._connect(k, name='tiny:')
        self.assertIn('failclosed', second)
        self.assertEqual(second['failclosed']['reason'], 'max_connections_reached')
        port = k.named_ports['tiny:']
        self.assertEqual(port.active_sessions, 1)
        self.assertEqual(port.refused_connections, 1)
        self.assertEqual(len(port.sessions), 1)

    def test_close_releases_capacity_and_closes_both_ends(self):
        k = self._kernel()
        r = self._connect(k)
        session = r['session']
        port = r['port']
        handle = r['handle']
        assert k.handles is not None
        k.handles.close(handle)
        self.assertTrue(session.closed)
        self.assertTrue(session.server_session.closed)
        self.assertEqual(port.active_sessions, 0)
        self.assertEqual(port.pending_sessions, [])
        self.assertEqual(port.server_backend.connected_clients, [])
        self.assertEqual(port.server_backend.handed_server_sessions, [])
        self.assertIsNone(k.handles.lookup(handle))
        # A new connect succeeds and gets a NEW handle (the old one is gone).
        again = self._connect(k)
        self.assertNotEqual(again['handle'], handle)
        self.assertEqual(k.handles.lookup(again['handle']), again['session'])
        self.assertEqual(port.active_sessions, 1)

    def test_handle_table_full_rolls_the_session_back(self):
        k = self._kernel(capacity=1)
        # Fill the only slot with a real AddressArbiter object.
        arb = k.dispatch(SVC_CREATE_ADDRESS_ARBITER, 0x12b114, 1)
        assert arb is not None and arb['result'] == 0
        r = self._connect(k)
        self.assertTrue(r.get('limit'))
        port = k.named_ports[SRV_PORT_NAME]
        # Everything the failed connect created was undone.
        self.assertEqual(port.active_sessions, 0)
        self.assertEqual(port.total_connections, 0)
        self.assertEqual(port.sessions, [])
        self.assertEqual(port.pending_sessions, [])
        self.assertEqual(port.server_backend.connected_clients, [])
        self.assertEqual(port.server_backend.handed_server_sessions, [])
        self.assertEqual(port.rollbacks, 1)
        assert k.handles is not None
        self.assertEqual(k.handles.open_count, 1)  # only the arbiter
        self.assertEqual(k.connect_count, 0)

    def test_svc_2d_is_unhandled_outside_the_srv_mode(self):
        for mode in ('none', 'minimal-arbiter', 'minimal-memory-query'):
            k = Kernel3DS(mode)
            self.assertIsNone(k.dispatch(SVC_CONNECT_TO_PORT, 0x12defc, 1,
                                         {'port_name': 'srv:'}))
        k = Kernel3DS('minimal-process-info', process_state=self._ps())
        self.assertIsNone(k.dispatch(SVC_CONNECT_TO_PORT, 0x12defc, 1,
                                     {'port_name': 'srv:'}))

    def test_srv_mode_inherits_the_earlier_services(self):
        k = self._kernel()
        self.assertIsNotNone(k.dispatch(SVC_CREATE_ADDRESS_ARBITER, 0x12b114, 1))
        query = k.dispatch(SVC_QUERY_MEMORY, 0x12b12c, 1, {'address': 0x1000})
        assert query is not None
        self.assertIn('failclosed', query)
        info = k.dispatch(SVC_GET_PROCESS_INFO, 0x12c258, 1,
                          {'process': CUR_PROCESS_HANDLE, 'type': 20})
        assert info is not None
        self.assertEqual((info['result'], info['low']), (0, 0xF0000000))

    def test_svc_32_is_still_unhandled_in_the_srv_mode(self):
        k = self._kernel()
        self.assertIsNone(k.dispatch(SVC_SEND_SYNC_REQUEST, 0x12acbc, 1, None))

    def test_srv_mode_requires_the_exheader_process_state(self):
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-srv-connect')
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter', process_state=self._ps())


class SyntheticPidIdentityTests(unittest.TestCase):
    """The caller PID is a HOST-KERNEL allocation with its own provenance.

    It is NOT exheader-derived, NOT a retail PID and NOT read from any IPC
    request. The allocator is monotonic inside one kernel lifetime, and every
    identity read of the same process must return the same value.
    """

    def _ps(self):
        return ProcessState.from_exheader(make_exheader_blob())

    def test_allocator_starts_at_the_policy_base_and_never_reuses(self):
        alloc = SyntheticPidAllocator()
        self.assertEqual(SRV_HOST_PID_START, 0x10)
        self.assertEqual(alloc.start, SRV_HOST_PID_START)
        first = alloc.allocate()
        second = alloc.allocate()
        third = alloc.allocate()
        self.assertEqual(first, SRV_HOST_PID_START)
        self.assertEqual((second, third), (first + 1, first + 2))
        self.assertEqual(len(set(alloc.issued)), 3)
        rec = alloc.as_record()
        self.assertTrue(rec['monotonic_within_kernel_lifetime'])
        self.assertFalse(rec['reuses_values'])
        self.assertEqual(rec['issued'], [hex(first), hex(second), hex(third)])
        self.assertIn('NOT a retail PID', rec['source'])

    def test_allocator_rejects_a_useless_base(self):
        with self.assertRaises(ValueError):
            SyntheticPidAllocator(0)
        with self.assertRaises(ValueError):
            SyntheticPidAllocator(SRV_SESSION_UNBOUND_PID)

    def test_identity_is_allocated_once_at_process_creation(self):
        k = Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                      thread_context='kernel-tls', srv_protocol='register-client')
        identity = k.process_identity
        self.assertIsInstance(identity, ProcessIdentity)
        assert identity is not None
        self.assertEqual(identity.pid, SRV_HOST_PID_START)
        assert k.pid_allocator is not None
        self.assertEqual(k.pid_allocator.issued, [SRV_HOST_PID_START])
        rec = identity.as_record()
        self.assertIn('synthetic PID', rec['provenance'])
        self.assertIn('NOT an exheader-derived value', rec['provenance'])
        self.assertIn('process creation', rec['assigned_at'])
        # The identity is stable: repeated reads return the SAME value and do
        # not allocate a new one.
        self.assertEqual(k.process_identity, identity)
        self.assertEqual(identity.pid, SRV_HOST_PID_START)
        self.assertEqual(k.pid_allocator.issued, [SRV_HOST_PID_START])

    def test_different_kernel_instances_allocate_independently(self):
        k1 = Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                       thread_context='kernel-tls', srv_protocol='register-client')
        k2 = Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                       thread_context='kernel-tls', srv_protocol='register-client')
        assert k1.process_identity is not None and k2.process_identity is not None
        self.assertEqual(k1.process_identity.pid, k2.process_identity.pid)
        self.assertIsNot(k1.pid_allocator, k2.pid_allocator)
        # A second process inside ONE kernel gets the next value (monotonic).
        assert k1.pid_allocator is not None
        self.assertEqual(k1.pid_allocator.allocate(), SRV_HOST_PID_START + 1)

    def test_no_identity_without_the_srv_protocol(self):
        k = Kernel3DS('minimal-srv-connect', process_state=self._ps())
        self.assertIsNone(k.process_identity)
        self.assertIsNone(k.pid_allocator)
        self.assertNotIn('host_pid', k.owner_record())

    def test_protocol_needs_mode_state_and_tls(self):
        ps = self._ps()
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-process-info', process_state=ps,
                      thread_context='kernel-tls', srv_protocol='register-client')
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-srv-connect', process_state=ps,
                      srv_protocol='register-client')
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-srv-connect', thread_context='kernel-tls',
                      srv_protocol='register-client')
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-srv-connect', process_state=ps,
                      thread_context='kernel-tls', srv_protocol='bogus')
        self.assertEqual(SRV_PROTOCOLS, ('none', 'register-client', 'app-notifications'))


class RegisterClientCommandTests(unittest.TestCase):
    """srv: command 1 -- and ONLY command 1 -- is answered.

    The checks are the whole-word header/descriptor gate of Luma
    ``srv.c:20-31``; the caller PID is the kernel's own identity, never the
    client's placeholder word.
    """

    HEADER = 0x10002
    DESC = 0x20

    def _ps(self):
        return ProcessState.from_exheader(make_exheader_blob())

    def _kernel(self, srv_protocol='register-client'):
        return Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                         thread_context='kernel-tls', srv_protocol=srv_protocol)

    def _connect(self, k, name='srv:'):
        r = k.dispatch(SVC_CONNECT_TO_PORT, 0x12defc, 1, {'port_name': name})
        assert r is not None and r['result'] == 0
        return r['session']

    def _snapshot(self, header=HEADER, desc=DESC, pid_known=False,
                  pid_value=0xDEADBEEF, extra_words=(), command_buffer=0x80,
                  span_limit=0x100):
        header_word = srv_ipc.IpcWord('header', 0, command_buffer, True, header)
        normal = tuple(srv_ipc.IpcWord('normal', i, command_buffer + 4 + 4 * i,
                                       True, w) for i, w in enumerate(extra_words))
        desc_addr = command_buffer + 4 + 4 * len(extra_words)
        translate = (srv_ipc.IpcWord('translate', 0, desc_addr, True, desc),
                     srv_ipc.IpcWord('translate', 1, desc_addr + 4, pid_known,
                                     pid_value if pid_known else None))
        return srv_ipc.RequestSnapshot(command_buffer=command_buffer,
                                       span_limit=span_limit, header=header_word,
                                       normal_words=normal,
                                       translate_words=translate)

    def test_bound_pid_starts_unbound(self):
        k = self._kernel()
        session = self._connect(k)
        server = session.server_session
        self.assertEqual(SRV_SESSION_UNBOUND_PID, 0xFFFFFFFF)
        self.assertEqual(server.bound_pid, SRV_SESSION_UNBOUND_PID)
        self.assertFalse(server.bound)
        self.assertEqual(server.pid_bindings, 0)
        self.assertEqual(server.owner_pid, SRV_HOST_PID_START)
        self.assertEqual(server.as_record()['bound_pid'], '0xffffffff')
        # The session owner record carries the kernel identity, not a guess.
        self.assertEqual(session.owner['host_pid'], '0x10')

    def test_register_client_binds_the_owner_pid_and_plans_the_reply(self):
        k = self._kernel()
        session = self._connect(k)
        answer = k.answer_send_sync_request(session, self._snapshot())
        self.assertTrue(answer.ok)
        decision = answer.decision
        assert decision is not None and decision.reply is not None
        self.assertEqual(answer.bound_pid, SRV_HOST_PID_START)
        self.assertEqual(decision.translated_words,
                         (self.HEADER, self.DESC, SRV_HOST_PID_START))
        self.assertEqual(decision.reply.wire_words, (0x10040, 0))
        self.assertEqual(decision.reply.payload, bytes.fromhex('4000010000000000'))
        self.assertEqual(decision.reply.byte_length, 8)
        self.assertEqual(session.server_session.bound_pid, SRV_HOST_PID_START)
        self.assertEqual(session.server_session.pid_bindings, 1)
        self.assertEqual(session.replies_sent, 1)
        self.assertEqual(k.sync_requests_answered, 1)
        service = k.srv_service()
        assert service is not None
        self.assertEqual(service.commands_implemented, (1,))
        self.assertEqual(service.replies_sent, 1)
        # The translated request is a SERVER-SIDE view only.
        translated = decision.record['translated_request']
        self.assertFalse(translated['written_to_client_memory'])
        self.assertIn('server-side view only', translated['provenance'])

    def test_duplicate_legal_command_overwrites_the_same_pid(self):
        k = self._kernel()
        session = self._connect(k)
        for _ in range(3):
            self.assertTrue(k.answer_send_sync_request(session, self._snapshot()).ok)
        server = session.server_session
        self.assertEqual(server.bound_pid, SRV_HOST_PID_START)
        self.assertEqual(server.pid_bindings, 3)
        self.assertEqual(server.pid_binding_history, [SRV_HOST_PID_START] * 3)
        self.assertEqual(session.replies_sent, 3)

    def test_header_is_matched_as_a_whole_word(self):
        k = self._kernel()
        session = self._connect(k)
        cases = {
            0x10002: None,                                   # accepted
            0x10042: 'register_client_header_mismatch',      # 1 normal word
            0x10003: 'register_client_header_mismatch',      # 3 translate words
            0x11002: 'register_client_header_mismatch',      # unused bits 12-15
            0x80010002: 'unsupported_command',               # command id 0x8001
            0x00050000: 'unsupported_command',               # another command id
            0x00010002 | (2 << 16): 'unsupported_command',   # command id 3
        }
        for header, reason in cases.items():
            answer = k.answer_send_sync_request(session, self._snapshot(header=header))
            if reason is None:
                self.assertTrue(answer.ok, hex(header))
                self.assertIsNotNone(answer.decision)
            else:
                self.assertFalse(answer.ok, hex(header))
                self.assertEqual(answer.reason, reason, hex(header))
                self.assertIsNone(answer.decision.reply if answer.decision else None)
                assert answer.failclosed is not None
                self.assertIsNone(answer.failclosed['reply'])
        self.assertEqual(k.sync_requests_refused, len(cases) - 1)
        service = k.srv_service()
        assert service is not None
        self.assertEqual(service.refused_requests, len(cases) - 1)

    def test_descriptor_must_be_exactly_the_calling_pid_word(self):
        k = self._kernel()
        session = self._connect(k)
        for desc in (0x21, 0x30, 0x40, 0x00, 0x120):
            answer = k.answer_send_sync_request(session, self._snapshot(desc=desc))
            self.assertFalse(answer.ok, hex(desc))
            self.assertEqual(answer.reason, 'unverified_descriptor')
            assert answer.failclosed is not None
            self.assertEqual(answer.failclosed['descriptor']['value'], hex(desc))
        self.assertEqual(session.server_session.bound_pid, SRV_SESSION_UNBOUND_PID)

    def test_uninitialized_header_and_descriptor_are_unknown_not_zero(self):
        k = self._kernel()
        session = self._connect(k)
        unknown_header = srv_ipc.RequestSnapshot(
            command_buffer=0x80, span_limit=0x100,
            header=srv_ipc.IpcWord('header', 0, 0x80, False, None))
        answer = k.answer_send_sync_request(session, unknown_header)
        self.assertEqual(answer.reason, 'uninitialized_command_header')
        snap = self._snapshot()
        unknown_desc = srv_ipc.RequestSnapshot(
            command_buffer=0x80, span_limit=0x100, header=snap.header,
            translate_words=(srv_ipc.IpcWord('translate', 0, 0x84, False, None),
                             srv_ipc.IpcWord('translate', 1, 0x88, False, None)))
        answer = k.answer_send_sync_request(session, unknown_desc)
        self.assertEqual(answer.reason, 'unverified_descriptor_uninitialized')
        self.assertFalse(answer.ok)
        self.assertEqual(session.server_session.bound_pid, SRV_SESSION_UNBOUND_PID)
        self.assertEqual(k.sync_requests_answered, 0)

    def test_unknown_placeholder_is_allowed_and_never_consumed(self):
        k = self._kernel()
        session = self._connect(k)
        answer = k.answer_send_sync_request(session, self._snapshot(pid_known=False))
        self.assertTrue(answer.ok)
        decision = answer.decision
        assert decision is not None and decision.reply is not None
        placeholder = decision.record['placeholder']
        self.assertFalse(placeholder['guest_written'])
        self.assertIsNone(placeholder['observed_guest_value'])
        self.assertFalse(placeholder['consumed'])
        self.assertFalse(placeholder['used_as_caller_pid'])
        translated = decision.translated_words
        assert translated is not None
        self.assertEqual(translated[2], SRV_HOST_PID_START)

    def test_malicious_placeholder_is_replaced_by_the_trusted_pid(self):
        k = self._kernel()
        session = self._connect(k)
        answer = k.answer_send_sync_request(
            session, self._snapshot(pid_known=True, pid_value=0xDEADBEEF))
        self.assertTrue(answer.ok)
        decision = answer.decision
        assert decision is not None and decision.reply is not None
        placeholder = decision.record['placeholder']
        self.assertTrue(placeholder['guest_written'])
        self.assertEqual(placeholder['observed_guest_value'], '0xdeadbeef')
        self.assertFalse(placeholder['consumed'])
        # The server sees the TRUSTED identity, never the guest word.
        translated = decision.translated_words
        assert translated is not None
        self.assertEqual(translated[2], SRV_HOST_PID_START)
        self.assertEqual(session.server_session.bound_pid, SRV_HOST_PID_START)
        self.assertEqual(session.server_session.bound_pid, k.process_identity.pid
                         if k.process_identity else None)

    def test_oversize_declared_span_is_refused(self):
        k = self._kernel()
        session = self._connect(k)
        answer = k.answer_send_sync_request(
            session, self._snapshot(header=0x10FFF))  # 63 normal + 63 translate
        self.assertEqual(answer.reason, 'declared_span_exceeds_command_buffer')
        self.assertFalse(answer.ok)

    def test_kernel_reply_mask_licenses_only_the_bytes_it_wrote(self):
        ts = ThreadState(0x1000, 1, 0)
        ts.record_write(0x1000, 4)                     # guest wrote the header
        self.assertTrue(ts.is_guest_written(0x1000, 4))
        self.assertFalse(ts.is_initialized(0x1004, 4))  # not known yet
        marked = ts.record_kernel_write(0x1000, 8, 'test reply', pc=0x100)
        self.assertEqual(marked, 8)
        # The reply licenses exactly its own 8 bytes, nothing more.
        self.assertTrue(ts.is_initialized(0x1004, 4))
        self.assertFalse(ts.is_guest_written(0x1004, 4))
        self.assertFalse(ts.is_initialized(0x1008, 4))
        self.assertEqual(ts.initialized_bytes, 4)
        self.assertEqual(ts.kernel_written_bytes, 8)
        self.assertEqual(ts.known_bytes, 8)
        rec = ts.as_record()
        self.assertEqual(rec['initialized_range_bytes'], [['0x0', '0x4']])
        self.assertEqual(rec['kernel_written_range_bytes'], [['0x0', '0x8']])
        self.assertEqual(rec['known_range_bytes'], [['0x0', '0x8']])
        self.assertEqual(rec['kernel_writes'][0]['reason'], 'test reply')
        self.assertIn('provenance_split', rec)
        with self.assertRaises(ValueError):
            ts.record_kernel_write(ts.slot_end(), 4, 'outside the slot')

    def test_no_command_other_than_one_is_answered(self):
        k = self._kernel()
        session = self._connect(k)
        for cmd in (0, 2, 3, 0x10, 0x501):
            header = srv_ipc.make_ipc_header(cmd, 0, 0)
            answer = k.answer_send_sync_request(session, self._snapshot(header=header))
            self.assertFalse(answer.ok, hex(cmd))
            self.assertEqual(answer.reason, 'unsupported_command')
            self.assertIsNone(answer.decision.reply if answer.decision else None)
        self.assertEqual(session.replies_sent, 0)
        self.assertEqual(session.server_session.bound_pid, SRV_SESSION_UNBOUND_PID)

    def test_protocol_off_refuses_without_a_reply(self):
        k = self._kernel(srv_protocol='none')
        session = self._connect(k)
        answer = k.answer_send_sync_request(session, self._snapshot())
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'srv_protocol_disabled')
        self.assertEqual(k.srv_commands_implemented, [])
        service = k.srv_service()
        assert service is not None
        self.assertEqual(service.commands_implemented, ())
        self.assertEqual(session.server_session.bound_pid, SRV_SESSION_UNBOUND_PID)

    def test_runner_detected_refusal_is_counted_once(self):
        k = self._kernel()
        self._connect(k)
        answer = k.refuse_send_sync_request('uninitialized_command_header', 'test')
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'uninitialized_command_header')
        self.assertEqual(k.sync_requests_refused, 1)
        self.assertEqual(k.sync_requests_answered, 0)
        service = k.srv_service()
        assert service is not None
        self.assertEqual(service.refused_requests, 1)

    def test_closed_and_foreign_sessions_are_refused(self):
        k = self._kernel()
        session = self._connect(k)
        assert k.handles is not None
        closed = self._connect(k)
        k.handles.close(closed.handle)
        answer = k.answer_send_sync_request(closed, self._snapshot())
        self.assertEqual(answer.reason, 'session_closed')
        self.assertFalse(answer.ok)
        # A session on another port is not the srv: endpoint.
        k.register_named_port('other:', 2, 'test', server_backend=SrvServerService())
        other = self._connect(k, name='other:')
        answer = k.answer_send_sync_request(other, self._snapshot())
        self.assertEqual(answer.reason, 'not_the_srv_port')
        assert answer.failclosed is not None
        self.assertEqual(answer.failclosed['port_name'], 'other:')
        # An unknown/missing session is refused too.
        answer = k.answer_send_sync_request(None, self._snapshot())
        self.assertEqual(answer.reason, 'unknown_session_handle')
        self.assertEqual(session.server_session.bound_pid, SRV_SESSION_UNBOUND_PID)

    def test_a_non_session_kernel_object_is_refused_by_kind(self):
        k = self._kernel()
        self._connect(k)
        arb = k.dispatch(SVC_CREATE_ADDRESS_ARBITER, 0x12b114, 1)
        assert arb is not None
        answer = k.answer_send_sync_request(arb['object'], self._snapshot())
        self.assertFalse(answer.ok)
        self.assertEqual(answer.reason, 'wrong_handle_kind')
        assert answer.failclosed is not None
        self.assertEqual(answer.failclosed['object_type'], 'AddressArbiter')
        self.assertEqual(k.sync_requests_answered, 0)

    def test_binding_grants_no_acl_and_no_extra_state(self):
        k = self._kernel()
        session = self._connect(k)
        before = set(vars(session.server_session))
        self.assertTrue(k.answer_send_sync_request(session, self._snapshot()).ok)
        after = set(vars(session.server_session))
        # ONLY the PID-binding fields changed/grew.
        self.assertEqual(after - before, set())
        for absent in ('acl', 'service_access_list', 'process_data',
                       'registered_processes'):
            self.assertFalse(hasattr(k, absent))
            self.assertFalse(hasattr(session.server_session, absent))
        record = session.server_session.as_record()
        self.assertNotIn('acl', record)
        self.assertIn('no ACL, no privilege', record['bound_pid_note'])
        # srv:pm and PM registration are not implemented by this round.
        self.assertNotIn('srv:pm', k.named_ports)


class ThreadIdAllocatorTests(unittest.TestCase):
    """The thread identity is a HOST allocation with explicit provenance: a
    small monotonic per-kernel counter, started at 1 (the value the accepted
    runs already recorded), never a per-query increment and never a constant
    written into the answer."""

    def test_starts_at_one_and_never_reuses(self):
        alloc = ThreadIdAllocator()
        self.assertEqual(THREAD_ID_START, 1)
        self.assertEqual(alloc.start, THREAD_ID_START)
        ids = [alloc.allocate() for _ in range(3)]
        self.assertEqual(ids, [1, 2, 3])
        self.assertEqual(len(set(ids)), 3)
        rec = alloc.as_record()
        self.assertTrue(rec['monotonic_within_kernel_lifetime'])
        self.assertFalse(rec['reuses_values'])
        self.assertEqual(rec['allocs_per_query'], 0)
        self.assertEqual(rec['issued'], ['0x1', '0x2', '0x3'])
        self.assertIn('NOT a captured real-console thread id', rec['source'])

    def test_rejects_a_useless_start(self):
        with self.assertRaises(ValueError):
            ThreadIdAllocator(0)
        with self.assertRaises(ValueError):
            ThreadIdAllocator(0x100000000)


class ThreadIdentityAllocationTests(unittest.TestCase):
    """The id is allocated ONCE, when the ThreadState is created, and stored on
    that same object; it is independent of the PID and the TLS slot address."""

    def _ps(self):
        return ProcessState.from_exheader(make_exheader_blob())

    def _kernel(self, **kw):
        return Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                         thread_context='kernel-tls', **kw)

    def test_identity_is_allocated_once_at_thread_creation(self):
        k = self._kernel(thread_queries='current-id', srv_protocol='register-client')
        allocator = k.thread_id_allocator
        self.assertIsInstance(allocator, ThreadIdAllocator)
        assert allocator is not None
        self.assertEqual(allocator.issued, [])
        thread = k.allocate_main_thread([])
        self.assertEqual(thread.thread_id, THREAD_ID_START)
        self.assertEqual(allocator.issued, [THREAD_ID_START])
        prov = thread.thread_id_provenance
        self.assertIsNotNone(prov)
        assert prov is not None
        self.assertIn('allocated ONCE', prov['source'])
        self.assertIn('Kernel3DS.allocate_main_thread', prov['allocated_at'])
        self.assertIn('next_thread_id', prov['policy_source'])
        self.assertIn('NOT a captured real-console', prov['policy_source'])
        # Distinct from the synthetic PID and from the TLS slot address.
        self.assertEqual(prov['distinct_from']['process_pid'],
                         hex(SRV_HOST_PID_START))
        self.assertEqual(prov['distinct_from']['tls_slot_base'], hex(thread.slot_base))
        self.assertNotIn('thread handle', prov['not_a_handle'].split(' (')[0])
        self.assertIn('not a HandleTable entry', prov['not_a_handle'])
        self.assertIn(f'{CUR_THREAD_HANDLE:#010x}', prov['not_a_handle'])
        self.assertIn(f'{CUR_PROCESS_HANDLE:#010x}', prov['not_a_handle'])
        # The record is part of the ThreadState record and is not recomputed.
        rec = thread.as_record()
        self.assertEqual(rec['thread_id'], THREAD_ID_START)
        self.assertEqual(rec['thread_id_provenance']['allocator']['issued'],
                         [hex(THREAD_ID_START)])
        self.assertEqual(allocator.issued, [THREAD_ID_START])

    def test_old_profile_keeps_the_same_value_and_values_do_not_move(self):
        # A run WITHOUT the thread-query feature keeps thread_id == 1 and gains
        # only the additive allocation provenance.
        k = self._kernel()
        thread = k.allocate_main_thread([])
        self.assertEqual(thread.thread_id, 1)
        self.assertIsNotNone(thread.thread_id_provenance)
        self.assertIsNone(k.dispatch(SVC_GET_THREAD_ID, 0x1, 1, {'thread': CUR_THREAD_HANDLE}))
        # The id is NOT a function of the TLS page, and two kernels agree on the
        # default only because both start their own counter at 1.
        k2 = self._kernel()
        thread2 = k2.allocate_main_thread([(TLS_DEFAULT_PAGE_BASE, TLS_DEFAULT_PAGE_BASE + TLS_PAGE_SIZE)])
        self.assertNotEqual(thread2.slot_base, thread.slot_base)
        self.assertEqual(thread2.thread_id, thread.thread_id)
        self.assertIsNot(k2.thread_id_allocator, k.thread_id_allocator)
        assert k2.thread_id_allocator is not None
        self.assertEqual(k2.thread_id_allocator.allocate(), THREAD_ID_START + 1)

    def test_no_allocator_without_the_thread_context(self):
        k = Kernel3DS('minimal-srv-connect', process_state=self._ps())
        self.assertIsNone(k.thread_id_allocator)
        self.assertIsNone(k.thread_state)

    def test_policy_requires_the_thread_context(self):
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                      thread_queries='current-id')
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter', thread_queries='current-id')
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter', thread_context='kernel-tls',
                      thread_queries='bogus')
        self.assertEqual(THREAD_QUERIES, ('none', 'current-id'))


class GetThreadIdDispatchTests(unittest.TestCase):
    """SVC 0x37 answers the pseudo-CURRENT-THREAD handle only, from the existing
    ThreadState; every other input fails closed with no invented Result."""

    def _ps(self):
        return ProcessState.from_exheader(make_exheader_blob())

    def _kernel(self, **kw):
        k = Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                      thread_context='kernel-tls', thread_queries='current-id', **kw)
        k.allocate_main_thread([])
        return k

    def _answer(self, k: Kernel3DS, handle: int | None) -> dict:
        r = k.dispatch(SVC_GET_THREAD_ID, 0x12d6b8, 3, {'thread': handle})
        assert r is not None
        return r

    def test_current_pseudo_handle_returns_the_allocated_id(self):
        k = self._kernel(srv_protocol='register-client')
        r = self._answer(k, CUR_THREAD_HANDLE)
        self.assertEqual(r['service'], 'GetThreadId')
        self.assertEqual(r['result'], 0)
        self.assertEqual(r['thread_id'], THREAD_ID_START)
        self.assertEqual(r['thread_handle'], CUR_THREAD_HANDLE)
        self.assertIs(r['thread_state'], k.thread_state)
        self.assertEqual(k.thread_id_queries, 1)

    def test_repeated_queries_do_not_advance_the_counter(self):
        k = self._kernel()
        ids = [self._answer(k, CUR_THREAD_HANDLE)['thread_id'] for _ in range(4)]
        self.assertEqual(ids, [THREAD_ID_START] * 4)
        self.assertEqual(k.thread_id_queries, 4)
        assert k.thread_id_allocator is not None
        self.assertEqual(k.thread_id_allocator.issued, [THREAD_ID_START])

    def test_pid_and_tls_base_are_never_the_answer(self):
        k = self._kernel(srv_protocol='register-client')
        assert k.process_identity is not None and k.thread_state is not None
        self.assertNotEqual(SRV_HOST_PID_START, THREAD_ID_START)
        r = self._answer(k, CUR_THREAD_HANDLE)
        self.assertNotEqual(r['thread_id'], k.process_identity.pid)
        self.assertNotEqual(r['thread_id'], k.thread_state.slot_base)
        self.assertNotEqual(r['thread_id'], CUR_THREAD_HANDLE)
        self.assertNotEqual(r['thread_id'], CUR_PROCESS_HANDLE)

    def test_pseudo_process_handle_fails_closed(self):
        k = self._kernel()
        r = self._answer(k, CUR_PROCESS_HANDLE)
        self.assertNotIn('thread_id', r)
        self.assertEqual(r['failclosed']['reason'], 'process_pseudo_handle')
        self.assertEqual(r['failclosed']['thread_handle'], CUR_PROCESS_HANDLE)
        self.assertIn('pseudo-PROCESS', r['failclosed']['detail'])
        self.assertEqual(k.thread_id_queries, 0)

    def test_wrong_kinds_fail_closed(self):
        k = self._kernel(srv_protocol='register-client')
        arb = create(k, 0x12b114, 1)
        r = self._answer(k, arb['handle'])
        self.assertEqual(r['failclosed']['reason'], 'wrong_handle_kind')
        self.assertEqual(r['failclosed']['object_type'], 'AddressArbiter')
        conn = k.dispatch(SVC_CONNECT_TO_PORT, 0x12df00, 2, {'port_name': SRV_PORT_NAME})
        assert conn is not None and conn['result'] == 0
        r = self._answer(k, conn['handle'])
        self.assertEqual(r['failclosed']['reason'], 'wrong_handle_kind')
        self.assertEqual(r['failclosed']['object_type'], 'ClientSession')
        # The refused objects are still open and untouched.
        self.assertIsNotNone(table(k).lookup(arb['handle']))
        self.assertIsNotNone(table(k).lookup(conn['handle']))
        self.assertEqual(k.thread_id_queries, 0)

    def test_unknown_and_closed_handles_fail_closed(self):
        k = self._kernel()
        r = self._answer(k, 0x1234)
        self.assertEqual(r['failclosed']['reason'], 'unknown_thread_handle')
        arb = create(k, 0x12b114, 1)
        table(k).close(arb['handle'])
        r = self._answer(k, arb['handle'])
        self.assertEqual(r['failclosed']['reason'], 'unknown_thread_handle')
        self.assertEqual(k.thread_id_queries, 0)

    def test_missing_r1_fails_closed(self):
        k = self._kernel()
        r = self._answer(k, None)
        self.assertEqual(r['failclosed']['reason'], 'missing_input')
        r = k.dispatch(SVC_GET_THREAD_ID, 0x12d6b8, 3, None)
        assert r is not None
        self.assertEqual(r['failclosed']['reason'], 'missing_input')
        self.assertEqual(k.thread_id_queries, 0)

    def test_no_thread_state_fails_closed(self):
        k = Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                      thread_context='kernel-tls', thread_queries='current-id')
        r = self._answer(k, CUR_THREAD_HANDLE)
        self.assertEqual(r['failclosed']['reason'], 'no_thread_context')
        self.assertNotIn('thread_id', r)
        self.assertEqual(k.thread_id_queries, 0)

    def test_feature_gate_keeps_svc37_unhandled(self):
        # Same mode/context WITHOUT the policy: the service stays a fail-closed
        # boundary, so every earlier profile keeps its accepted stop.
        k = Kernel3DS('minimal-srv-connect', process_state=self._ps(),
                      thread_context='kernel-tls')
        k.allocate_main_thread([])
        self.assertIsNone(k.dispatch(SVC_GET_THREAD_ID, 0x12d6b8, 3,
                                     {'thread': CUR_THREAD_HANDLE}))
        self.assertEqual(k.thread_id_queries, 0)
        # And no other SVC number is answered by the policy.
        on = self._kernel()
        self.assertIsNone(on.dispatch(SVC_WAIT_FOR_ADDRESS_ARBITER, 0x1, 1, None))
        self.assertIsNone(on.dispatch(0x99, 0x1, 1, None))


class SystemProfileStateTests(unittest.TestCase):
    """The explicit old3ds-exheader profile's config-page state in the kernel
    and the guest VMA model (no Unicorn: the engine cross-check is covered by
    the runner tests)."""

    def _state(self) -> system_3ds.SystemMemoryState:
        b = bytearray(0x400)
        b[system_3ds.LOCAL_CAPS_OFFSET + 0x0E] = 0x34  # system_mode 3
        return system_3ds.select_profile(bytes(b), 'old3ds-exheader')

    def test_config_page_region_state_is_shared_and_read(self):
        # vm_manager.h:39-52 MemoryState::Shared = 6; memory.cpp:168-172
        # maps CONFIG with Shared and reprots it Read-only.
        self.assertEqual(kernel_3ds.MEMSTATE_SHARED, 6)
        state, source = kernel_3ds.REGION_MEMORY_STATE['config_page']
        self.assertEqual(state, 6)
        self.assertIn('memory.cpp:168-172', source)
        self.assertIn('MemoryState::Shared', source)
        mm = kernel_3ds.GuestMemoryMap()
        mm.register(system_3ds.CONFIG_MEMORY_VADDR,
                   system_3ds.CONFIG_MEMORY_SIZE, kernel_3ds.VMA_PERM_READ,
                   state, 'config_page: host Unicorn mapping', state_source=source)
        mm.finalize()
        r = mm.resolve(system_3ds.CONFIG_MEMORY_VADDR + 0x40)
        self.assertTrue(r['ok'])
        self.assertEqual(r['base'], system_3ds.CONFIG_MEMORY_VADDR)
        self.assertEqual(r['state'], 6)
        self.assertEqual(r['state_name'], 'Shared')
        self.assertEqual(r['perm'], 1)  # Read only: a guest write is a fault

    def test_config_page_registration_rejects_overlap_and_bad_geometry(self):
        mm = kernel_3ds.GuestMemoryMap()
        mm.register(system_3ds.TLS_AREA_VADDR, kernel_3ds.TLS_PAGE_SIZE,
                   3, kernel_3ds.MEMSTATE_LOCKED, 'tls_page')
        state, _ = kernel_3ds.REGION_MEMORY_STATE['config_page']
        with self.assertRaises(kernel_3ds.MemoryMapError):
            mm.register(system_3ds.TLS_AREA_VADDR,
                       system_3ds.CONFIG_MEMORY_SIZE, 1, state, 'config_page')
        mm2 = kernel_3ds.GuestMemoryMap()
        with self.assertRaises(kernel_3ds.MemoryMapError):
            mm2.register(system_3ds.CONFIG_MEMORY_VADDR + 4,
                        system_3ds.CONFIG_MEMORY_SIZE, 1, state, 'config_page')

    def test_system_state_requires_a_memory_query_mode(self):
        state = self._state()
        with self.assertRaises(ValueError):
            Kernel3DS('minimal-arbiter', system_state=state)
        with self.assertRaises(ValueError):
            Kernel3DS('none', system_state=state)
        k = Kernel3DS('minimal-memory-query', system_state=state)
        self.assertIs(k.system_memory_state, state)
        # The accepted baseline: no profile, no config page, unchanged kernel
        # (minimal-memory-query is the weakest mode that carries the VMA model;
        # the process-info modes additionally require a real ProcessState).
        k2 = Kernel3DS('minimal-memory-query')
        self.assertIsNone(k2.system_memory_state)

    def test_profiled_kernel_keeps_the_accepted_services(self):
        # The profile must not change what the kernel already answers: the
        # existing modes' service sets stay intact when a system state rides
        # along with them.
        state = self._state()
        k = Kernel3DS('minimal-memory-query', system_state=state)
        self.assertIs(k.system_memory_state, state)
        r = k.dispatch(SVC_CREATE_ADDRESS_ARBITER, 0x1000, 1, None)
        assert r is not None
        self.assertEqual(r['handle'], 1)


if __name__ == '__main__':
    unittest.main(verbosity=2)
