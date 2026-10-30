"""Pure, VM-free model behind the ``--memory-control application-commit`` opt-in.

The application-commit policy retains ordinary COMMIT only. The separately
opted-in application-linear policy adds exact op10003 automatic target zero,
copy-planned against a seeded shared Application guest-physical pool
(physical_3ds.py; Azahar memory.cpp:193-250, process.cpp:382-421).

The ordinary policy carries:

  * the reference-kernel constants of the ONE SVC this feature answers --
    ``SVC 0x01`` ControlMemory (azahar ``svc.cpp:2242`` SVC_Table row 0x01) --
    restricted to the single shape this round implements: a plain COMMIT
    (``MEMOP_COMMIT = 3``, no ``MEMOP_LINEAR`` bit, no region bits) into the
    APPLICATION heap ``[HEAP_VADDR, HEAP_VADDR_END)`` with RW permissions and
    a page-aligned non-zero size. Everything else is a fail-closed refusal,
    never a partial answer and never a guessed Result code.
  * the exheader MISC descriptor parse that names this process's default
    memory region (``MemoryRegion::APPLICATION = 1``): the descriptor word is
    identified by ``type = word >> 20`` with ``(type & 0xFF8) == 0xFF0``,
    ``flags = word & 0xFFFF`` and
    ``memory_region = flags bits [8:11]`` (``process.h``
    ``BitField<8, 4, MemoryRegion>``; azahar ``process.cpp:138-199``
    ``ParseKernelCaps`` "Misc. flags" branch). It is the UNIQUE source of the
    region: a missing descriptor, two conflicting descriptors, or a region
    other than APPLICATION is an error -- the resource-limit category byte at
    0x36F is a DIFFERENT field and never substitutes for it.
  * the COMMIT pre-flight plan (pure register-shape checks) and the VMA-model
    rebuild: ``GuestMemoryMap.finalize()`` is a one-shot initial state, so a
    fresh mapping mid-run requires a REBUILD that re-registers every region
    of the finished model and appends the new one, then finalizes again. The
    rebuild is pure (no engine access); the caller cross-checks the result
    against the engine's own region list and performs the transaction.

Sources (read-only, cited per constant):
  * azahar ``src/core/memory.h:202-204`` -- ``HEAP_VADDR = 0x08000000``,
    ``HEAP_SIZE = 0x08000000``, ``HEAP_VADDR_END = HEAP_VADDR + HEAP_SIZE``
    ("Application heap (includes stack)"); ``:34-35`` ``CITRA_PAGE_SIZE =
    0x1000``, ``CITRA_PAGE_MASK = CITRA_PAGE_SIZE - 1``.
  * azahar ``src/core/hle/kernel/svc.cpp:51-68`` -- ``enum
    ControlMemoryOperation``: ``MEMOP_FREE = 1``, ``MEMOP_RESERVE = 2``,
    ``MEMOP_COMMIT = 3``, ``MEMOP_MAP = 4``, ``MEMOP_UNMAP = 5``,
    ``MEMOP_PROTECT = 6``, ``MEMOP_OPERATION_MASK = 0xFF``,
    ``MEMOP_REGION_APP = 0x100``, ``MEMOP_REGION_SYSTEM = 0x200``,
    ``MEMOP_REGION_BASE = 0x300``, ``MEMOP_REGION_MASK = 0xF00``,
    ``MEMOP_LINEAR = 0x10000``.
  * azahar ``src/core/hle/kernel/svc.cpp:517-571`` -- ``SVC::ControlMemory``:
    page-alignment ``R_UNLESS((addr & Memory::CITRA_PAGE_MASK) == 0,
    ResultMisalignedAddress)`` on addr0/addr1/size; the region bits are
    stripped and a non-zero region is (in the reference emulator) only a
    warning; ``MEMOP_COMMIT`` without ``MEMOP_LINEAR`` calls
    ``process.HeapAllocate(out_addr, addr0, size, vma_permissions)``.
  * azahar ``src/core/hle/kernel/process.h:223-226`` -- ``HeapAllocate(out,
    target, size, perms, memory_state = MemoryState::Private,
    skip_range_check = false)``: a plain COMMIT therefore lands as a
    ``MemoryState::Private`` (value 5) VMA.
  * azahar ``src/core/hle/kernel/process.cpp:300-349`` --
    ``Process::HeapAllocate``: the range guard
    ``target < HEAP_VADDR || target + size > HEAP_VADDR_END || target + size
    < target`` (the third disjunct is the u32-overflow guard); the VMA must
    be a ``Free`` extent covering the WHOLE range; the freshly allocated
    FCRAM backing is zero-filled (``std::fill(..., 0)``) BEFORE
    ``MapBackingMemory`` -- kernel initialization of the new heap, not a guest
    write; ``resource_limit->Reserve(ResourceLimitType::Commit, size)``
    charges the Application ledger. NOTE: the reference emulator's ``Reserve``
    only LOGS on overflow and still returns success -- a defect this host
    deliberately does NOT copy (an over-capacity commit is refused).
  * azahar ``src/core/hle/kernel/vm_manager.h:39-52`` -- ``MemoryState``
    values (``Free = 0``, ``Private = 5``); ``vm_manager.h:102`` the window.
  * azahar ``src/core/hle/kernel/kernel.h:87-91`` -- ``enum class
    MemoryRegion : u16 { APPLICATION = 1, SYSTEM = 2, BASE = 3 }``.
  * azahar ``src/core/hle/kernel/process.cpp:136-199`` and ``process.h:50-51``
    -- the MISC descriptor and the ``MemoryRegion`` bit field (see module
    docstring).
"""
from __future__ import annotations

