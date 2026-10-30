"""Tests for the --memory-control application-commit feature.

Three layers, in increasing integration:

  1. The pure memory_3ds model (descriptor parse, op decode, COMMIT
     pre-flight, VMA-model rebuild) -- no engine, no kernel.
  2. The kernel dispatch (pure plan / fail-closed refusal) against a seeded
     Application ledger and an attached VMA model -- still no engine.
  3. The full runner transaction on a SYNTHETIC triple that carries the REAL
     kernel-capability block (the MISC word 0xFF000101 at index 9 naming the
     APPLICATION region): the verbatim original ControlMemory wrapper at the
     guest's own svc, a real engine mapping with kernel-semantics zero fill,
     the VMA-model rebuild, the ledger charge, the original guest store
     through the caller's out pointer and the caller's heap-size cache store
     -- observed by the engine's mem hook, never written by the host.

The synthetic commit uses size 0x20000, a DELIBERATELY different value from
the real image's 0x818000, so the general parameter path (not a hardcoded
sample) is what gets exercised. The ledger is seeded from the run's own
actual mappings (the runner does it); no production number is hardcoded.
"""
import struct
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import code_boot
import cro
import kernel_3ds
import memory_3ds
import resource_3ds
import system_3ds
from code_boot import build_layout, parse_exheader
from test_code_boot import (
    ARM,
    REAL_EXHEADER_KERNEL_CAPS,
    SELF_LOOP,
    make_crs,
    make_exheader,
    synth_code,
)

HEAP_BASE = 0x08000000
HEAP_END = 0x10000000
PAGE = 0x1000
COMMIT_SIZE = 0x20000          # a non-sample size: the general path
APPCAP = 0x05000000            # the old 3DS APPLICATION row the fixture declares


def _system_state(exh: bytes) -> system_3ds.SystemMemoryState:
    """The old3ds-exheader profile of a fixture exheader declaring mode 3
    (Dev2): flags0 bits [4:7] at 0x20E, the APPMEMALLOC row of which is
    0x05000000 -- the capacity this fixture's backing is built from, the
    same live source the production CLI uses."""
    b = bytearray(exh)
    b[0x20E] = 0x30            # system_mode 3, n3ds flags zero
    return system_3ds.select_profile(bytes(b), 'old3ds-exheader')


# ---------------------------------------------------------------------------
# 1. the pure model
# ---------------------------------------------------------------------------
class MiscDescriptorParseTests(unittest.TestCase):
    def _caps(self, misc_word=None, index=9) -> tuple[int, ...]:
        caps: list[int] = list(REAL_EXHEADER_KERNEL_CAPS)
        if misc_word is None:
            caps[index] = 0xFFFFFFFF
        else:
            caps[index] = misc_word
        return tuple(caps)

    def _blob(self, caps) -> bytes:
        return make_exheader(kernel_caps=caps)

    def test_real_word_names_application(self):
        d = memory_3ds.parse_memory_region_descriptor(
            self._blob(REAL_EXHEADER_KERNEL_CAPS))
        self.assertEqual(d['raw_word'], 0xFF000101)
        self.assertEqual(d['descriptor_index'], 9)
        self.assertEqual(d['descriptor_offset'], 0x394)
        self.assertEqual(d['memory_region'], 1)
        self.assertEqual(d['memory_region_name'], 'APPLICATION')

    def test_missing_descriptor_fails_closed(self):
        with self.assertRaises(memory_3ds.MemoryControlError):
            memory_3ds.parse_memory_region_descriptor(self._blob(self._caps(None)))

    def test_two_descriptors_conflict(self):
        caps: list[int] = list(REAL_EXHEADER_KERNEL_CAPS)
        caps[5] = 0xFF000102      # a second MISC word, a different region
        with self.assertRaises(memory_3ds.MemoryControlError):
            memory_3ds.parse_memory_region_descriptor(self._blob(tuple(caps)))

    def test_unnamed_region_value_fails_closed(self):
        caps: list[int] = list(REAL_EXHEADER_KERNEL_CAPS)
        caps[9] = 0xFF000000      # flags 0x0000 -> region 0: not a region
        with self.assertRaises(memory_3ds.MemoryControlError):
            memory_3ds.parse_memory_region_descriptor(self._blob(tuple(caps)))

    def test_process_parser_uses_the_same_failclosed_descriptor_rules(self):
        for caps in (self._caps(None), self._caps(0xFF000000),
                     (*REAL_EXHEADER_KERNEL_CAPS[:5], 0xFF000201,
                      *REAL_EXHEADER_KERNEL_CAPS[6:])):
            with self.subTest(caps=caps), self.assertRaises(kernel_3ds.ProcessStateError):
                kernel_3ds.ProcessState.from_exheader(self._blob(caps))

    def test_short_blob_fails_closed(self):
        with self.assertRaises(memory_3ds.MemoryControlError):
            memory_3ds.parse_memory_region_descriptor(b'\x00' * 0x3FF)


class DescribeOpTests(unittest.TestCase):
    def test_plain_commit(self):
        d = memory_3ds.describe_op(3)
        self.assertEqual(d['operation'], 3)
        self.assertEqual(d['operation_name'], 'COMMIT')
        self.assertFalse(d['linear'])
        self.assertEqual(d['region_bits'], 0)

    def test_linear_bit_is_seen(self):
        d = memory_3ds.describe_op(3 | 0x10000)
        self.assertTrue(d['linear'])

    def test_region_bits_are_seen(self):
        d = memory_3ds.describe_op(3 | 0x100)
        self.assertEqual(d['region_name'], 'APPLICATION')

    def test_free_is_a_known_other_operation(self):
        d = memory_3ds.describe_op(1)
        self.assertEqual(d['operation_name'], 'FREE')

    def test_unknown_operation(self):
        self.assertIn('unknown', memory_3ds.describe_op(0)['operation_name'])


