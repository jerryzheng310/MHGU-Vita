"""Application guest-physical ownership, not host physical memory or DMA.

Azahar memory.cpp MemoryInit places APPLICATION first at FCRAM offset zero.
HeapAllocate (193-219) consumes high intervals; LinearAllocate (235-250)
uses the lowest single sufficient interval. Process::Run maps text, rodata,
DataSegment (including BSS) then stack (process.cpp:224-248). Both runtime
paths consume that SAME pool. We refuse fragmented ordinary allocations,
rather than claim their physical layout is contiguous.

Bindings refer directly to the already mapped Unicorn VA storage. The optional
physical read view translates into that SAME storage; there is no shadow
FCRAM copy, physical alias mapping, GPU support or host-contiguity claim.
All plans are immutable values; callers publish a new pool only on success.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
from itertools import pairwise

PAGE = 0x1000
FCRAM_PA = 0x20000000  # azahar memory.h FCRAM_PADDR


class PhysicalError(Exception):
    """Unproven ownership/history, insufficient or fragmented physical space."""


@dataclass(frozen=True)
class Binding:
    name: str
    va: int
    size: int
    perm: int


@dataclass(frozen=True)
class Allocation:
    name: str
    offset: int
    size: int
    algorithm: str
    bindings: tuple[Binding, ...]

    def as_record(self) -> dict:
        cursor = self.offset
        bindings = []
        for b in self.bindings:
            bindings.append({'name': b.name, 'va': b.va, 'size': b.size,
                             'perm': b.perm, 'fcram_offset': cursor,
                             'model_pa': FCRAM_PA + cursor,
                             'storage': 'live Unicorn VA mapping; no shadow copy'})
            cursor += b.size
        return {'name': self.name, 'offset': self.offset, 'size': self.size,
                'end': self.offset + self.size, 'model_pa': FCRAM_PA + self.offset,
                'algorithm': self.algorithm, 'bindings': bindings}


@dataclass(frozen=True)
class ApplicationPool:
    capacity: int
    free_blocks: tuple[tuple[int, int], ...]
    allocations: tuple[Allocation, ...] = ()

    @classmethod
    def empty(cls, capacity: int) -> ApplicationPool:
        pool = cls(capacity, ((0, capacity),))
        pool.validate()
        return pool

    @property
    def used(self) -> int:
        return sum(a.size for a in self.allocations)

    def validate(self) -> None:
        if self.capacity <= 0 or self.capacity % PAGE:
            raise PhysicalError('invalid Application pool capacity')
        spans = list(self.free_blocks)
        virtual = []
        for a in self.allocations:
            if a.size != sum(b.size for b in a.bindings):
                raise PhysicalError('physical allocation/binding sizes disagree')
            spans.append((a.offset, a.offset + a.size))
            for b in a.bindings:
                if b.va < 0 or b.va + b.size > 1 << 32 or b.va % PAGE:
                    raise PhysicalError('invalid VA binding')
                if b.size <= 0 or b.size % PAGE or b.perm not in (1, 3, 5):
                    raise PhysicalError('invalid binding size/protection')
                virtual.append((b.va, b.va + b.size))
        cursor = 0
        for lo, hi in sorted(spans):
            if lo != cursor or hi <= lo or lo % PAGE or hi % PAGE:
                raise PhysicalError('pool ownership does not tile its physical region')
            cursor = hi
        if cursor != self.capacity:
            raise PhysicalError('pool ownership leaves unknown physical history')
        ordered = sorted(virtual)
        if any(a[1] > b[0] for a, b in pairwise(ordered)):
            raise PhysicalError('VA storage bindings overlap')
        if tuple(sorted(self.free_blocks)) != self.free_blocks:
            raise PhysicalError('free blocks must be in physical address order')

    def allocate(self, name: str, size: int, linear: bool,
                 bindings: tuple[Binding, ...]) -> tuple[ApplicationPool, Allocation]:
        self.validate()
        if size <= 0 or size % PAGE or size > self.capacity:
            raise PhysicalError('invalid physical allocation size')
        chosen = None
        if linear:
            for lo, hi in self.free_blocks:
                if hi - lo >= size:
                    chosen = (lo, lo + size)
                    break
        elif self.free_blocks:
            lo, hi = self.free_blocks[-1]
            if hi - lo >= size:
                chosen = (hi - size, hi)
            elif sum(e - b for b, e in self.free_blocks) >= size:
                raise PhysicalError('fragmented ordinary heap backing unsupported')
        if chosen is None:
            raise PhysicalError('no single sufficient free physical interval')
        lo, hi = chosen
        free = []
        for b, e in self.free_blocks:
            if b <= lo and hi <= e:
                if b < lo:
                    free.append((b, lo))
                if hi < e:
                    free.append((hi, e))
            else:
                free.append((b, e))
        allocation = Allocation(name, lo, size,
                                'low-first-fit' if linear else 'high-end-heap', bindings)
        candidate = replace(self, free_blocks=tuple(free),
                            allocations=(*self.allocations, allocation))
        candidate.validate()
        return candidate, allocation

    def as_record(self) -> dict:
        return {'region': 'APPLICATION', 'region_enum': 1, 'category': 0,
                'base_offset': 0, 'capacity': self.capacity,
                'model_pa_base': FCRAM_PA, 'used': self.used,
                'free_total': sum(e - b for b, e in self.free_blocks),
                'free_blocks': [{'offset': b, 'end': e, 'size': e - b}
                                for b, e in self.free_blocks],
                'allocations': [a.as_record() for a in self.allocations],
                'source': 'Azahar memory.cpp:44-54,193-250; process.cpp:224-248,305-421',
                'storage': 'bindings to actual Unicorn VA storage, no independent physical buffer',
                'limits': 'guest-physical compatibility model, NOT Nintendo capture/host physical/PSV DMA; aliases and GPU unsupported'}

    def check_bindings(self, uc) -> dict:
        """Prove every owned byte has live UC VA storage with its protection."""
        engine = sorted((b, e + 1, p) for b, e, p in uc.mem_regions())
        checks = []
        for allocation in self.allocations:
            for binding in allocation.bindings:
                cursor = binding.va
                end = cursor + binding.size
                for lo, hi, perm in engine:
                    if lo <= cursor < hi and perm == binding.perm:
                        cursor = min(hi, end)
                        if cursor == end:
                            break
                checks.append({'allocation': allocation.name, 'binding': binding.name,
                               'va': binding.va, 'size': binding.size, 'perm': binding.perm,
                               'matches_actual_uc_storage': cursor == end})
        return {'match': all(c['matches_actual_uc_storage'] for c in checks),
                'bindings': checks, 'view': 'physical reads translate into these same UC bytes'}

    def read_physical(self, uc, offset: int, size: int) -> bytes:
        """Read owned App physical bytes through their live CPU storage."""
        if size <= 0 or offset < 0 or offset + size > self.capacity:
            raise PhysicalError('physical read outside owned pool')
        spans = []
        for a in self.allocations:
            cursor = a.offset
            for b in a.bindings:
                spans.append((cursor, cursor + b.size, b.va))
                cursor += b.size
        result = bytearray()
        cursor = offset
        for lo, hi, va in sorted(spans):
            if lo <= cursor < hi:
                count = min(hi - cursor, offset + size - cursor)
                result.extend(uc.mem_read(va + cursor - lo, count))
                cursor += count
                if cursor == offset + size:
                    return bytes(result)
        raise PhysicalError('physical read touches free or unknown bytes')


def seed_application_pool(mapped: list[dict], ledger) -> ApplicationPool:
    """Replay ONLY this loader's proven mappings, grouping CodeSet Data+BSS.

    Config Shared never reserves App; TLS allocates from BASE
    (process.cpp AllocateThreadLocalStorage). They are not App bindings.
    Refuse duplicates, missing/unknown mappings, unknown charges and gaps.
    """
    known = {'text', 'rodata', 'data', 'bss', 'stack', 'config_page', 'tls_page'}
    kinds = [m['kind'] for m in mapped]
    if set(kinds) - known or len(set(kinds)) != len(kinds):
        raise PhysicalError('unknown or duplicate loader mapping history')
    if not {'text', 'rodata', 'data', 'stack'} <= set(kinds):
        raise PhysicalError('missing CodeSet/stack mapping history')
    charged = sorted((m['base'], m['size']) for m in mapped
                     if m['kind'] in {'text', 'rodata', 'data', 'bss', 'stack'})
    actual = sorted((c['base'], c['size']) for c in ledger.ledger.entries if c['charged'])
    if not ledger.seeded or charged != actual:
        raise PhysicalError('actual mapping history does not match seeded Commit ledger')
    by_kind = {m['kind']: m for m in mapped}
    pool = ApplicationPool.empty(ledger.capacity)
    for name, group in (('text', ('text',)), ('rodata', ('rodata',)),
                        ('data_bss', ('data', 'bss')), ('stack', ('stack',))):
        parts = [by_kind[k] for k in group if k in by_kind]
        expected_perm = {'text': 5, 'rodata': 1, 'data_bss': 3, 'stack': 3}[name]
        if any(m['prot'] != expected_perm for m in parts):
            raise PhysicalError('loader protection does not match CodeSet allocation')
        if any(a['base'] + a['size'] != b['base'] for a, b in pairwise(parts)):
            raise PhysicalError('Data+BSS mapping parts are not adjacent')
        bindings = tuple(Binding(m['kind'], m['base'], m['size'], m['prot']) for m in parts)
        pool, _ = pool.allocate(name, sum(b.size for b in bindings), False, bindings)
    if pool.used != ledger.commit_value():
        raise PhysicalError('initial physical ownership disagrees with Commit')
    return pool