import struct

import physical_3ds

# -- application heap geometry (memory.h:202-204) ---------------------------
HEAP_VADDR = 0x08000000
HEAP_SIZE = 0x08000000
HEAP_VADDR_END = HEAP_VADDR + HEAP_SIZE
PAGE_MASK = 0xFFF  # memory.h:34-35 CITRA_PAGE_MASK = CITRA_PAGE_SIZE - 1

# -- ControlMemory operation words (svc.cpp:51-68) ---------------------------
MEMOP_FREE = 1
MEMOP_RESERVE = 2  # unsupported by the reference kernel
MEMOP_COMMIT = 3
MEMOP_MAP = 4
MEMOP_UNMAP = 5
MEMOP_PROTECT = 6
MEMOP_OPERATION_MASK = 0xFF
MEMOP_REGION_APP = 0x100
MEMOP_REGION_SYSTEM = 0x200
MEMOP_REGION_BASE = 0x300
MEMOP_REGION_MASK = 0xF00
MEMOP_LINEAR = 0x10000
MEMOP_NAMES = {
    MEMOP_FREE: 'FREE',
    MEMOP_RESERVE: 'RESERVE (unsupported by the reference kernel)',
    MEMOP_COMMIT: 'COMMIT',
    MEMOP_MAP: 'MAP',
    MEMOP_UNMAP: 'UNMAP',
    MEMOP_PROTECT: 'PROTECT',
}

# -- VMAPermission bits (vm_manager.h / libctru MemInfo.permission) ----------
PERM_READ = 1
PERM_WRITE = 2
PERM_EXECUTE = 4
PERM_RW = PERM_READ | PERM_WRITE
# MemoryState a plain heap COMMIT lands with (process.h:224 default).
MEMORY_STATE_PRIVATE = 5

# -- default memory region (kernel.h:87-91, process.h:50-51) -----------------
MEMORY_REGION_APPLICATION = 1
MEMORY_REGION_SYSTEM = 2
MEMORY_REGION_BASE = 3
MEMORY_REGION_NAMES = {
    MEMORY_REGION_APPLICATION: 'APPLICATION',
    MEMORY_REGION_SYSTEM: 'SYSTEM',
    MEMORY_REGION_BASE: 'BASE',
}
# ParseKernelCaps "Misc. flags" identification (process.cpp:165-167):
# type = descriptor >> 20; (type & 0xFF8) == 0xFF0.
MISC_TYPE_MASK = 0xFF8
MISC_TYPE_VALUE = 0xFF0
# BitField<8, 4, MemoryRegion> of the 16-bit misc flags (process.h:50-51).
MISC_REGION_SHIFT = 8
MISC_REGION_WIDTH = 4


class MemoryControlError(Exception):
    """The exheader does not yield a usable default-memory-region descriptor,
    or a COMMIT request is outside the single supported shape. Fail closed:
    no mapping, no charge, no guessed Result code."""