class PlanCommitTests(unittest.TestCase):
    def _plan(self, op=3, addr0=HEAP_BASE, addr1=0, size=COMMIT_SIZE,
              perms=3) -> dict:
        return memory_3ds.plan_commit(op, addr0, addr1, size, perms)

    def test_valid_commit_is_ok(self):
        p = self._plan()
        self.assertTrue(p['ok'])
        self.assertEqual(p['target'], HEAP_BASE)
        self.assertEqual(p['end'], HEAP_BASE + COMMIT_SIZE)
        self.assertEqual(p['state'], 5)              # Private
        self.assertEqual(p['state_name'], 'Private')
        self.assertEqual(p['perms'], 3)

    def test_another_size_shape_is_also_ok(self):
        p = self._plan(size=0x1000)
        self.assertTrue(p['ok'])
        p = self._plan(addr0=0x0F000000, size=0x4000)   # near the top
        self.assertTrue(p['ok'])
        self.assertEqual(p['end'], 0x0F004000)

    def test_free_is_refused(self):
        p = self._plan(op=1)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'unsupported_operation')

    def test_reserve_is_refused(self):
        p = self._plan(op=2)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'unsupported_operation')

    def test_linear_commit_is_refused(self):
        p = self._plan(op=3 | 0x10000)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'linear_operation')

    def test_region_bit_is_refused(self):
        p = self._plan(op=3 | 0x100)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'region_bits_set')

    def test_nonzero_addr1_is_refused(self):
        p = self._plan(addr1=0x1000)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'nonzero_addr1')

    def test_non_rw_perms_are_refused(self):
        for perms in (0, 1, 2, 4, 5, 6, 7):
            p = self._plan(perms=perms)
            self.assertFalse(p['ok'], perms)
            self.assertEqual(p['reason'], 'unsupported_permissions')

    def test_zero_size_is_refused(self):
        p = self._plan(size=0)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'zero_size')

    def test_unaligned_size_is_refused(self):
        p = self._plan(size=0x1234)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'unaligned_size')

    def test_unaligned_address_is_refused(self):
        p = self._plan(addr0=0x08000008)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'unaligned_address')

    def test_below_the_heap_is_refused(self):
        p = self._plan(addr0=0x07000000, size=0x1000)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'out_of_heap_range')

    def test_past_the_heap_end_is_refused(self):
        p = self._plan(addr0=0x0FFF0000, size=0x20000)
        self.assertFalse(p['ok'])
        self.assertEqual(p['reason'], 'out_of_heap_range')

    def test_arm32_wraparound_is_refused(self):
        # [0x0FFFF000, 0x0FFFF000+0x2000) wraps the 32-bit space; for the
        # APPLICATION heap the range check fires first (the wrap already
        # left the heap), so the refusal reason is the boundary one. Both
        # guards are fail-closed; the wrap guard is defense in depth for a
        # region whose end could exceed the heap end without wrapping.
        p = self._plan(addr0=0x0FFFF000, size=0x2000)
        self.assertFalse(p['ok'])
        self.assertIn(p['reason'], ('out_of_heap_range', 'arm32_overflow'))


class RebuildMapWithHeapTests(unittest.TestCase):
    def _base(self):
        mm = kernel_3ds.GuestMemoryMap()
        mm.register(0x100000, 0x1000, 5, kernel_3ds.MEMSTATE_CODE, 'text')
        mm.register(0x102000, 0x1000, 3, kernel_3ds.MEMSTATE_PRIVATE, 'data')
        mm.register(0x0FF00000, 0x10000, 3, kernel_3ds.MEMSTATE_PRIVATE, 'stack')
        mm.finalize()
        return mm

    def test_rebuild_adds_only_the_new_region(self):
        old = self._base()
        new = memory_3ds.rebuild_map_with_heap(
            old, HEAP_BASE, COMMIT_SIZE, 3, 5, 'heap', 'test')
        self.assertTrue(new.finalized)
        old_mapped = {v['base'] for v in old.vmas if v['state'] != 0}
        new_mapped = {v['base'] for v in new.vmas if v['state'] != 0}
        self.assertEqual(old_mapped, {0x100000, 0x102000, 0x0FF00000})
        self.assertEqual(new_mapped, old_mapped | {HEAP_BASE})
        # The new VMA is Private/RW with exactly the requested range.
        nv = next(v for v in new.vmas if v['base'] == HEAP_BASE)
        self.assertEqual(nv['size'], COMMIT_SIZE)
        self.assertEqual(nv['perm'], 3)
        self.assertEqual(nv['state'], 5)
        # The free gap above the old image shrank by exactly the commit.
        old_free = sum(v['size'] for v in old.vmas if v['state'] == 0)
        new_free = sum(v['size'] for v in new.vmas if v['state'] == 0)
        self.assertEqual(old_free - new_free, COMMIT_SIZE)
        # The pre-existing MAPPED regions are byte-identical; the free-gap
        # tiling shrank by exactly the commit.
        for v in old.vmas:
            if v['state'] == 0:
                continue
            match = next(x for x in new.vmas if x['base'] == v['base'])
            self.assertEqual(v['size'], match['size'])
            self.assertEqual(v['perm'], match['perm'])
            self.assertEqual(v['state'], match['state'])