def parse_memory_region_descriptor(blob: bytes) -> dict:
    """Parse the process's default memory region from a real exheader.

    Fail-closed: the blob must be a full 0x400-byte exheader; the 28-word
    ARM11 kernel-capability block at 0x370 must contain EXACTLY ONE MISC
    descriptor (``type = word >> 20``, ``(type & 0xFF8) == 0xFF0``); unused
    (0xFFFFFFFF) slots do not count. The region is ``flags bits [8:11]`` with
    ``flags = word & 0xFFFF`` and must name one of the three reference-kernel
    regions. A missing descriptor, two conflicting descriptors, an unnamed
    region value or the wrong blob length is an error -- never a default.
    """
    if len(blob) != 0x400:
        raise MemoryControlError(
            f'exheader must be 0x400 bytes to carry the ARM11 caps block, '
            f'got {len(blob)}')
    caps = struct.unpack_from('<28I', blob, 0x370)
    misc = [(i, w) for i, w in enumerate(caps)
            if w != 0xFFFFFFFF
            and ((w >> 20) & MISC_TYPE_MASK) == MISC_TYPE_VALUE]
    if not misc:
        raise MemoryControlError(
            'the exheader declares no MISC descriptor ((type & 0xFF8) == '
            '0xFF0 over the 28 kernel-capability words at 0x370); refusing '
            'to guess a default memory region')
    if len(misc) > 1:
        raise MemoryControlError(
            'conflicting MISC descriptors: '
            + ', '.join(f'[{i}]={w:#010x}' for i, w in misc)
            + '; refusing to pick one')
    index, word = misc[0]
    flags = word & 0xFFFF
    region = (flags >> MISC_REGION_SHIFT) & ((1 << MISC_REGION_WIDTH) - 1)
    name = MEMORY_REGION_NAMES.get(region)
    if name is None:
        raise MemoryControlError(
            f'misc descriptor {word:#010x} at index {index} (offset '
            f'{0x370 + 4 * index:#x}) names memory region {region}, which is '
            'not one of the reference kernel\'s APPLICATION/SYSTEM/BASE '
            'values; refusing to guess')
    return {
        'raw_word': word,
        'raw_word_hex': f'{word:#010x}',
        'descriptor_index': index,
        'descriptor_offset': 0x370 + 4 * index,
        'descriptor_offset_hex': f'0x{0x370 + 4 * index:X}',
        'flags': flags,
        'flags_hex': f'0x{flags:04x}',
        'memory_region': region,
        'memory_region_name': name,
        'source': ('exheader ARM11 kernel-capability MISC descriptor (the '
                   '28-word block at 0x370): type = word >> 20 with '
                   '(type & 0xFF8) == 0xFF0, flags = word & 0xFFFF, '
                   'memory_region = flags bits [8:11] (process.h '
                   'BitField<8,4,MemoryRegion>); azahar process.cpp:136-199 '
                   'ParseKernelCaps "Misc. flags" branch; kernel.h:87-91 '
                   'enum class MemoryRegion { APPLICATION = 1, SYSTEM = 2, '
                   'BASE = 3 }'),
    }


def describe_op(op: int) -> dict:
    """Split a ControlMemory R0 word into its documented fields."""
    region_bits = op & MEMOP_REGION_MASK
    return {
        'op_word': op,
        'op_word_hex': f'0x{op:08x}',
        'operation': op & MEMOP_OPERATION_MASK,
        'operation_name': MEMOP_NAMES.get(op & MEMOP_OPERATION_MASK,
                                          f'unknown ({op & MEMOP_OPERATION_MASK})'),
        'region_bits': region_bits,
        'region_name': ({0: 'none', MEMOP_REGION_APP: 'APPLICATION',
                         MEMOP_REGION_SYSTEM: 'SYSTEM',
                         MEMOP_REGION_BASE: 'BASE'}.get(
                             region_bits, f'unknown ({region_bits:#x})')),
        'linear': bool(op & MEMOP_LINEAR),
    }


def plan_commit(op: int, addr0: int, addr1: int, size: int,
                perms: int) -> dict:
    """Pure pre-flight check of the ONE supported ControlMemory shape.

    Supported: ``op == 3`` exactly (plain COMMIT -- no LINEAR bit, no region
    bits), ``addr1 == 0``, ``perms == 3`` (RW), a non-zero page-aligned
    ``size`` and ``addr0`` whose whole range fits the APPLICATION heap
    ``[0x08000000, 0x10000000)`` without a u32 wrap. Any other operation or
    combination is a distinct fail-closed reason; no Result code is guessed.
    """
    desc = describe_op(op)
    if op != MEMOP_COMMIT:
        if op & MEMOP_LINEAR:
            return {'ok': False, 'reason': 'linear_operation', 'op': desc,
                    'detail': ('the request carries the MEMOP_LINEAR bit: a '
                               'linear-heap commit is a DIFFERENT allocation '
                               'path (Process::LinearAllocate, Continuous '
                               'state) that is not implemented this round; '
                               'refusing instead of committing from the '
                               'application heap')}
        if op & MEMOP_REGION_MASK:
            return {'ok': False, 'reason': 'region_bits_set', 'op': desc,
                    'detail': ('the request names an explicit memory region '
                               'in the upper word of R0; this round answers '
                               'only the process default region (named by the '
                               'exheader misc descriptor), so an explicit '
                               'region is refused')}
        return {'ok': False, 'reason': 'unsupported_operation', 'op': desc,
                'detail': (f"operation {desc['operation_name']} "
                           f'({desc["op_word"]:#x}) is not the plain COMMIT '
                           'this round implements; no partial answer is '
                           'given and no Result code is invented')}
    if addr1 != 0:
        return {'ok': False, 'reason': 'nonzero_addr1', 'op': desc,
                'addr1': addr1,
                'detail': ('a plain COMMIT takes its target in addr0 and a '
                           'zero addr1 (the second address is only used by '
                           'the MAP/UNMAP pair); a non-zero addr1 is '
                           'refused')}
    if perms != PERM_RW:
        return {'ok': False, 'reason': 'unsupported_permissions', 'op': desc,
                'perms': perms,
                'detail': ('this round commits the application heap with '
                           'exactly RW (permissions word 3); any other '
                           'permission combination is refused')}
    if size == 0:
        return {'ok': False, 'reason': 'zero_size', 'op': desc,
                'detail': 'a zero-size commit allocates nothing; refused '
                          'rather than answered'}
    if size & PAGE_MASK:
        return {'ok': False, 'reason': 'unaligned_size', 'op': desc,
                'size': size,
                'detail': (f'size {size:#x} is not a multiple of the '
                           f'{0x1000:#x} page (CITRA_PAGE_MASK check, '
                           'svc.cpp:523-525)')}
    if addr0 & PAGE_MASK:
        return {'ok': False, 'reason': 'unaligned_address', 'op': desc,
                'addr0': addr0,
                'detail': (f'addr0 {addr0:#x} is not page aligned '
                           '(CITRA_PAGE_MASK check, svc.cpp:523-524)')}
    end = addr0 + size
    if end <= addr0 or end > 0xFFFFFFFF:
        return {'ok': False, 'reason': 'arm32_overflow', 'op': desc,
                'addr0': addr0, 'size': size,
                'detail': ('target + size wraps the 32-bit address space '
                           '(process.cpp:303 overflow guard); the range '
                           'cannot be placed')}
    if addr0 < HEAP_VADDR or end > HEAP_VADDR_END:
        return {'ok': False, 'reason': 'out_of_heap_range', 'op': desc,
                'addr0': addr0, 'size': size, 'end': end,
                'heap': f'[{HEAP_VADDR:#x},{HEAP_VADDR_END:#x})',
                'detail': (f'the range [{addr0:#x},{end:#x}) leaves the '
                            'APPLICATION heap '
                            f'[{HEAP_VADDR:#x},{HEAP_VADDR_END:#x}) '
                            '(memory.h:202-204); the reference kernel '
                            'answers ResultInvalidAddress there, but this '
                            'host refuses without copying that unverified '
                            'encoding')}
    return {'ok': True, 'op': desc, 'target': addr0, 'addr1': addr1,
            'size': size, 'end': end, 'perms': perms,
            'state': MEMORY_STATE_PRIVATE,
            'state_name': 'Private',
            'heap': f'[{HEAP_VADDR:#x},{HEAP_VADDR_END:#x})',
            'detail': ('plain COMMIT into the application heap; the '
                       'reference kernel maps it as a Private-state VMA '
                       'with the requested RW permissions '
                       '(process.h:223-226 default memory_state)')}