# ---------------------------------------------------------------------------
# 2. the kernel dispatch (pure plan / refusal, no engine)
# ---------------------------------------------------------------------------
def _process_state(caps=None) -> kernel_3ds.ProcessState:
    return kernel_3ds.ProcessState.from_exheader(
        make_exheader(kernel_caps=caps or REAL_EXHEADER_KERNEL_CAPS))


def _exh_with_mode3(caps=None) -> bytes:
    b = bytearray(make_exheader(kernel_caps=caps or REAL_EXHEADER_KERNEL_CAPS))
    b[0x20E] = 0x30
    return bytes(b)


def _model_with_stack() -> kernel_3ds.GuestMemoryMap:
    """The synthetic fixture's finished model: image + the canonical stack at
    the top of the APPLICATION heap (HEAP_VADDR_END - 0x10000)."""
    mm = kernel_3ds.GuestMemoryMap()
    mm.register(0x100000, 0x1000, 5, kernel_3ds.MEMSTATE_CODE, 'text')
    mm.register(0x101000, 0x1000, 1, kernel_3ds.MEMSTATE_CODE, 'rodata')
    mm.register(0x102000, 0x1000, 3, kernel_3ds.MEMSTATE_PRIVATE, 'data')
    mm.register(0x103000, 0x1000, 3, kernel_3ds.MEMSTATE_PRIVATE, 'bss')
    mm.register(0x0FF00000, 0x10000, 3, kernel_3ds.MEMSTATE_PRIVATE, 'stack')
    mm.finalize()
    return mm


def _backing(capacity=APPCAP, committed=0x14000) -> resource_3ds.ResourceLimit:
    backing = resource_3ds.ResourceLimit(0, capacity, capacity_source='fixture')
    charges = [
        {'name': 'text', 'base': 0x100000, 'size': 0x1000, 'charged': True,
         'perm': 5},
        {'name': 'rodata', 'base': 0x101000, 'size': 0x1000, 'charged': True,
         'perm': 1},
        {'name': 'data', 'base': 0x102000, 'size': 0x1000, 'charged': True,
         'perm': 3},
        {'name': 'bss', 'base': 0x103000, 'size': 0x1000, 'charged': True,
         'perm': 3},
        {'name': 'stack', 'base': 0x0FF00000, 'size': 0x10000,
         'charged': True, 'perm': 3},
    ]
    assert backing.seed(charges) == committed, (backing.commit_value(),
                                                committed)
    return backing