def plan_linear(op: int, addr0: int, addr1: int, size: int, perms: int) -> dict:
    """Only automatic LINEAR COMMIT, never specified-target or other bits."""
    reason = None
    if op != MEMOP_COMMIT | MEMOP_LINEAR:
        reason = 'unsupported_linear_operation'
    elif addr0 != 0:
        reason = 'specified_linear_target'
    elif addr1 != 0:
        reason = 'nonzero_addr1'
    elif perms != PERM_RW:
        reason = 'unsupported_permissions'
    elif size <= 0:
        reason = 'zero_size'
    elif size > 0xFFFFFFFF:
        reason = 'arm32_overflow'
    elif size & PAGE_MASK:
        reason = 'unaligned_size'
    if reason is not None:
        return {'ok': False, 'reason': reason, 'op': describe_op(op),
                'detail': 'only op10003, addr0=addr1=0, nonzero page size, RW3 supported'}
    return {'ok': True, 'op': describe_op(op), 'requested_addr0': addr0,
            'addr1': addr1, 'size': size, 'perms': perms,
            'state': 7, 'state_name': 'Continuous'}


def plan_physical(pool: physical_3ds.ApplicationPool | None, plan: dict,
                  linear_base: int, commit: int, capacity: int) -> dict:
    """Copy-plan the shared physical pool before touching any engine state."""
    if pool is None or pool.capacity != capacity or pool.used != commit:
        return {'ok': False, 'reason': 'physical_history_unproven',
                'detail': 'physical ownership must be seeded and match current Application Commit'}
    size = plan['size']
    if commit + size > capacity:
        return {'ok': False, 'reason': 'budget_exceeded',
                'detail': 'commit exceeds Application capacity'}
    linear = plan['op']['linear']
    target: int | None = plan.get('target')
    if linear:
        offset = next((b for b, e in pool.free_blocks if e - b >= size), None)
        if offset is None:
            return {'ok': False, 'reason': 'physical_contiguity_unavailable',
                    'detail': 'no single low-first-fit physical interval covers LINEAR request'}
        target = linear_base + offset
        if target < 0 or target + size > 0xFFFFFFFF:
            return {'ok': False, 'reason': 'arm32_overflow', 'detail': 'resolved linear VA wraps'}
    if target is None:
        return {'ok': False, 'reason': 'missing_target', 'detail': 'allocation plan has no VA'}
    name = 'linear_commit' if linear else 'heap_commit'
    try:
        candidate, allocation = pool.allocate(
            name, size, linear, (physical_3ds.Binding(name, target, size, plan['perms']),))
    except physical_3ds.PhysicalError as e:
        return {'ok': False, 'reason': 'physical_allocation_refused', 'detail': str(e)}
    return {**plan, 'target': target, 'end': target + size,
            '_physical_before': pool, '_physical_after': candidate,
            'physical_allocation': allocation.as_record()}


def rebuild_map_with_heap(old, target: int, size: int, perm: int,
                           state: int, origin: str,
                           state_source: str):
    """Rebuild the finished guest VMA model with one extra region.

    ``GuestMemoryMap.finalize()`` is a one-shot initial state (regions are
    merged and the window tiled with free gaps), so a mapping made mid-run
    cannot be appended to the finished model. The rebuild re-registers every
    region the finished model was built from (with its original permission,
    proven state and origin), appends the new heap region and finalizes
    again: the merged layout is identical to before except that the new
    region is mapped, and the free-gap tiling shrinks accordingly. This
    function is pure (no engine access): the caller must still cross-check
    the rebuilt model against the engine's own region list and roll the
    transaction back if either side fails.
    """
    new = old.__class__(old.window, old.window_source)
    new.provenance_override = old.provenance_override
    for r in old.regions:
        new.register(r['base'], r['size'], r['perm'], r['state'], r['origin'],
                     r['state_source'])
    new.register(target, size, perm, state, origin, state_source)
    new.finalize()
    return new