def _kernel(backing, ps=None, system_state=None) -> kernel_3ds.Kernel3DS:
    if system_state is None:
        system_state = _system_state(make_exheader(
            kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    k = kernel_3ds.Kernel3DS(
        'minimal-srv-connect', process_state=ps or _process_state(),
        resource_limits='application-commit', resource_limit_state=backing,
        memory_control='application-commit', system_state=system_state)
    k.attach_memory_map(_model_with_stack())
    return k


class ControlMemoryDispatchTests(unittest.TestCase):
    def _dispatch(self, k, op=3, addr0=HEAP_BASE, addr1=0, size=COMMIT_SIZE,
                  perms=3, inputs=True) -> dict:
        svc = (None if not inputs else
               {'op': op, 'addr0': addr0, 'addr1': addr1, 'size': size,
                'perms': perms})
        r = k.dispatch(kernel_3ds.SVC_CONTROL_MEMORY, 0x127F54, 7, svc)
        assert r is not None, 'the memory-control policy must answer svc 1'
        return r

    def _refusal(self, k, **kw) -> dict:
        """The dispatch fail-closed envelope of a refused request."""
        r = self._dispatch(k, **kw)
        assert 'failclosed' in r, f'expected a refusal, got {r.get("ok")}'
        return r['failclosed']

    def test_valid_commit_returns_the_full_plan(self):
        backing = _backing()
        k = _kernel(backing)
        r = self._dispatch(k)
        self.assertTrue(r['ok'])
        self.assertEqual(r['service'], 'ControlMemory')
        self.assertEqual(r['result'], 0)
        self.assertEqual(r['target'], HEAP_BASE)
        self.assertEqual(r['size'], COMMIT_SIZE)
        self.assertEqual(r['perms'], 3)
        self.assertEqual(r['commit_before'], 0x14000)
        self.assertEqual(r['commit_after'], 0x14000 + COMMIT_SIZE)
        self.assertEqual(r['capacity'], APPCAP)
        self.assertEqual(r['headroom_after'], APPCAP - 0x14000 - COMMIT_SIZE)
        self.assertEqual(r['region_descriptor']['memory_region'], 1)
        # The plan is a plan: nothing was charged or mapped by the dispatch.
        self.assertEqual(backing.commit_value(), 0x14000)
        self.assertEqual(len(backing.ledger.entries), 5)

    def test_another_legal_size_plans_the_same_way(self):
        k = _kernel(_backing())
        r = self._dispatch(k, size=0x30000)
        self.assertTrue(r['ok'])
        self.assertEqual(r['commit_after'], 0x14000 + 0x30000)

    def test_missing_inputs_fail_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, inputs=False)
        self.assertEqual(fc['reason'], 'missing_input')

    def test_free_operation_fails_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, op=1)
        self.assertEqual(fc['reason'], 'unsupported_operation')

    def test_linear_commit_fails_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, op=3 | 0x10000)
        self.assertEqual(fc['reason'], 'linear_operation')

    def test_region_bits_fail_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, op=3 | 0x200)
        self.assertEqual(fc['reason'], 'region_bits_set')

    def test_nonzero_addr1_fails_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, addr1=0x1000)
        self.assertEqual(fc['reason'], 'nonzero_addr1')

    def test_non_rw_permissions_fail_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, perms=5)
        self.assertEqual(fc['reason'], 'unsupported_permissions')

    def test_unaligned_size_fails_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, size=0x1234)
        self.assertEqual(fc['reason'], 'unaligned_size')

    def test_unaligned_address_fails_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, addr0=HEAP_BASE + 0x18)
        self.assertEqual(fc['reason'], 'unaligned_address')

    def test_outside_the_heap_fails_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, addr0=0x07000000, size=0x1000)
        self.assertEqual(fc['reason'], 'out_of_heap_range')
        fc = self._refusal(k, addr0=0x0FFF0000, size=0x20000)
        self.assertEqual(fc['reason'], 'out_of_heap_range')

    def test_arm32_overflow_fails_closed(self):
        k = _kernel(_backing())
        fc = self._refusal(k, addr0=0x0FFFF000, size=0x2000)
        self.assertIn(fc['reason'], ('out_of_heap_range', 'arm32_overflow'))

    def test_stack_overlap_fails_closed(self):
        # The canonical stack occupies [0x0FF00000, 0x10000000): a commit
        # there hits an existing mapping, not a free extent.
        k = _kernel(_backing())
        fc = self._refusal(k, addr0=0x0FF00000, size=0x10000)
        self.assertEqual(fc['reason'], 'existing_mapping_overlap')
        self.assertEqual(fc['vma']['state'], 5)

    def test_free_extent_too_short_fails_closed(self):
        # [0x0FEF0000, 0x0FF20000) stays inside the heap but the containing
        # free extent ends where the canonical stack begins (0x0FF00000):
        # 0x10000 of free space, less than the 0x30000 request.
        k = _kernel(_backing())
        fc = self._refusal(k, addr0=0x0FEF0000, size=0x30000)
        self.assertEqual(fc['reason'], 'free_extent_insufficient')

    def test_budget_overflow_fails_closed_without_charging(self):
        # Capacity 0x15000 with 0x14000 already committed: a 0x20000 commit
        # would exceed it even though the address space has room.
        backing = _backing(capacity=0x15000)
        k = _kernel(backing)
        fc = self._refusal(k)
        self.assertEqual(fc['reason'], 'budget_exceeded')
        self.assertEqual(backing.commit_value(), 0x14000)
        self.assertEqual(len(backing.ledger.entries), 5)

    def test_unseeded_backing_fails_closed(self):
        backing = resource_3ds.ResourceLimit(0, APPCAP, capacity_source='x')
        k = _kernel(backing)
        fc = self._refusal(k)
        self.assertEqual(fc['reason'], 'unseeded_backing')

    def test_no_backing_fails_closed(self):
        with self.assertRaises(ValueError):
            # The kernel rejects the policy pairing at construction time;
            # reaching the dispatch without a backing is a constructor bug.
            kernel_3ds.Kernel3DS(
                'minimal-srv-connect', process_state=_process_state(),
                resource_limits='none', resource_limit_state=None,
                memory_control='application-commit',
                system_state=_system_state(make_exheader(
                    kernel_caps=REAL_EXHEADER_KERNEL_CAPS)))

    def test_non_application_region_fails_closed(self):
        caps: list[int] = list(REAL_EXHEADER_KERNEL_CAPS)
        caps[9] = 0xFF000200      # MISC word naming SYSTEM (region 2)
        backing = _backing()
        with self.assertRaisesRegex(ValueError, 'APPLICATION memory region'):
            _kernel(backing, ps=_process_state(tuple(caps)))
        self.assertEqual(backing.commit_value(), 0x14000)
        self.assertEqual(len(backing.ledger.entries), 5)

    def test_refusals_never_touch_the_ledger_or_the_map(self):
        backing = _backing()
        k = _kernel(backing)
        mm = k.memory_map
        assert mm is not None
        model_before = [(v['base'], v['size'], v['perm']) for v in mm.vmas]
        self._dispatch(k, op=1)
        self._dispatch(k, op=3 | 0x10000)
        self._dispatch(k, addr1=0x1000)
        self._dispatch(k, perms=1)
        self._dispatch(k, size=0x1234)
        self._dispatch(k, addr0=HEAP_BASE + 8)
        self._dispatch(k, addr0=0x07000000, size=0x1000)
        self.assertEqual(backing.commit_value(), 0x14000)
        self.assertEqual(len(backing.ledger.entries), 5)
        self.assertEqual(model_before,
                         [(v['base'], v['size'], v['perm']) for v in mm.vmas])


class LedgerChargeTests(unittest.TestCase):
    def test_charge_extends_the_seeded_ledger(self):
        backing = _backing()
        total = backing.charge('heap_commit', HEAP_BASE, COMMIT_SIZE, 3,
                               source='test')
        self.assertEqual(total, 0x14000 + COMMIT_SIZE)
        self.assertEqual(backing.commit_value(), total)
        entry = backing.ledger.entries[-1]
        self.assertEqual(entry['name'], 'heap_commit')
        self.assertEqual(entry['base'], HEAP_BASE)
        self.assertEqual(entry['size'], COMMIT_SIZE)
        self.assertTrue(entry['charged'])

    def test_duplicate_charge_is_refused(self):
        backing = _backing()
        backing.charge('first', HEAP_BASE, COMMIT_SIZE, 3, source='t')
        with self.assertRaises(resource_3ds.ResourceLimitError):
            backing.charge('second', HEAP_BASE, COMMIT_SIZE, 3, source='t')

    def test_overlapping_charge_is_refused(self):
        backing = _backing()
        with self.assertRaises(resource_3ds.ResourceLimitError):
            backing.charge('overlap', 0x102800, 0x2000, 3, source='t')

    def test_over_capacity_charge_is_refused(self):
        backing = _backing(capacity=0x15000)
        with self.assertRaises(resource_3ds.ResourceLimitError):
            backing.charge('overflow', HEAP_BASE, COMMIT_SIZE, 3, source='t')
        self.assertEqual(backing.commit_value(), 0x14000)

    def test_unseeded_charge_is_refused(self):
        backing = resource_3ds.ResourceLimit(0, APPCAP, capacity_source='x')
        with self.assertRaises(resource_3ds.ResourceLimitError):
            backing.charge('heap_commit', HEAP_BASE, 0x1000, 3, source='t')

    def test_query_snapshot_is_frozen_by_a_later_charge(self):
        """A GetResourceLimit record snapshots the ledger at query time; a
        later commit charge must not rewrite that snapshot entry (the task's
        as_record shallow-reference regression)."""
        backing = _backing()
        snapshot = backing.as_record()
        self.assertEqual(snapshot['current_values']['Commit'], 0x14000)
        self.assertEqual(snapshot['ledger']['commit_value'], 0x14000)
        snapshot_entries = [dict(e) for e in snapshot['ledger']['entries']]
        backing.charge('heap_commit', HEAP_BASE, COMMIT_SIZE, 3, source='t')
        self.assertEqual(snapshot['current_values']['Commit'], 0x14000)
        self.assertEqual(snapshot['ledger']['commit_value'], 0x14000)
        self.assertEqual(snapshot['ledger']['entries'], snapshot_entries)
        # ...while the LIVE record moved on.
        live = backing.as_record()
        self.assertEqual(live['current_values']['Commit'], 0x14000 + COMMIT_SIZE)
        self.assertEqual(len(live['ledger']['entries']), 6)


# ---------------------------------------------------------------------------
# 3. the full runner transaction on a synthetic triple
# ---------------------------------------------------------------------------
# The verbatim original ControlMemory wrapper at 0x127F48 of the real
# image (the guest executes it; the host only observes its stores).
ORIGINAL_WRAPPER = bytes.fromhex(
    '11002de9' '08009de5' '0c409de5' '010000ef'
    '00209de5' '001082e5' '04d08de2' '04409de4' '1eff2fe1')
WRAPPER_PC = 0x100050
OUTPTR = 0x102010            # the caller's out-handle slot (data segment)
CACHE_PTR = 0x102020         # the caller's cache structure; [r5,#8]=0x102028
CACHE_STORE_PC = 0x100024
NEXT_SVC_PC = 0x100028


class MemoryControlRunnerTests(unittest.TestCase):
    """The opt-in commit runs end-to-end on the synthetic image: a real
    engine mapping, kernel-semantics zero fill, the VMA rebuild, the ledger
    charge, R0/R1 written, and the ORIGINAL guest stores observed."""

    def _payload(self) -> bytes:
        # The wrapper's own `ldr r0,[sp,#8]` / `ldr r4,[sp,#0xc]` read the
        # words ABOVE its push {r0,r4} frame -- that is, the caller's own
        # frame slots [caller_sp] and [caller_sp+4] (the real run's kernel
        # input was R0=3, read from exactly that first slot). The caller
        # arranges those two slots with a single push {r4, r5}: the engine
        # stores the lower-numbered register (r4 = the op) at [sp] and the
        # higher one (r5 = permissions) at [sp+4]. R2 is zero at the svc
        # (the kernel reads R2 as addr1); the wrapper reloads R2 from [sp]
        # AFTER the svc for its `str r1,[r2]`. The cache pointer lives in
        # r5, loaded after pushing the operation/permissions words.
        # 0x100000 ldr r0,[pc,#0x28]   -> OUTPTR
        # 0x100004 ldr r1,[pc,#0x28]   -> HEAP_BASE
        # 0x100008 mov r2,#0           (addr1: zero, as the kernel requires)
        # 0x10000c ldr r3,[pc,#0x24]   -> COMMIT_SIZE
        # 0x100010 mov r4,#3           (the op word -> [caller_sp])
        # 0x100014 mov r5,#3           (permissions -> [caller_sp+4])
        # 0x100018 push {r4, r5}
        # 0x10001c ldr r5,[pc,#0x18]   -> CACHE_PTR
        # 0x100020 bl 0x100050         (the verbatim original wrapper)
        # 0x100024 str r3,[r5,#8]      (the caller's heap-size cache store)
        # 0x100028 svc #0x7f          (the next boundary: unhandled)
        # 0x10002c b .
        bl_off = (WRAPPER_PC - (0x100000 + 0x20 + 8)) // 4  # -> 0xEB000007
        caller = (ARM(0xE59F0028) + ARM(0xE59F1028) + ARM(0xE3A02000)
                  + ARM(0xE59F3024) + ARM(0xE3A04003) + ARM(0xE3A05003)
                  + ARM(0xE92D0030) + ARM(0xE59F5018)
                  + ARM(0xEB000000 + bl_off) + ARM(0xE5853008)
                  + ARM(0xEF00007F) + ARM(SELF_LOOP))
        # The literal pool sits right after the caller (0x30..0x3F): the ldr
        # offsets above are [pc,#0x28]/[pc,#0x28]/[pc,#0x24]/[pc,#0x18],
        # which with the ARM PC+8 rule read exactly 0x100030..0x10003c.
        # The wrapper follows the pool at 0x50, so the pool never overlaps
        # executed code.
        lits = struct.pack('<4I', OUTPTR, HEAP_BASE, COMMIT_SIZE, CACHE_PTR)
        buf = bytearray(0x70)
        buf[0:len(caller)] = caller          # caller at 0x100000..0x10002f
        buf[0x30:0x30 + 16] = lits
        buf[WRAPPER_PC - 0x100000:WRAPPER_PC - 0x100000 + len(ORIGINAL_WRAPPER)] = ORIGINAL_WRAPPER
        body = bytearray(0x80)               # the declared 0x80 text bytes
        body[0:len(buf)] = buf
        return bytes(body)

    def _run(self, caps=REAL_EXHEADER_KERNEL_CAPS, max_instructions=200,
             memory_control='application-commit', size=COMMIT_SIZE,
             after_setup=None):
        payload = bytearray(self._payload())
        struct.pack_into('<I', payload, 0x38, size)
        code = synth_code(bytes(payload))
        exh = _exh_with_mode3(caps)
        crs = make_crs([(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                        (0x102000, 0x100 + 0x60, 2)], bss_size=0x60)
        ps = kernel_3ds.ProcessState.from_exheader(exh)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None, ps)
        system_state = _system_state(exh)
        backing = resource_3ds.ResourceLimit(
            0, system_state.sizes[0],
            capacity_source=(
                'the fixture\'s declared APPLICATION row (the real image '
                'declares the old 3DS layout); the live profile row, not a '
                'hardcoded production value'))
        assert backing.capacity == APPCAP
        kernel = kernel_3ds.Kernel3DS(
            'minimal-srv-connect', process_state=ps,
            resource_limits='application-commit', resource_limit_state=backing,
            memory_control=memory_control, system_state=system_state)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64,
                                   kernel, cpu='arm11mpcore')
        original_setup = runner.setup

        def setup():
            original_setup()
            if after_setup is not None:
                after_setup(runner)

        with mock.patch.object(runner, 'setup', side_effect=setup):
            result = runner.run()
        return kernel, runner, result

    def test_commit_runs_and_the_original_guest_stores_are_observed(self):
        kernel, runner, r = self._run()
        self.assertEqual(kernel.memory_control_commits, 1)
        # The run CONTINUED past the commit to the next boundary: SVC 0x7f
        # is not implemented on this profile and stops the run.
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['stop_detail']['pc'], NEXT_SVC_PC)
        mc = r['memory_control']
        self.assertIsNotNone(mc)
        self.assertEqual(mc['commits'][0]['allocated_addr'], HEAP_BASE)
        self.assertEqual(mc['commits'][0]['size'], COMMIT_SIZE)
        self.assertEqual(mc['commits'][0]['perms_r4_at_svc'], 3)
        # Three image pages (BSS shares the data page) plus 0x10000 stack.
        self.assertEqual(mc['commits'][0]['commit_before'], 0x13000)
        self.assertEqual(mc['commits'][0]['commit_after'],
                         0x13000 + COMMIT_SIZE)
        self.assertEqual(mc['commit_value'], 0x13000 + COMMIT_SIZE)
        self.assertEqual(mc['commit_value_hex'],
                         f'0x{0x13000 + COMMIT_SIZE:08x}')
        self.assertEqual(mc['capacity'], APPCAP)
        self.assertTrue(mc['within_capacity'])
        call = mc['commits'][0]
        # R0/R1 are the ONLY registers the HLE wrote.
        self.assertEqual(call['registers_after']['r0'], 0)
        self.assertEqual(call['registers_after']['r1'], HEAP_BASE)
        self.assertEqual(call['registers_before']['r0'], 3)
        self.assertEqual(call['registers_before']['r1'], HEAP_BASE)
        self.assertEqual(call['registers_before']['r3'], COMMIT_SIZE)
        self.assertEqual(call['registers_before']['r4'], 3)
        for name, value in call['registers_before'].items():
            if name not in ('r0', 'r1', 'pc'):
                self.assertEqual(call['registers_after'][name], value)
        self.assertEqual(call['registers_after']['pc'], WRAPPER_PC + 16)
        self.assertEqual(call['outptr_saved_on_stack'], OUTPTR)
        self.assertEqual(call['wrapper_outptr_final'], [HEAP_BASE])
        self.assertEqual(call['cache_final'], [COMMIT_SIZE])
        # The REAL engine mapping exists with RW permissions.
        self.assertEqual(call['engine_map']['range'],
                         f'[{HEAP_BASE:#x},{HEAP_BASE + COMMIT_SIZE:#x})')
        self.assertEqual(call['engine_map']['perm'], 3)
        # The allocation-time zero snapshot was verified.
        self.assertTrue(call['zero_init']['verified_all_zero_at_allocation'])
        # The VMA model now resolves the heap as Private/RW.
        vma = call['vma_after']
        self.assertEqual(vma['state'], 5)
        self.assertEqual(vma['state_name'], 'Private')
        self.assertEqual(vma['perm'], 3)
        self.assertEqual(int(vma['size'], 16), COMMIT_SIZE)
        # The ORIGINAL wrapper stored the allocated address through the
        # caller's out pointer; the engine observed it at the wrapper's own
        # store PC (WRAPPER_PC+20 = 0x100064).
        stores = {s['address']: s for s in call['writer_stores']}
        out = stores[OUTPTR]
        self.assertTrue(out['store_observed'])
        self.assertEqual(out['matching_store']['value'], HEAP_BASE)
        self.assertEqual(out['matching_store']['pc'], WRAPPER_PC + 20)
        # The ORIGINAL caller stored the new size into its cache.
        self.assertTrue(call['cache_watch_registered'])
        cache = stores[CACHE_PTR + 8]
        self.assertTrue(cache['store_observed'])
        self.assertEqual(cache['matching_store']['value'], COMMIT_SIZE)
        self.assertEqual(cache['matching_store']['pc'], CACHE_STORE_PC)
        self.assertTrue(call['all_stores_observed'])
        # The ledger holds the seed charges plus exactly ONE commit entry.
        entries = mc['ledger']['ledger']['entries']
        self.assertEqual(len(entries), 6)
        commit_entry = entries[-1]
        self.assertEqual(commit_entry['name'], 'heap_commit')
        self.assertEqual(commit_entry['base_hex'], f'0x{HEAP_BASE:08x}')
        self.assertEqual(commit_entry['size_hex'], f'0x{COMMIT_SIZE:08x}')
        self.assertTrue(commit_entry['charged'])
        # The engine's own region list carries the new RW mapping.
        regs = runner.uc.mem_regions()
        self.assertIn((HEAP_BASE, HEAP_BASE + COMMIT_SIZE - 1, 3), regs)
        # The guest memory at the outptr holds the allocated address.
        self.assertEqual(struct.unpack('<I',
                                       bytes(runner.uc.mem_read(OUTPTR, 4)))[0],
                         HEAP_BASE)

    def test_other_legal_sizes_really_map_zero_and_charge(self):
        for size in (PAGE, 3 * PAGE):
            with self.subTest(size=size):
                kernel, runner, result = self._run(size=size)
                self.assertEqual(result['stop_category'], 'svc_unhandled')
                self.assertEqual(bytes(runner.uc.mem_read(HEAP_BASE, size)), bytes(size))
                assert kernel.resource_limit_state is not None
                self.assertEqual(kernel.resource_limit_state.commit_value(), 0x13000 + size)
                self.assertTrue(result['memory_map_engine_check']['match'])
                self.assertEqual(result['memory_control']['commit_count'], 1)

    def _assert_transaction_refused(self, kernel, runner, result, reason):
        self.assertEqual(result['stop_category'], 'memory_control_failclosed')
        self.assertEqual(result['stop_detail']['reason'], reason)
        self.assertEqual(result['registers_at_stop']['r0'], 3)
        self.assertEqual(result['pc_at_stop'], WRAPPER_PC + 12)
        self.assertEqual(kernel.resource_limit_state.commit_value(), 0x13000)
        self.assertEqual(len(kernel.resource_limit_state.ledger.entries), 5)
        self.assertEqual(kernel.memory_control_commits, 0)
        self.assertEqual(result['memory_control']['commits'], [])
        self.assertTrue(kernel.memory_map.resolve(HEAP_BASE)['is_free_gap'])
        self.assertFalse(any(b <= HEAP_BASE <= e for b, e, _ in runner.uc.mem_regions()))
        self.assertTrue(result['memory_map_engine_check']['match'])

    def test_engine_map_failure_never_unmaps_or_charges(self):
        unmap = mock.Mock()

        def fail_map(runner):
            runner.uc.mem_map = mock.Mock(side_effect=code_boot.UcError(11))
            unmap.side_effect = runner.uc.mem_unmap
            runner.uc.mem_unmap = unmap

        kernel, runner, result = self._run(after_setup=fail_map)
        self._assert_transaction_refused(kernel, runner, result, 'engine_map_failed')
        unmap.assert_not_called()

    def test_engine_overlap_failure_preserves_preexisting_backend_page(self):
        unmap = mock.Mock()

        def backend_drift(runner):
            # Deliberate engine/model divergence: the pure model still sees
            # a free range, but mem_map must refuse, not unmap another owner.
            runner.uc.mem_map(HEAP_BASE, PAGE, 3)
            runner.uc.mem_write(HEAP_BASE, b'KEEP')
            unmap.side_effect = runner.uc.mem_unmap
            runner.uc.mem_unmap = unmap

        kernel, runner, result = self._run(after_setup=backend_drift)
        self.assertEqual(result['stop_detail']['reason'], 'engine_map_failed')
        self.assertEqual(bytes(runner.uc.mem_read(HEAP_BASE, 4)), b'KEEP')
        unmap.assert_not_called()
        self.assertFalse(result['memory_map_engine_check']['match'])
        assert kernel.resource_limit_state is not None
        self.assertEqual(kernel.resource_limit_state.commit_value(), 0x13000)
        self.assertEqual(kernel.memory_control_commits, 0)

    def test_model_failure_unmaps_the_new_pages_and_restores_model(self):
        with mock.patch.object(memory_3ds, 'rebuild_map_with_heap',
                               side_effect=kernel_3ds.MemoryMapError('injected rebuild failure')):
            kernel, runner, result = self._run()
        self._assert_transaction_refused(kernel, runner, result, 'memory_model_update_failed')

    def test_crosscheck_failure_unmaps_the_new_pages(self):
        rebuild = memory_3ds.rebuild_map_with_heap

        def inconsistent(*args, **kwargs):
            model = rebuild(*args, **kwargs)
            model.regions[-1] = {**model.regions[-1], 'perm': 1}
            return model

        with mock.patch.object(memory_3ds, 'rebuild_map_with_heap', side_effect=inconsistent):
            kernel, runner, result = self._run()
        self._assert_transaction_refused(kernel, runner, result, 'engine_crosscheck_mismatch')

    def test_charge_failure_unmaps_and_restores_model_and_check(self):
        with mock.patch.object(resource_3ds.ResourceLimit, 'charge',
                               side_effect=resource_3ds.ResourceLimitError('injected refusal')):
            kernel, runner, result = self._run()
        self._assert_transaction_refused(kernel, runner, result, 'budget_charge_failed')

    def test_failed_backend_rollback_stops_and_exposes_engine_mismatch(self):
        def refuse_unmap(runner):
            runner.uc.mem_unmap = mock.Mock(side_effect=code_boot.UcError(11))

        with mock.patch.object(resource_3ds.ResourceLimit, 'charge',
                               side_effect=resource_3ds.ResourceLimitError('injected refusal')):
            kernel, runner, result = self._run(after_setup=refuse_unmap)
        self.assertEqual(result['stop_detail']['reason'], 'rollback_unmap_failed')
        self.assertFalse(result['memory_map_engine_check']['match'])
        self.assertEqual(kernel.memory_control_commits, 0)
        assert kernel.resource_limit_state is not None
        self.assertEqual(kernel.resource_limit_state.commit_value(), 0x13000)
        self.assertEqual(result['registers_at_stop']['r0'], 3)
        self.assertEqual(result['pc_at_stop'], WRAPPER_PC + 12)
        self.assertIn((HEAP_BASE, HEAP_BASE + COMMIT_SIZE - 1, 3), runner.uc.mem_regions())

    def test_zero_fill_failure_rolls_back(self):
        def fail_zero(runner):
            write = runner.uc.mem_write

            def checked(addr, data):
                if addr == HEAP_BASE:
                    raise code_boot.UcError(7)
                return write(addr, data)

            runner.uc.mem_write = checked

        kernel, runner, result = self._run(after_setup=fail_zero)
        self._assert_transaction_refused(kernel, runner, result, 'zero_fill_failed')

    def test_zero_verify_failure_rolls_back(self):
        def dirty_readback(runner):
            read = runner.uc.mem_read

            def checked(addr, size):
                if addr == HEAP_BASE:
                    return bytearray(b'X' * size)
                return read(addr, size)

            runner.uc.mem_read = checked

        kernel, runner, result = self._run(after_setup=dirty_readback)
        self._assert_transaction_refused(kernel, runner, result, 'zero_init_verify_failed')

    def test_default_policy_stays_the_plain_svc_stop(self):
        # The SAME image with the policy left at 'none': the very same
        # wrapper svc #1 is the stop (svc_unhandled), no commit record
        # exists at all and the ledger is untouched.
        _kernel, _runner, r = self._run(memory_control='none')
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['stop_detail'].get('svc_immediate'), 1)
        self.assertIsNone(r.get('memory_control'))
        # The wrapper store was never executed: the run stopped ON the svc.
        self.assertEqual(r['resource_limits']['commit_value'], 0x13000)
        self.assertFalse(any(b <= HEAP_BASE <= e for b, e, _ in _runner.uc.mem_regions()))
    def test_refused_commit_stops_without_charging(self):
        # A MAP operation (R0=4) on the same image: the policy is active,
        # the kernel refuses, the run stops fail-closed, no mapping and no
        # charge happened.
        payload = bytearray(self._payload())
        # 0x100010 mov r4,#3 -> mov r4,#4: the stacked op word is MAP(4) at
        # the wrapper's svc, so the refusal is 'unsupported_operation' and
        # nothing commits.
        struct.pack_into('<I', payload, 0x10, 0xE3A04004)
        code = synth_code(bytes(payload))
        exh = _exh_with_mode3(REAL_EXHEADER_KERNEL_CAPS)
        crs = make_crs([(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                        (0x102000, 0x100 + 0x60, 2)], bss_size=0x60)
        ps = kernel_3ds.ProcessState.from_exheader(exh)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None, ps)
        backing = resource_3ds.ResourceLimit(0, APPCAP,
                                             capacity_source='fixture')
        kernel = kernel_3ds.Kernel3DS(
            'minimal-srv-connect', process_state=ps,
            resource_limits='application-commit', resource_limit_state=backing,
            memory_control='application-commit', system_state=_system_state(exh))
        runner = code_boot.Runner(lay, code, 200, 16, 64, kernel,
                                   cpu='arm11mpcore')
        r = runner.run()
        self.assertEqual(r['stop_category'], 'memory_control_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'unsupported_operation')
        self.assertEqual(r['stop_detail']['op_r0'], 4)
        self.assertEqual(r['stop_detail']['svc_immediate'], 1)
        self.assertEqual(r['memory_control']['commits'], [])
        self.assertEqual(r['memory_control']['commit_count'], 0)
        self.assertEqual(backing.commit_value(), 0x13000)
        self.assertEqual(len(backing.ledger.entries), 5)
        self.assertTrue(backing.seeded)
        self.assertFalse(any(b <= HEAP_BASE <= e for b, e, _ in runner.uc.mem_regions()))


if __name__ == '__main__':
    unittest.main()
