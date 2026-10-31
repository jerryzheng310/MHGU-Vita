"""Minimal 3DS kernel adaptation for the host Unicorn boot trace.

This is a host-simulated kernel object layer that carries REAL object state and
a real lifecycle. It is deliberately narrow: it implements exactly one object
service -- SVC 0x21 CreateAddressArbiter -- as object allocation plus handle
bookkeeping, and, only in the explicitly opt-in ``minimal-memory-query`` mode,
SVC 0x02 QueryMemory answered from a VMA model built from this host's REAL
Unicorn mappings (see GuestMemoryMap). When ``kernel-tls`` is opted in, a
per-thread TLS state (see ThreadState) is carried and its TPIDRURO base is read
by the Unicorn CPU with the ORIGINAL ``mrc p15,#0,r0,c13,c0,#3`` instruction.


It is NOT a claim that these are real 3DS or Vita kernel handles, and it is
NOT a Vita game port. The handle is an identifier local to this simulated
process. Arbitration/wait semantics (SVC 0x22) and address-range registration
are intentionally NOT implemented: reaching them must fail closed and stop the
run, never return a fabricated success.

The GuestMemoryMap answer to SVC 0x02 is likewise this HOST kernel's VMA model
of the regions this host kernel actually mapped. It is NOT a capture of a real
3DS process address space (the real 3DS also has linear heap/shared page/VRAM
mappings this host does not create), and any address whose state the model
cannot prove fails closed instead of being answered with a guessed state.

The service contract is independently verified against the original wrapper:
  0x12b110  str r0,[sp,#-4]!   (push the caller's output pointer)
  0x12b114  svc #0x21           (no kernel input)
  0x12b118  ldr r2,[sp]         (r2 = the output pointer the wrapper saved)
  0x12b11c  str r1,[r2]         (the GUEST stores the handle through outptr)
  0x12b120  add sp,#4
  0x12b124  bx lr
libctru svc.s:235-241: no kernel input, returns R0=Result, R1=Handle. The HLE
service therefore sets R0=Result and R1=Handle in the VM and lets the ORIGINAL
wrapper perform the store through the output pointer; the HLE must NOT write
the output pointer itself.

SVC 0x02 QueryMemory uses only registers as well (libctru svc.s:25-38, azahar
svc.cpp QueryProcessMemory:1500-1533): the kernel input address is R2, and the
outputs are R0=Result, R1=MemInfo.base, R2=MemInfo.size, R3=MemInfo.permission,
R4=MemInfo.state, R5=PageInfo.flags. The HLE writes those six registers only;
the ORIGINAL wrapper at 0x12b128 performs the five guest stores into the
MemInfo/PageInfo buffers.

Mode ``minimal-process-info`` (opt-in, requires ``--process-context
ctr-exheader``) inherits both services and adds SVC 0x2B GetProcessInfo for
exactly one request -- this process' pseudo-handle ``0xFFFF8001`` with type 20
(LINEAR_BASE_ADDR_OFFSET). The answer comes from a ProcessState built from the
REAL exheader kernel-capability descriptors (see below). The HLE writes only
R0/R1/R2; the ORIGINAL wrapper at 0x12c254 stores the two words into its
runtime output pointer and the ORIGINAL caller at 0x12baac stores the low word
into the original global 0xd612dc. No other type and no other handle is
answered, and no error Result code is invented.

Mode ``minimal-srv-connect`` (opt-in, requires ``--process-context
ctr-exheader``) inherits all of the above and adds exactly ONE named port -
``srv:`` - with a real server-side service object, and SVC 0x2D ConnectToPort
for that name only. A connect creates a real ClientSession/ServerSession pair
whose both ends stay reachable, a handle bound to the ClientSession object, and
respects the port's session capacity with rollback. The service behind the port
has NO command implemented: SVC 0x32 SendSyncRequest is not answered and must
stop the run (no reply, no implicit success). Every other port name, and every
other SVC, still fails closed.

``srv_protocol='register-client'`` (opt-in, requires the ``minimal-srv-connect``
mode, a ProcessState from the REAL exheader and ``thread_context='kernel-tls'``)
adds exactly ONE answered IPC command: ``srv:`` command 1 (RegisterClient), with
the Luma3DS/3ds_sm-compatible semantics collected in :mod:`srv_ipc`. The caller
PID comes from a synthetic per-kernel process identity (:class:`ProcessIdentity`)
allocated at process creation -- NOT from the exheader, NOT from guest memory,
NOT a retail PID -- and it is bound to the session's ServerSession. No ACL, no
privilege and no other command is granted by that binding.

``thread_queries='current-id'`` (opt-in, requires ``thread_context='kernel-tls'``)
adds exactly ONE thread service: SVC 0x37 GetThreadId, answered ONLY for the
libctru pseudo-handle ``CUR_THREAD_HANDLE`` (``0xFFFF8000``) of THIS guest
kernel's one running thread. The answer is the id stored in the EXISTING
:class:`ThreadState` when that thread was created (:meth:`ThreadState` identity
allocation via :class:`ThreadIdAllocator`, see below) -- not a constant, not a
value recomputed per query, not the TLS slot address, not the synthetic process
PID and not a PSV host thread id. The HLE writes R0=Result and R1=thread id
only; the ORIGINAL wrapper at 0x12d6b4 stores the id through its runtime out
pointer and the ORIGINAL caller at 0x12b1a4 stores it into its own field.
Without the opt-in, SVC 0x37 stays an unhandled fail-closed boundary, so every
earlier profile keeps its accepted stop. A real handle-table entry (this kernel
has no Thread kind), the pseudo-PROCESS handle, an unknown/closed handle and a
missing R1 all fail closed with no Result code invented.
"""
from __future__ import annotations

import bisect
import itertools
import struct
import weakref
from collections.abc import Callable

import apt_init_3ds
import apt_lock_3ds
import apt_mutex_3ds
import apt_screen_capture_3ds
import apt_target_platform_3ds
import clock_3ds
import event_3ds
import event_wait_retention
import fs_service_3ds
import memory_3ds
import mutex_3ds
import ndm_daemons_3ds
import ndm_service_3ds
import notification_3ds
import physical_3ds
import resource_3ds
import service_handles_3ds
import srv_ipc
import system_3ds
import thread_wait_3ds
import threading_3ds

# ---------------------------------------------------------------------------
# SVC 0x02 QueryMemory: host VMA model.
#
# Independently verified contract (see docs/formats/code-boot.md):
#  * SVC 0x02 is QueryMemory -- libctru `svc.s:25-38` (`svcQueryMemory`) and
#    the ORIGINAL wrapper bytes at 0x12b128-0x12b154 of this .code.
#  * The kernel input address is R2 (NOT the caller's R0/R1 output pointers);
#    the outputs are R0=Result, R1=base, R2=size, R3=permission, R4=state,
#    R5=PageInfo.flags -- azahar `svc.cpp` QueryProcessMemory:1500-1533.
#  * MemInfo is 4 u32 (base, size, permission, state) and PageInfo 1 u32;
#    the kernel sets PageInfo.flags = 0 (svc.cpp:1531).
#  * Permission bits Read=1, Write=2, Execute=4 (VMAPermission); Free=0.
#  * MemoryState values 0..11 (Free=0, Reserved=1, IO=2, Static=3, Code=4,
#    Private=5, Shared=6, Continuous=7, Aliased=8, Alias=9, AliasCode=10,
#    Locked=11) -- azahar `vm_manager.h`; the same numbering is used by
#    libctru's MemState. There is NO stack/RO/data/TLS-specific state value.
#  * The reply is the MERGED contiguous VMA sharing permission+state (not one
#    page): svc.cpp:1517-1528. A free gap is itself a VMA (permission 0,
#    state Free) -- `VMManager::Reset` "re-initializing with a single free
#    area" (vm_manager.h).
#  * An address with no VMA at all is ResultInvalidAddress, but this host
#    model always tiles the whole window, so a query is only refused when the
#    window/state proof genuinely fails (never with a guessed Error code).
#
# The region -> state mapping below is the emulator authority (azahar
# process.cpp), i.e. "what the reference kernel would report for such a
# mapping". It is NOT a real-hardware capture: the placements of the host
# stack and the TLS page are host choices, and the real 3DS additionally maps
# linear heap / shared page / VRAM regions this host does not create.
PAGE_SIZE = 0x1000

VMA_PERM_READ = 1
VMA_PERM_WRITE = 2
VMA_PERM_EXECUTE = 4
VMA_PERM_ALL = VMA_PERM_READ | VMA_PERM_WRITE | VMA_PERM_EXECUTE

MEMSTATE_FREE = 0
MEMSTATE_CODE = 4
MEMSTATE_PRIVATE = 5
MEMSTATE_SHARED = 6
MEMSTATE_LOCKED = 11

# Full authoritative value set (vm_manager.h `MemoryState`). Only values from
# this set may be registered; a region whose state cannot be proven is
# registered with state=None and any query inside it fails closed.
MEMORY_STATE_NAMES = {
    0: 'Free', 1: 'Reserved', 2: 'IO', 3: 'Static', 4: 'Code', 5: 'Private',
    6: 'Shared', 7: 'Continuous', 8: 'Aliased', 9: 'Alias', 10: 'AliasCode',
    11: 'Locked',
}

# VMManager::MAX_ADDRESS (vm_manager.h:102): "The maximum amount of address
# space managed by the kernel. Addresses above this are never used." The
# header's own note says this is the New 3DS limit (Old 3DS used 0x20000000).
# 0x10000000 is NOT an upper bound: the TLS page at 0x1ff82000 lies above it.
VMMANAGER_MAX_ADDRESS = 0x40000000
VMMANAGER_MAX_ADDRESS_SOURCE = (
    'azahar vm_manager.h `VMManager::MAX_ADDRESS = 0x40000000` (comment: New 3DS '
    'kernel limit; Old 3DS used 0x20000000). Emulator authority, not a hardware '
    'capture; the host kernel window is this constant, not the 0x10000000 constant '
    'the game itself uses for its heap search.')

# MemoryState each host-mapped region is reported with, plus the source of that
# state. Proven from azahar process.cpp, the same authority that proves the
# stack/Code/Private states:
#   MapSegment(CodeSegment,   ReadExecute, Code)      (process.cpp:242)
#   MapSegment(RODataSegment, Read,        Code)      (process.cpp:243)
#   MapSegment(DataSegment,   ReadWrite,   Private)   (process.cpp:244)
#   stack: HeapAllocate(..., ReadWrite, Locked, true) (process.cpp:248)
#   TLS page: MapBackingMemory(..., MemoryState::Locked)
#             (process.cpp AllocateThreadLocalStorage, line 500-501)
REGION_MEMORY_STATE = {
    'text': (MEMSTATE_CODE, 'process.cpp MapSegment(CodeSegment, ReadExecute, Code)'),
    'rodata': (MEMSTATE_CODE, 'process.cpp MapSegment(RODataSegment, Read, Code)'),
    'data': (MEMSTATE_PRIVATE, 'process.cpp MapSegment(DataSegment, ReadWrite, Private)'),
    'bss': (MEMSTATE_PRIVATE,
            'process.cpp maps data+BSS as one ReadWrite Private segment/VMA'),
    'stack': (MEMSTATE_LOCKED, 'process.cpp stack HeapAllocate(ReadWrite, Locked)'),
    'tls_page': (MEMSTATE_LOCKED,
                 'process.cpp AllocateThreadLocalStorage MapBackingMemory(..., Locked)'),
    # The one read-only CONFIG_MEMORY page (0x1FF80000+0x1000) of the
    # explicit old3ds-exheader system profile: the reference kernel maps it
    # as a Shared-state backing region and reprots it Read-only, so a guest
    # write is a real permission fault, never a silent store.
    'config_page': (MEMSTATE_SHARED,
                    ('memory.cpp:168-172 MapSharedPages: MapBackingMemory(CONFIG_MEMORY_VADDR, '
                     '{config_mem_handler}, CONFIG_MEMORY_SIZE, MemoryState::Shared) then '
                     'Reprotect(cfg_mem_vma, VMAPermission::Read); MemoryState::Shared = 6 '
                     '(vm_manager.h:39-52)')),
}


class MemoryMapError(Exception):
    """The VMA model cannot be built from the given regions (overlap, hole,
    bad granularity, state outside the authoritative set). Fail closed: no
    reference query is answered from an inconsistent address space."""


class GuestMemoryMap:
    """This host kernel's virtual-memory map: non-overlapping mapped regions
    plus the free gaps between them, merged by the QueryMemory rule.

    Every region is registered from a mapping that actually succeeded in the
    Unicorn VM (the runner cross-checks the set against `Uc.mem_regions()`),
    with its permission bits and a proven MemoryState. ``finalize()`` merges
    adjacent regions that share permission AND state (and whose state is
    proven), then tiles the rest of the window with free-gap VMAs (permission
    0, state Free) so the map always covers ``[0, window)`` exactly.

    ``resolve(addr)`` reproduces the kernel's answer: the merged extent that
    contains ``addr``, in the fixed MemInfo order. It refuses (returns
    ``ok: False``) instead of inventing an answer when the address is outside
    the window, when the containing region's state is unproven, or when the
    extent would overflow u32.
    """

    def __init__(self, window: int = VMMANAGER_MAX_ADDRESS,
                 window_source: str = VMMANAGER_MAX_ADDRESS_SOURCE):
        if not 0 < window <= (1 << 32):
            raise ValueError(f'window {window:#x} outside 1..2^32')
        self.window = window
        self.window_source = window_source
        self.regions: list[dict] = []
        self.vmas: list[dict] = []
        self._vma_bases: list[int] = []
        self.finalized = False
        # Set by a caller that knows where the placements came from (e.g. the
        # process-context stack rule); otherwise the default text below is
        # reported.
        self.provenance_override: str | None = None

    # -- construction -----------------------------------------------------
    def register(self, base: int, size: int, perm: int, state: int | None,
                 origin: str, state_source: str = '') -> dict:
        """Register one mapped region. Overlap or bad geometry is an error.

        ``state=None`` means the state is UNPROVEN: the region is registered
        (so the tiling and the free gaps stay correct) but a query inside it
        fails closed rather than returning a guessed state.
        """
        if self.finalized:
            raise MemoryMapError('register() after finalize()')
        if size <= 0:
            raise MemoryMapError(f'region size {size:#x} must be positive')
        if base < 0 or base % PAGE_SIZE or size % PAGE_SIZE:
            raise MemoryMapError(
                f'region {base:#x}+{size:#x} is not {PAGE_SIZE:#x}-granular')
        end = base + size
        if end > self.window:
            raise MemoryMapError(
                f'region {base:#x}+{size:#x} ends at {end:#x}, outside window '
                f'{self.window:#x}')
        if perm & ~VMA_PERM_ALL:
            raise MemoryMapError(f'region {base:#x}: invalid permission bits {perm:#x}')
        if state is not None and state not in MEMORY_STATE_NAMES:
            raise MemoryMapError(
                f'region {base:#x}: state {state} is not in the authoritative '
                f'MemoryState set 0..{max(MEMORY_STATE_NAMES)}')
        for r in self.regions:
            if base < r['base'] + r['size'] and r['base'] < end:
                raise MemoryMapError(
                    f'region {base:#x}+{size:#x} ({origin}) overlaps '
                    f'{r["base"]:#x}+{r["size"]:#x} ({r["origin"]})')
        rec = {
            'base': base, 'size': size, 'end': end, 'perm': perm,
            'state': state,
            'state_name': (MEMORY_STATE_NAMES[state] if state is not None else 'unknown'),
            'origin': origin, 'state_source': state_source,
        }
        self.regions.append(rec)
        return rec

    def finalize(self) -> None:
        """Merge same-permission+state neighbours, then tile free gaps."""
        if self.finalized:
            return
        merged: list[dict] = []
        for r in sorted(self.regions, key=lambda x: x['base']):
            prev = merged[-1] if merged else None
            # Merge rule (`VMA::CanBeMergedWith`): contiguous, same permission
            # and same state. An UNPROVEN state never merges -- equality of
            # two unknown states is not proven.
            if (prev is not None and prev['end'] == r['base']
                    and prev['perm'] == r['perm'] and prev['state'] == r['state']
                    and prev['state'] is not None):
                prev['size'] += r['size']
                prev['end'] = r['end']
                prev['origins'].append(r['origin'])
                continue
            merged.append({
                'base': r['base'], 'size': r['size'], 'end': r['end'],
                'perm': r['perm'], 'state': r['state'],
                'state_name': r['state_name'], 'is_free_gap': False,
                'origins': [r['origin']],
                'state_sources': [r['state_source']] if r['state_source'] else [],
            })
        vmas: list[dict] = []
        cursor = 0
        for m in merged:
            if m['base'] < cursor:
                raise MemoryMapError(f'internal: merged VMA {m["base"]:#x} '
                                     f'overlaps previous end {cursor:#x}')
            if m['base'] > cursor:
                vmas.append({'base': cursor, 'size': m['base'] - cursor,
                             'end': m['base'], 'perm': 0, 'state': MEMSTATE_FREE,
                             'state_name': 'Free', 'is_free_gap': True,
                             'origins': ['free gap: no host mapping in this range'],
                             'state_sources': []})
            vmas.append(m)
            cursor = m['end']
        if cursor < self.window:
            vmas.append({'base': cursor, 'size': self.window - cursor,
                         'end': self.window, 'perm': 0, 'state': MEMSTATE_FREE,
                         'state_name': 'Free', 'is_free_gap': True,
                         'origins': ['free gap: no host mapping in this range'],
                         'state_sources': []})
        covered = sum(v['size'] for v in vmas)
        if covered != self.window:
            raise MemoryMapError(
                f'internal: VMAs cover {covered:#x} != window {self.window:#x}')
        self.vmas = vmas
        self._vma_bases = [v['base'] for v in vmas]
        self.finalized = True

    # -- query ------------------------------------------------------------
    def resolve(self, addr: int) -> dict:
        """Answer SVC 0x02 for ``addr`` (the kernel input, guest R2)."""
        if not self.finalized:
            raise MemoryMapError('resolve() before finalize()')
        if addr < 0 or addr >= self.window:
            return {'ok': False, 'address': addr, 'reason': 'out_of_window',
                    'detail': (f'address {addr:#x} is outside this kernel\'s VMA '
                               f'window [0, {self.window:#x})'),
                    'window': self.window, 'window_source': self.window_source}
        # Last VMA whose base is <= addr; the tiling is gapless, so this is
        # the VMA that contains addr.
        idx = bisect.bisect_right(self._vma_bases, addr) - 1
        if idx < 0 or idx >= len(self.vmas):
            return {'ok': False, 'address': addr, 'reason': 'no_vma',
                    'detail': 'address is not covered by any VMA of this model'}
        v = self.vmas[idx]
        if addr >= v['end']:  # defensive: bisect invariant should prevent it
            return {'ok': False, 'address': addr, 'reason': 'no_vma',
                    'detail': 'address fell between tiles of this model'}
        if v['state'] is None:
            return {'ok': False, 'address': addr, 'reason': 'unknown_state',
                    'vma': _vma_public(v),
                    'detail': ('the containing region\'s MemoryState is not proven; '
                               'the host kernel refuses to invent one')}
        end = v['base'] + v['size']
        if end > 0xFFFFFFFF or end > self.window:
            return {'ok': False, 'address': addr, 'reason': 'size_overflow',
                    'vma': _vma_public(v),
                    'detail': (f'extent end {end:#x} does not fit the u32 size field / '
                               'the window')}
        return {'ok': True, 'address': addr, 'base': v['base'], 'size': v['size'],
                'end': end, 'perm': v['perm'], 'state': v['state'],
                'state_name': v['state_name'], 'is_free_gap': v['is_free_gap'],
                'vma': _vma_public(v)}

    # -- reporting --------------------------------------------------------
    def as_record(self) -> dict:
        return {
            'window': self.window,
            'window_hex': hex(self.window),
            'window_source': self.window_source,
            'provenance': (self.provenance_override or
                           ('host-kernel VMA model built from the regions this host '
                            'ACTUALLY mapped in Unicorn, with the emulator-authority '
                            'MemoryState for each kind; NOT a capture of a real 3DS '
                            'process address space (real linear heap / shared page / '
                            'VRAM mappings are absent), and the stack/TLS page '
                            'placements are host choices')),
            'page_size': PAGE_SIZE,
            'registered_regions': [dict(r, base_hex=hex(r['base']),
                                        end_hex=hex(r['end']))
                                   for r in self.regions],
            'vmas': [_vma_public(v) for v in self.vmas],
            'vma_count': len(self.vmas),
            'free_gap_count': sum(1 for v in self.vmas if v['is_free_gap']),
            'memory_state_values': {str(k): v for k, v in MEMORY_STATE_NAMES.items()},
            'merged_rule': ('contiguous regions with identical permission AND proven '
                            'state are one VMA (azahar svc.cpp QueryProcessMemory '
                            'merge); a free gap is a VMA with permission 0 / state '
                            'Free'),
        }


def _vma_public(v: dict) -> dict:
    return {
        'base': hex(v['base']), 'size': hex(v['size']), 'end': hex(v['end']),
        'perm': v['perm'], 'state': v['state'], 'state_name': v['state_name'],
        'is_free_gap': v['is_free_gap'], 'origins': list(v['origins']),
        'state_sources': list(v.get('state_sources', [])),
    }


class KernelLimitExceeded(Exception):
    """The simulated handle table is full.

    Fail closed. We have NOT independently verified the real 3DS error Result
    code for handle-table exhaustion, so we do not guess one; the dispatcher
    maps this to a ``kernel_limit`` stop.
    """


class _ArbiterBirthSeal:
    """PRIVATE, single-use birth binding of one AddressArbiter wait registry.

    Created only by ``AddressArbiter.__init__`` (i.e. on the real SVC 0x21
    allocation path), it freezes the ORIGIN of the object's wait registry: the
    exact ``ArbiterWaitRegistry`` instance bound to the exact arbiter object, the
    weak references to the creating ``Kernel3DS`` / ``HandleTable``, the creating
    process identity and the creation point, plus the ORIGINAL provenance object.
    ``bind_registry`` is single-use, so a second registry can never adopt this
    seal. Nothing here is a hardware owner attribute and none of it is
    serialized; it exists so a read-only plan can check that the live registry is
    the one the object was BORN with, instead of comparing a mutable provenance
    dict against itself.
    """
    __slots__ = ('_arbiter', '_authorized', '_create_insn_count', '_create_pc',
                 '_handles', '_kernel', '_process', '_provenance', '_registry')

    def __init__(self, arbiter, kernel, handles, process, provenance,
                 create_pc: int, create_insn_count: int):
        self._arbiter = weakref.ref(arbiter)
        self._registry = None
        self._kernel = kernel
        self._handles = handles
        self._process = process
        self._provenance = provenance
        self._create_pc = create_pc
        self._create_insn_count = create_insn_count
        self._authorized = (kernel is not None and handles is not None
                            and process is not None)

    def bind_registry(self, registry) -> None:
        """Bind the one registry born with this object; single use."""
        if self._registry is not None:
            raise ValueError('arbiter birth seal already bound to a registry')
        self._registry = weakref.ref(registry)

    def arbiter(self):
        return self._arbiter()

    def registry(self):
        return self._registry() if self._registry is not None else None

    def kernel(self):
        return self._kernel() if self._kernel is not None else None

    def handles(self):
        return self._handles() if self._handles is not None else None

    @property
    def process(self):
        return self._process

    @property
    def provenance(self):
        return self._provenance

    @property
    def create_pc(self) -> int:
        return self._create_pc

    @property
    def create_insn_count(self) -> int:
        return self._create_insn_count

    @property
    def authorized(self) -> bool:
        return self._authorized

    def as_record(self) -> dict:
        """Serializable seal facts only (no object ids, no provenance values)."""
        return {'sealed_at_creation': True, 'single_registry_binding': True,
                'authorized_at_birth': self._authorized,
                'create_pc': self._create_pc,
                'create_insn_count': self._create_insn_count}


class ArbiterWaitRegistry:
    """Typed wait set of ONE AddressArbiter, created WITH the object.

    Source: azahar ``address_arbiter.h``/``address_arbiter.cpp:27-30`` -- the
    arbiter owns ``waiting_threads`` and only ``WaitThread`` appends to it. In
    this host, the set is an immutable tuple created empty by the object's own
    constructor and there is NO host entry point that can append, remove or
    resume an entry this round: ``WaitThread`` / ``ResumeAllThreads`` /
    ``ResumeHighestPriorityThread`` are not modeled, so a signal subset can only
    observe the set the object was born with. ``mutations`` is a real field that
    nothing increments; it is asserted (not assumed) by the signal subset, so an
    empty set is a property of the object's construction and not of
    ``registered_ranges`` (which stays a legacy diagnostic).

    ``provenance`` is the ORIGINAL provenance object handed in by the real SVC
    0x21 allocation path (host provenance only -- not a hardware owner attribute,
    never serialized as object ids). It is exposed read-only and is frozen by the
    ``_ArbiterBirthSeal`` of the owning object, so replacing it is detectable.
    """
    __slots__ = ('__weakref__', '_provenance', '_seal', 'entries', 'mutations')

    def __init__(self, provenance: dict | None = None, seal=None):
        self.entries: tuple = ()
        self.mutations = 0
        self._provenance = provenance
        self._seal = seal

    @property
    def provenance(self):
        return self._provenance

    @property
    def seal(self):
        return self._seal

    def is_empty(self) -> bool:
        return self.entries == ()

    def as_record(self) -> dict:
        return {
            'kind': ('per-arbiter waiting_threads (address_arbiter.cpp:27-30); the host '
                     'has no Wait entry this round, so the set cannot be appended to'),
            'entries': [dict(entry) for entry in self.entries],
            'entry_count': len(self.entries),
            'mutations': self.mutations,
            'has_provenance': self.provenance is not None,
            'birth_seal_present': self._seal is not None,
        }


class AddressArbiter:
    """A minimal actually-allocated 3DS AddressArbiter kernel object.

    A real host object with real state and a real lifecycle. ``handle`` is an
    identifier for this simulated process, not a real 3DS/Vita kernel handle.
    Object creation plus its born-empty typed wait registry are implemented this
    round; the wait/increment/timeout arbitration types (svc 0x22) and
    address-range registration are not, and reaching them must stop.
    ``registered_ranges`` is a LEGACY diagnostic counter only: it is not a real
    address-range registration API and says nothing about the wait set (the wait
    set is the born-empty ``wait_registry``).
    """
    _seq = itertools.count(1)

    def __init__(self, handle: int, create_pc: int, create_insn_count: int,
                 provenance: dict | None = None):
        self.handle = handle
        self.type = 'AddressArbiter'
        self.create_pc = create_pc
        self.create_insn_count = create_insn_count
        self.closed = False
        # Real state carried by the object that NO behavior this round consumes:
        # the number of address ranges that would participate in address
        # arbitration. 0 until a range is registered (no registration exists
        # this round). Recorded so the object carries a genuine field, not a stub.
        # It is a LEGACY diagnostic only: it says nothing about the wait set.
        self.registered_ranges = 0
        # The typed wait set the object is BORN with (see ArbiterWaitRegistry),
        # sealed to this object at construction: only the real allocation path
        # supplies the provenance, and the seal freezes the registry instance and
        # the provenance origin so a later swap is detectable.
        kernel = handles = None
        process = None
        if isinstance(provenance, dict):
            kernel = provenance.get('kernel')
            handles = provenance.get('handles')
            process = provenance.get('process')
        self._birth_seal = _ArbiterBirthSeal(self, kernel, handles, process, provenance,
                                             create_pc, create_insn_count)
        self._wait_registry = ArbiterWaitRegistry(provenance, self._birth_seal)
        self._birth_seal.bind_registry(self._wait_registry)

    @property
    def wait_registry(self):
        """The registry that was born with this object (read-only)."""
        return self._wait_registry

    @property
    def birth_seal(self):
        """The private birth binding of this object's wait registry (read-only)."""
        return self._birth_seal

    def close(self) -> None:
        self.closed = True

    def as_record(self) -> dict:
        return {
            'handle': self.handle,
            'type': self.type,
            'create_pc': self.create_pc,
            'create_insn_count': self.create_insn_count,
            'closed': self.closed,
            'registered_ranges': self.registered_ranges,
        }

    def as_registry_record(self) -> dict:
        """The object's own wait set + host provenance, for the signal subset.

        ``registered_ranges`` is still reported but only as the legacy
        diagnostic it is; it is NOT evidence about the wait set.
        """
        provenance = self.wait_registry.provenance
        seal = self._birth_seal
        return {
            'handle': self.handle,
            'type': self.type,
            'closed': self.closed,
            'create_pc': self.create_pc,
            'create_insn_count': self.create_insn_count,
            'legacy_registered_ranges': self.registered_ranges,
            'registry': self.wait_registry.as_record(),
            'birth_seal': seal.as_record(),
            'provenance_present': provenance is not None,
            'provenance_keys': (sorted(provenance) if provenance is not None else []),
        }


# ---------------------------------------------------------------------------
# Named ports, session pairs and the one registered server object.
#
# Semantics come from the reference (emulator) implementation -- they are NOT
# retail-verified, and this host refuses to encode any Result code it cannot
# verify:
#  * The port name is at most 11 characters + NUL (azahar
#    ``src/core/hle/kernel/svc.cpp:644`` PortNameMaxLength = 11; one byte past
#    the limit is read only to detect an over-long name).
#  * An unknown name makes the reference kernel return ResultNotFound and
#    create NO session (svc.cpp:646-652). This host does not encode that value
#    (0xD88007FA is emulator-derived, not retail-verified): it stops.
#  * Connect: ``client_port.cpp:25-51`` checks ``active_sessions <
#    max_sessions``, creates a real ClientSession/ServerSession pair, hands the
#    ServerSession to the bound HLE handler (else the server port's
#    ``pending_sessions``), and the guest receives a handle bound to the
#    ClientSession OBJECT. ``ConnectionClosed()`` decrements the count.
#  * Bridge/port pair shape: ``server_port.cpp:55-66 CreatePortPair`` names the
#    two ends ``<name>_Server`` / ``<name>_Client``.
#  * Capacity of ``srv:``: ``src/core/hle/service/sm/srv.cpp:293
#    SRV::SRV(...) : ServiceFramework("srv:", 64)`` ->
#    ``service.cpp:141-145 InstallAsNamedPort`` -> ``CreatePortPair(64,
#    "srv:")``. EMULATOR-DERIVED, not a verified retail constant.
PORT_NAME_MAX_LENGTH = 11
SRV_PORT_NAME = 'srv:'

# ---------------------------------------------------------------------------
# srv: IPC protocol support (opt-in) and the synthetic process identity.
#
# PID provenance: this host kernel has no retail kernel image and no PID was
# ever captured, so it ALLOCATES its own identity at process creation. The
# reference kernel does the same shape of thing -- `process->process_id =
# ++next_process_id;` (azahar kernel/process.cpp:112) -- and every read of the
# identity must return that same value. Here the value is explicitly labelled
# as a synthetic host policy:
#   * the allocator is monotonic inside one kernel lifetime and never reuses a
#     value (a second process gets the next number);
#   * the first allocated value is SRV_HOST_PID_START -- a host policy choice,
#     not a hardware-observed minimum. It is deliberately small so that a
#     consumer's `pid < nbSection0Modules` branch stays reachable, but this
#     host does NOT implement svcGetSystemInfo, so that comparison is never
#     claimed to have been evaluated;
#   * different Kernel3DS instances get independent allocators (each starts at
#     the same policy base);
#   * it is NOT derived from the exheader and it is NOT a retail PID.
# 0xFFFFFFFF is the `(u32)-1` session state Luma uses for "no RegisterClient
# yet" (main.c:168 `sessionData->pid = (u32)-1;`).
SRV_SESSION_UNBOUND_PID = 0xFFFFFFFF
SRV_HOST_PID_START = 0x10
SRV_PROTOCOLS = ('none', 'register-client', 'app-notifications')
# Explicit, DEFAULT-OFF APT parameter-service policy. 'glance-wakeup' answers only
# command E (GlanceParameter) for the exact ApplicationFirst Wakeup pending subset;
# 'none' keeps the accepted apt_command_unimplemented boundary.
APT_PARAMETER_POLICIES = ('none', 'glance-wakeup')
# Command NAMES from the Azahar APT_A function table (apt_a.cpp:12-..). A name is
# documentation only: it never enables a command. The authoritative enablement
# list is APTServerService.commands_implemented.
APT_COMMAND_NAMES = {'1': 'GetLockHandle', '2': 'Initialize', '14': 'GlanceParameter',
                     '85': 'SetScreenCapturePostPermission'}
APT_SCREEN_CAPTURE_POLICIES = apt_screen_capture_3ds.POLICIES
#: APT:A command 0x101 (GetTargetPlatform) effective-target policies; the
#: default 'none' keeps the accepted apt_command_unimplemented boundary.
APT_TARGET_PLATFORM_POLICIES = apt_target_platform_3ds.POLICIES


class SyntheticPidAllocator:
    """Monotonic per-kernel PID allocator (host policy, not a retail PID).

    Values are handed out once and never reused inside a kernel lifetime, so a
    later identity read can always be traced back to its allocation.
    """

    def __init__(self, start: int = SRV_HOST_PID_START):
        if not 1 <= start < SRV_SESSION_UNBOUND_PID:
            raise ValueError(f'PID start {start!r} is not a usable host PID base')
        self.start = start
        self._next = start
        self.issued: list[int] = []

    def allocate(self) -> int:
        pid = self._next
        if pid >= SRV_SESSION_UNBOUND_PID:
            raise KernelLimitExceeded(
                f'synthetic PID allocator exhausted at {pid:#x}')
        self._next += 1
        self.issued.append(pid)
        return pid

    def as_record(self) -> dict:
        return {
            'policy': 'synthetic host-kernel PID allocator',
            'start_value': hex(self.start),
            'next_value': hex(self._next),
            'issued': [hex(p) for p in self.issued],
            'monotonic_within_kernel_lifetime': True,
            'reuses_values': False,
            'source': ('host policy shaped like azahar kernel/process.cpp:112 '
                       '`process->process_id = ++next_process_id;`; the value itself '
                       'is NOT a retail PID and NOT derived from the exheader'),
        }


class ProcessIdentity:
    """The synthetic identity of the one guest process this kernel carries.

    Independent provenance from ProcessState (which is parsed from the REAL
    exheader): this is a host-kernel allocation, and the record says so.
    """

    def __init__(self, pid: int, allocator: SyntheticPidAllocator,
                 assigned_at: str):
        self.pid = pid
        self.allocator = allocator
        self.assigned_at = assigned_at

    def as_record(self) -> dict:
        return {
            'pid': hex(self.pid),
            'pid_int': self.pid,
            'assigned_at': self.assigned_at,
            'provenance': ('synthetic PID allocated by THIS host guest kernel at '
                           'process creation; NOT an exheader-derived value, NOT a '
                           'retail-console PID and NOT a captured value'),
            'allocator': self.allocator.as_record(),
            'identity_reads_must_reuse_this_value': True,
            'note': ('svcGetProcessId / svcGetProcessIdOfThread are NOT implemented '
                     'this round; the value exists so the IPC CallingPid '
                     'translation and the session binding use ONE stable identity'),
        }

class TrustedCallContext:
    """The kernel's OWN sealed description of the real caller of one 0x861 call.

    Constructed only by :meth:`Kernel3DS._fs_user_registration_context` from the
    LIVE object graph (never from a request dict): the typed fs:USER entry and
    shared backend, the owned ClientSession/ServerSession pair with its typed
    ``FsUserSessionRef``, the real handle-table lookup, the kernel
    ``ProcessIdentity`` (synthetic PID) and the ``ProcessState`` parsed from the
    REAL exheader (program id), plus the running ThreadManager/primary thread.

    Every consumer re-checks object identity against the live kernel, so an
    equal-valued clone (same pid, same program id, same session id) is rejected
    instead of trusted.
    """

    __slots__ = ('kernel', 'profile', 'entry', 'backend', 'session', 'server_session',
                 'ref', 'process_identity', 'process_state', 'handles', 'manager',
                 'primary')

    def __init__(self, *, kernel, profile, entry, backend, session, server_session,
                 ref, process_identity, process_state, handles, manager, primary):
        self.kernel = kernel
        self.profile = profile
        self.entry = entry
        self.backend = backend
        self.session = session
        self.server_session = server_session
        self.ref = ref
        self.process_identity = process_identity
        self.process_state = process_state
        self.handles = handles
        self.manager = manager
        self.primary = primary

    def as_record(self) -> dict:
        state = self.process_state
        return {
            'type': 'TrustedCallContext',
            'service_name': fs_service_3ds.SERVICE_NAME,
            'profile': self.profile,
            'session_id': getattr(self.session, 'session_id', None),
            'server_session_id': getattr(self.server_session, 'session_id', None),
            'session_handle': getattr(self.session, 'handle', None),
            'ref_identity': id(self.ref),
            'session_is_the_live_handle_object': True,
            'process_identity_pid': (None if self.process_identity is None
                                     else self.process_identity.pid),
            'process_state_program_id': (None if state is None else state.program_id),
            'provenance': ('kernel ProcessIdentity (synthetic host PID) and the '
                           'ProcessState parsed from the real exheader program id; '
                           'neither value is taken from the guest request'),
            'note': ('the caller PID is resolved by the kernel (hle_ipc.cpp:203-205 '
                     'CallingPid replacement), so the request payload word is a '
                     'placeholder and never a PID'),
        }


class KernelProcessStateCallerResolver(fs_service_3ds.CallerProgramResolver):
    """The default resolver of the opt-in registration profile.

    Re-reads the trusted PID / program id from the LIVE kernel objects and
    refuses a stale or equal-valued-cloned context.  It never invents a retail
    PID, never parses the guest payload as an id and never fabricates an
    unverified firmware Result: an unknown context is a bounded refusal.
    """

    type = 'KernelProcessStateCallerResolver'

    def __init__(self) -> None:
        self.resolutions = 0
        self.last = None

    def resolve(self, context) -> dict:
        def refuse(reason: str, detail: str) -> dict:
            return {'ok': False, 'reason': reason, 'detail': detail}

        if not isinstance(context, TrustedCallContext):
            return refuse('fs_user_registration_untrusted_call_context',
                          'the resolver only accepts the kernel-built TrustedCallContext')
        kernel = context.kernel
        if (not isinstance(context.process_identity, ProcessIdentity)
                or not isinstance(context.process_state, ProcessState)):
            return refuse('fs_user_registration_untrusted_call_context',
                          'the context carries no real ProcessIdentity/ProcessState')
        if (context.process_identity is not kernel.process_identity
                or context.process_state is not kernel.process_state
                or context.handles is not kernel.handles
                or context.manager is not kernel.thread_manager
                or context.primary is not kernel.thread_state):
            return refuse('fs_user_registration_context_not_live',
                          'the caller context is not the live kernel object graph '
                          '(a replaced/cloned identity, state, handle table, manager '
                          'or thread is refused)')
        backend = kernel.fs_user_backend
        entry = kernel.service_registry.get(fs_service_3ds.SERVICE_NAME)
        if (context.backend is not backend or entry is None
                or context.entry is not entry
                or entry.transport.server_backend is not backend):
            return refuse('fs_user_registration_context_not_live',
                          'the caller context is not the live registered fs:USER backend')
        if (not backend.owns(context.session)
                or backend.handoff_refs.get(context.server_session.session_id)
                is not context.ref):
            return refuse('fs_user_registration_session_not_owned',
                          'the session/typed ref is not the live owned pair of this backend')
        if (context.session.server_session is not context.server_session
                or context.ref.server_session is not context.server_session
                or context.ref.client_session is not context.session):
            return refuse('fs_user_registration_ref_mismatch',
                          'the typed ref does not belong to this exact live pair')
        identity = kernel.process_identity
        pid = identity.pid
        if type(pid) is not int or pid < 1 or pid >= SRV_SESSION_UNBOUND_PID:
            return refuse('fs_user_registration_pid_unavailable',
                          'the kernel process identity carries no usable synthetic PID')
        if (context.session.owner_pid != pid
                or context.server_session.owner_pid != pid):
            return refuse('fs_user_registration_session_owner_mismatch',
                          'the session is not owned by this kernel process identity')
        program_id = kernel.process_state.program_id
        if type(program_id) is not int or program_id == 0:
            return refuse('fs_user_registration_program_id_unknown',
                          'the exheader-derived process state carries no program id')
        self.resolutions += 1
        self.last = {'pid': pid, 'program_id': program_id}
        return {'ok': True, 'pid': pid, 'program_id': program_id,
                'program_id_hex': hex(program_id),
                'program_id_is_u64': program_id > 0xFFFFFFFF,
                'pid_provenance': ('kernel ProcessIdentity synthetic PID allocated at '
                                   'process creation (NOT retail, NOT the guest payload)'),
                'program_id_provenance': ('kernel ProcessState.program_id parsed from '
                                          'the REAL exheader local caps (not the guest '
                                          'payload and not the PID)'),
                'trusted_pid': pid, 'caller_pid_word_is_a_placeholder': True}

    def snapshot(self) -> object:
        """This resolver's private state: the counter AND the last resolution.

        ``last`` is public (``as_record``) and is changed by a successful query, so
        the opaque snapshot must carry it too: a protected recovery then restores
        the WHOLE observable resolver state, and the public record comparison after
        the restore is a real check instead of a permanent delta.
        """
        return (id(self), self.resolutions,
                None if self.last is None else dict(self.last))

    def restore(self, snapshot) -> bool | None:
        try:
            if not (isinstance(snapshot, tuple) and len(snapshot) == 3
                    and snapshot[0] == id(self)):
                return False
            self.resolutions = snapshot[1]
            self.last = None if snapshot[2] is None else dict(snapshot[2])
        except Exception:  # noqa: BLE001 - unverifiable restore is reported unknown
            return None
        return (self.resolutions == snapshot[1]
                and self.last == snapshot[2])

    def as_record(self) -> dict:
        return {'type': self.type, 'resolutions': self.resolutions,
                'last': (None if self.last is None else dict(self.last)),
                'source': fs_service_3ds.REGISTRATION_SOURCE}


class FsUserRegistrationPlan:
    """The kernel-built, typed 0x861 plan (the ONLY shape the runner commits).

    A plain dict, or an instance whose session/ref/address/pid disagree with the
    live graph, is refused: the deferred transaction re-derives this plan from
    the live objects and compares every field before one byte is written.
    """

    __slots__ = ('command_id', 'header', 'sdk_version', 'descriptor', 'raw_payload',
                 'address', 'words', 'snapshot', 'session', 'server_session', 'entry',
                 'backend', 'ref', 'registration', 'resolver', 'context', 'expected_pid',
                 'expected_program_id')

    def __init__(self, *, command_id, header, sdk_version, descriptor, raw_payload,
                 address, words, snapshot, session, server_session, entry, backend,
                 ref, registration, resolver, context, expected_pid,
                 expected_program_id):
        self.command_id = command_id
        self.header = header
        self.sdk_version = sdk_version
        self.descriptor = descriptor
        self.raw_payload = raw_payload
        self.address = address
        self.words = tuple(words)
        self.snapshot = snapshot
        self.session = session
        self.server_session = server_session
        self.entry = entry
        self.backend = backend
        self.ref = ref
        self.registration = registration
        self.resolver = resolver
        self.context = context
        self.expected_pid = expected_pid
        #: The FROZEN kernel ``ProcessState.program_id`` read when this typed plan
        #: was built.  It is the INDEPENDENT reference the deferred transaction
        #: compares the provider's answer against, so a query that returns the
        #: right PID with another u64 id (or that mutates the source state) is
        #: refused instead of being committed as a valid mapping.
        self.expected_program_id = expected_program_id

    def as_record(self) -> dict:
        return {'type': 'FsUserRegistrationPlan',
                'command_id': hex(self.command_id), 'header': hex(self.header),
                'sdk_version_observed': hex(self.sdk_version),
                'descriptor': hex(self.descriptor),
                'raw_payload': hex(self.raw_payload),
                'raw_payload_ignored': True, 'address': hex(self.address),
                'declared_span_bytes': fs_service_3ds.INIT_SDK_DECLARED_SPAN,
                'expected_trusted_pid': self.expected_pid,
                'expected_program_id': (None if self.expected_program_id is None
                                        else hex(self.expected_program_id)),
                'typed_plan': True,
                'source': fs_service_3ds.INIT_SDK_SOURCE}


class FsUserPriorityPlan:
    """The kernel-built, typed 0x862 ``SetPriority`` plan (the ONLY shape committed).

    Every field is derived from the LIVE graph inside the SVC hook: the owned
    typed fs:USER session, the ONE shared backend, the bound priority controller
    and the sealed request words.  The deferred transaction re-derives this plan
    from the live objects and compares it before one byte or one model field is
    written.

    ``expected_priority`` is frozen HERE (from the validated request word, i.e.
    the pinned source value 0) and is INDEPENDENT of whatever the controller's
    ``apply`` later reports: the transaction compares the two, so a controller
    that writes a non-zero value (or skips the write) is caught instead of being
    trusted.
    """

    __slots__ = ('command_id', 'header', 'expected_priority', 'address', 'words',
                 'request_bytes', 'snapshot', 'session', 'server_session', 'entry',
                 'backend', 'ref', 'controller', 'context')

    def __init__(self, *, command_id, header, expected_priority, address, words,
                 request_bytes, snapshot, session, server_session, entry, backend,
                 ref, controller, context):
        self.command_id = command_id
        self.header = header
        self.expected_priority = expected_priority
        self.address = address
        self.words = tuple(words)
        self.request_bytes = bytes(request_bytes)
        self.snapshot = snapshot
        self.session = session
        self.server_session = server_session
        self.entry = entry
        self.backend = backend
        self.ref = ref
        self.controller = controller
        self.context = context

    def as_record(self) -> dict:
        return {'type': 'FsUserPriorityPlan',
                'command_id': hex(self.command_id), 'header': hex(self.header),
                'expected_priority': self.expected_priority,
                'address': hex(self.address),
                'request_hex': self.request_bytes.hex(),
                'declared_span_bytes': fs_service_3ds.SET_PRIORITY_DECLARED_SPAN,
                'request_equals_reply_bytes': True,
                'typed_plan': True,
                'shared_service_state': True,
                'source': fs_service_3ds.SET_PRIORITY_SOURCE}


SRV_PORT_MAX_SESSIONS = 64
SRV_PORT_CAPACITY_SOURCE = (
    'azahar src/core/hle/service/sm/srv.cpp:293 '
    '`SRV::SRV(Core::System&) : ServiceFramework("srv:", 64)` -> '
    'src/core/hle/service/service.cpp:141-145 '
    '`ServiceFrameworkBase::InstallAsNamedPort` -> '
    '`KernelSystem::CreatePortPair(max_sessions, "srv:")`; capacity is '
    'checked by client_port.cpp:28 `R_UNLESS(active_sessions < max_sessions, '
    'ResultMaxConnectionsReached)`. EMULATOR-DERIVED capacity, NOT a verified '
    'retail-kernel constant')

# 3dbrew Thread_Local_Storage: the IPC command buffer is TLS+0x80 and the
# buffer is 0x100 bytes (azahar src/core/hle/ipc.h:15 COMMAND_BUFFER_LENGTH =
# 0x100 / sizeof(u32) = 64 words), i.e. TLS+0x80 .. TLS+0x180.
IPC_COMMAND_BUFFER_OFFSET = 0x80
IPC_COMMAND_BUFFER_SPAN = 0x100


class SyncRequestAnswer:
    """Typed outcome of :meth:`Kernel3DS.answer_send_sync_request`.

    ``ok`` means "a reply plan exists and the session state was updated"; a
    refusal carries ``failclosed`` (the record the runner stops with) and NO
    reply plan at all.
    """

    def __init__(self, ok: bool, reason: str | None = None, detail: str = '',
                 decision: srv_ipc.Decision | None = None,
                 session: ClientSession | None = None,
                 bound_pid: int | None = None,
                 failclosed: dict | None = None):
        self.ok = ok
        self.reason = reason
        self.detail = detail
        self.decision = decision
        self.session = session
        self.bound_pid = bound_pid
        self.failclosed = failclosed
        self.notification: notification_3ds.EnablePlan | None = None
        self.service_handle: service_handles_3ds.GetServicePlan | None = None
        self.service_authorization: dict | None = None
        self.apt_lock: apt_lock_3ds.GetLockPlan | None = None
        self.apt_init = None
        # APT command 0x55 typed plan, committed by the runner's
        # apt_screen_capture_boot if (and only if) the commit verifies.
        self.apt_screen_capture = None
        # APT command E (GlanceParameter) typed plan, committed by the runner's
        # apt_glance_runner if (and only if) the commit verifies.
        self.apt_glance = None
        # APT command 0x101 (GetTargetPlatform) typed plan, committed by the
        # runner's apt_target_platform_boot OUTSIDE emu_start if (and only if)
        # the deferred transaction verifies.
        self.apt_target_platform = None
        # NDM business-command plan (host-state-only controller), committed by the
        # runner's ndm_daemons_boot outside emu_start if (and only if) it verifies.
        self.ndm_override: dict | None = None
        # Typed fs:USER InitializeWithSdkVersion (0x861) client-registration plan,
        # committed by the runner's fs_registration_boot outside emu_start if (and
        # only if) the deferred transaction verifies.
        self.fs_user_registration: FsUserRegistrationPlan | None = None
        # Typed fs:USER SetPriority (0x862) plan: the ONE shared FS-service
        # priority write, committed by the runner's fs_priority_boot outside
        # emu_start if (and only if) the deferred transaction verifies.
        self.fs_user_priority: FsUserPriorityPlan | None = None

    @classmethod
    def refuse(cls, reason: str, detail: str, **extra) -> SyncRequestAnswer:
        return cls(False, reason=reason, detail=detail,
                   failclosed={'reason': reason, 'detail': detail, **extra})


class ServerSession:
    """Server side of one real ClientSession/ServerSession pair.

    Carries its session id, the port it was created from and the owner-process
    state, so both ends of a connection stay traceable. ``accepted`` stays
    False: accepting a session is a server-port operation (svc 0x2C
    AcceptSession) that this round does not implement. ``handed_to_backend``
    records the OTHER delivery path of the reference kernel: the session was
    handed to the bound service object (the ``hle_handler`` of
    client_port.cpp:35-36), so it is NOT queued for a later accept.
    """
    _seq = itertools.count(1)

    def __init__(self, port: NamedPort, owner: dict, owner_pid: int | None = None):
        self.session_id = next(ServerSession._seq)
        self.type = 'ServerSession'
        self.port = port
        self.port_name = port.name
        self.server_port_name = port.server_port_name
        self.owner = dict(owner)
        # The identity of the process that OWNS this session, taken from the
        # kernel's own ProcessIdentity when the session was created. It is the
        # only source of a caller PID: nothing in an IPC request may supply it.
        self.owner_pid = owner_pid
        # `sessionData->pid = (u32)-1;` (Luma main.c:168) -- a freshly accepted
        # session is NOT bound to any client yet.
        self.bound_pid: int = SRV_SESSION_UNBOUND_PID
        self.pid_bindings = 0
        self.pid_binding_history: list[int] = []
        self.client_session: ClientSession | None = None
        self.accepted = False
        self.handed_to_backend = False
        self.closed = False
        self.requests_serviced = 0

    def bind_pid(self, pid: int) -> None:
        """Bind this session to a caller PID (Luma srv.c:24 `sessionData->pid=`).

        A repeated legal RegisterClient simply overwrites the same value, as
        Luma's unconditional branch does; no ACL, no privilege and no
        ProcessData/registration table is created by the binding. A closed
        session or a missing identity is refused instead of bound.
        """
        if self.closed:
            raise ValueError('cannot bind a PID to a closed session')
        if not 0 <= pid < SRV_SESSION_UNBOUND_PID:
            raise ValueError(f'{pid!r} is not a usable caller PID')
        self.bound_pid = pid
        self.pid_bindings += 1
        self.pid_binding_history.append(pid)

    @property
    def bound(self) -> bool:
        return self.bound_pid != SRV_SESSION_UNBOUND_PID

    def as_record(self) -> dict:
        return {
            'session_id': self.session_id,
            'type': self.type,
            'port_name': self.port_name,
            'server_port_name': self.server_port_name,
            'paired_client_session_id': (self.client_session.session_id
                                         if self.client_session is not None else None),
            'owner_process': dict(self.owner),
            'owner_pid': (hex(self.owner_pid) if self.owner_pid is not None
                          else None),
            'bound_pid': hex(self.bound_pid),
            'bound_pid_initial': hex(SRV_SESSION_UNBOUND_PID),
            'bound_pid_note': ('0xffffffff = not bound (Luma main.c:168); a successful '
                               'RegisterClient binds this session to its owner '
                               'process PID only -- no ACL, no privilege, no '
                               'ProcessData/registration entry'),
            'pid_bindings': self.pid_bindings,
            'pid_binding_history': [hex(p) for p in self.pid_binding_history],
            'accepted': self.accepted,
            'handed_to_backend': self.handed_to_backend,
            'pending_for_accept': (not self.handed_to_backend and not self.accepted
                                   and not self.closed),
            'closed': self.closed,
            'requests_serviced': self.requests_serviced,
        }


class ClientSession:
    """Client side of a session pair; the object a guest handle is bound to.

    The guest handle is assigned by the handle table when the session is
    registered, so a handle can never exist without this object. Closing the
    handle closes BOTH ends and releases the port's session slot (the
    ``ConnectionClosed()`` decrement of the reference implementation). No IPC
    command is answered this round, so ``requests_seen``/``replies_sent`` only
    ever record requests the run reached (a reached request stops the run).
    """
    _seq = itertools.count(1)

    def __init__(self, port: NamedPort, server_session: ServerSession, owner: dict,
                 create_pc: int | None, create_insn_count: int | None,
                 owner_pid: int | None = None):
        self.session_id = next(ClientSession._seq)
        self.type = 'ClientSession'
        # 0 is the invalid/null guest handle: the object is NOT in the handle
        # table until the table assigns a real handle, so a handle can never
        # name a session that the kernel did not register.
        self.handle: int = 0
        self.port = port
        self.port_name = port.name
        self.server_session = server_session
        self.owner = dict(owner)
        self.owner_pid = owner_pid
        self.create_pc = create_pc
        self.create_insn_count = create_insn_count
        self.closed = False
        self.requests_seen = 0
        self.replies_sent = 0

    def close(self) -> None:
        if self.closed:
            return
        self.closed = True
        self.server_session.closed = True
        self.port.connection_closed(self)

    def as_record(self) -> dict:
        return {
            'session_id': self.session_id,
            'type': self.type,
            'handle': self.handle,
            'port_name': self.port_name,
            'client_port_name': self.port.client_port_name,
            'server_session_id': self.server_session.session_id,
            'server_port_name': self.server_session.server_port_name,
            'owner_process': dict(self.owner),
            'owner_pid': (hex(self.owner_pid) if self.owner_pid is not None
                          else None),
            'server_session_bound_pid': hex(self.server_session.bound_pid),
            'create_pc': self.create_pc,
            'create_insn_count': self.create_insn_count,
            'closed': self.closed,
            'requests_seen': self.requests_seen,
            'replies_sent': self.replies_sent,
        }


class ResourceLimitQuery:
    """The typed object a SVC 0x38 query handle is bound to.

    A real host object with a real lifecycle. Each ``GetResourceLimit`` mints
    a NEW query object and a NEW guest handle, but every query references the
    SAME per-category :class:`resource_3ds.ResourceLimit` backing object
    (the reference kernel's ``ResourceLimitList`` owns that backing for the
    kernel's lifetime; a query handle is only a reference to it). Closing a
    query handle drops THAT reference (the handle table entry and the query
    object) and leaves the backing and its charges untouched: query and close
    never reserve, release or reset the Application Commit.

    The backing is not re-resolved from the process handle at query time; it
    is the one object the kernel constructed for this process's category, so a
    repeated 0x38 returns a new handle to the same backing (the reference
    kernel's ``Create`` semantics at ``svc.cpp:1200-1202``).
    """
    _seq = itertools.count(1)

    def __init__(self, backing: resource_3ds.ResourceLimit, create_pc: int,
                 create_insn_count: int):
        self.query_id = next(ResourceLimitQuery._seq)
        self.type = 'ResourceLimitQuery'
        self.handle: int = 0
        self.backing = backing
        self.category = backing.category
        self.category_name = backing.category_name
        self.create_pc = create_pc
        self.create_insn_count = create_insn_count
        self.closed = False

    def close(self) -> None:
        if self.closed:
            return
        self.closed = True
        # Deliberately does NOT touch self.backing: the per-category backing
        # object and its Commit charges survive the query close.

    def as_record(self) -> dict:
        return {
            'query_id': self.query_id,
            'type': self.type,
            'handle': self.handle,
            'category': self.category,
            'category_name': self.category_name,
            'backing_object': 'the per-category ResourceLimit owned by this kernel '
                              '(NOT a handle-table entry)',
            'backing_survives_close': True,
            'create_pc': self.create_pc,
            'create_insn_count': self.create_insn_count,
            'closed': self.closed,
        }


class SrvServerService:
    """The server-side service object bound to the ``srv:`` named port.

    Without an opted-in ``srv_protocol`` it owns ONLY connection state and
    implements NO command -- so a request on a connection must stop the run
    instead of being answered. With ``srv_protocol='register-client'`` it
    implements exactly ONE command (id 1, RegisterClient, see :mod:`srv_ipc`)
    and nothing else: ``commands_implemented`` is the authoritative list of what
    a request may receive a reply for.
    """
    type = 'SrvServerService'

    def __init__(self, srv_protocol: str = 'none') -> None:
        if srv_protocol not in SRV_PROTOCOLS:
            raise ValueError(f'unknown srv protocol {srv_protocol!r}')
        self.srv_protocol = srv_protocol
        self.service_name = SRV_PORT_NAME
        self.notification_registry: notification_3ds.ProcessRegistry | None = None
        self.connected_clients: list[int] = []
        self.handed_server_sessions: list[int] = []
        self.requests_received = 0
        self.replies_sent = 0
        self.refused_requests = 0
        self.commands_implemented: tuple = (
            (1, 2) if srv_protocol == 'app-notifications' else
            (srv_ipc.SRV_COMMAND_REGISTER_CLIENT,) if srv_protocol == 'register-client' else ())

    def client_connected(self, server_session: ServerSession) -> None:
        client = server_session.client_session
        if client is not None:
            self.connected_clients.append(client.session_id)
        self.handed_server_sessions.append(server_session.session_id)

    def client_disconnected(self, client_session: ClientSession) -> None:
        """Drop the LIVE handoff record of a closing client session."""
        if client_session.session_id in self.connected_clients:
            self.connected_clients.remove(client_session.session_id)
        server_session = client_session.server_session
        if server_session.session_id in self.handed_server_sessions:
            self.handed_server_sessions.remove(server_session.session_id)

    def as_record(self) -> dict:
        return {
            'type': self.type,
            'service_name': self.service_name,
            'pm_launch': self.notification_registry.as_record() if self.notification_registry is not None else None,
            'srv_protocol': self.srv_protocol,
            'connected_client_session_ids': list(self.connected_clients),
            'handed_server_session_ids': list(self.handed_server_sessions),
            'requests_received': self.requests_received,
            'replies_sent': self.replies_sent,
            'refused_requests': self.refused_requests,
            'commands_implemented': list(self.commands_implemented),
            'note': ('connection state plus only the explicit commands_implemented. '
                     'app-notifications adds PM-launch-sm34 metadata and command2; '
                     'Every other command must stop the run with '
                     'no reply and no fabricated error/success code. '
                     'handed_server_session_ids lists the sessions CURRENTLY handed '
                     'to this service object (client_port.cpp:35-36); the entry is '
                     'dropped when the client session closes, and being handed here '
                     'is not an accept-pending state'),
        }


class APTServerService(SrvServerService):
    """Endpoint plus optional startup lock; no other APT Module/Applet/init semantics."""
    type = 'APTServerService'

    def __init__(self, apt_lock: str = 'none', apt_init: str = 'none',
                 apt_parameters: str = 'none', apt_screen_capture: str = 'none',
                 apt_target_platform: str = 'none', target_platform_provider=None):
        super().__init__('none')
        self.application = apt_init_3ds.ApplicationFirst() if apt_init == 'application-first' else None
        self.lock = apt_lock_3ds.ServiceMutexBacking() if apt_lock == 'get-lock-attr0' else None
        self.apt_parameters = apt_parameters
        self.screen_capture_policy = apt_screen_capture
        # ONE replaceable effective-TargetPlatform provider owned by this shared
        # APT:A backend: every APTInterface session of the endpoint sees the same
        # object, and an SM GetServiceHandle / session close never re-creates it.
        # The default provider knows no value, so 0x101 stays fail-closed.
        self.target_platform_policy = (apt_target_platform
                                       if apt_target_platform in apt_target_platform_3ds.POLICIES
                                       else 'none')
        self.target_platform_provider = (
            target_platform_provider if target_platform_provider is not None
            else apt_target_platform_3ds.provider_for_policy(self.target_platform_policy))
        # APT Module shared member (Azahar recon_apt_h.h:1096-1097), one value for
        # every APTInterface session. UNKNOWN until a verified command-0x55 commit:
        # the Azahar initializer CleanThePermission=0 carries a "verify the initial
        # value" TODO and is an emulator default, NOT a hardware observation, so it
        # is never seeded here.
        self.screen_capture_post_permission: int | None = None
        self.screen_capture_commits = 0
        self.screen_capture_call_limit = 8
        commands: list[int] = []
        if self.lock is not None:
            commands.append(1)
        if self.application is not None:
            commands.append(2)
        if apt_parameters != 'none':
            commands.append(0xE)
        if apt_screen_capture != 'none':
            commands.append(0x55)
        if self.target_platform_policy != 'none':
            commands.append(0x101)
        # The authoritative list of commands this backend can actually answer.
        self.commands_implemented = tuple(commands)
        labels: dict[str, str] = {}
        if self.lock is not None:
            labels['1'] = 'GetLockHandle attr0'
        if self.application is not None:
            labels['2'] = 'Initialize first application'
        if apt_parameters != 'none':
            labels['14'] = 'GlanceParameter ApplicationFirst Wakeup subset'
        if apt_screen_capture != 'none':
            labels['85'] = 'SetScreenCapturePostPermission zero-input subset'
        if self.target_platform_policy != 'none':
            labels['257'] = 'GetTargetPlatform declared effective-target subset'
        self.known_command_labels = labels
        self.application_startup_snapshot = self.application.as_record() if self.application is not None else None
        self.lock_startup_snapshot = self.lock.as_record() if self.lock is not None else None
        self.service_name = 'APT:A'
        self.server_sessions: dict[int, ServerSession] = {}

    def client_connected(self, server_session: ServerSession) -> None:
        super().client_connected(server_session)
        self.server_sessions[server_session.session_id] = server_session

    def client_disconnected(self, client_session: ClientSession) -> None:
        super().client_disconnected(client_session)
        self.server_sessions.pop(client_session.server_session.session_id, None)

    def screen_capture_record(self) -> dict:
        """The shared APT-module permission field: explicit unknown or a known value."""
        value = self.screen_capture_post_permission
        return {
            'policy': self.screen_capture_policy,
            'module_field': 'screen_capture_post_permission',
            'owner': ('APT Module member shared by every APTInterface session '
                      '(Azahar recon_apt_h.h:1075/1096-1097); NOT per-session and NOT '
                      'ApplicationFirst/applet state'),
            'value': hex(value) if type(value) is int else None,
            'known': type(value) is int,
            'stored_type': type(value).__name__,
            'value_is_typed_int': type(value) is int,
            'commits': self.screen_capture_commits,
            'call_limit': self.screen_capture_call_limit,
            'provenance': ('unknown until a verified SetScreenCapturePostPermission (0x55) '
                           'commit assigns it; the Azahar initializer '
                           'CleanThePermission=0 has a verify-TODO and is an emulator '
                           'default, never seeded as observed state'),
        }

    def target_platform_record(self) -> dict:
        """The shared effective-target provider: what it knows and its counters."""
        provider = self.target_platform_provider
        return {'policy': self.target_platform_policy,
                'provider': provider.record(),
                'provider_identity_is_shared_backend_member': True,
                'recreated_by_session_get_or_close': False,
                'owner': ('ONE object owned by the shared APT:A backend '
                          '(APTServerService) behind every APTInterface session; '
                          'not a global map, not per-session state'),
                'source': list(apt_target_platform_3ds.SOURCES)}

    def as_record(self) -> dict:
        return {'type': self.type, 'service_name': self.service_name, 'commands_implemented': list(self.commands_implemented),
                'lock': self.lock.as_record() if self.lock is not None else None,
                'lock_startup_snapshot': self.lock_startup_snapshot,
                'application': self.application.as_record() if self.application is not None else None,
                'application_startup_snapshot': self.application_startup_snapshot,
                'known_command_labels': dict(self.known_command_labels),
                'screen_capture': self.screen_capture_record(),
                'connected_client_session_ids': list(self.connected_clients),
                'handed_server_session_ids': list(self.handed_server_sessions),
                'strong_owned_server_peers': [s.as_record() for s in self.server_sessions.values()],
                'requests_received': self.requests_received, 'replies_sent': self.replies_sent,
                'refused_requests': self.refused_requests,
                'note': ('only first Application Initialize; no launcher/font or other applets' if self.application is not None
                         else 'only explicit command subset; no Applet/launcher/init/font/notification state initialized')}


class NdmUserBackend(SrvServerService):
    """The ONE typed ``ndm:u`` backend object: registration + session lifecycle.

    Pinned source facts live in :mod:`ndm_service_3ds` (azahar
    ``ndm_u.cpp:222`` explicit 6 sessions, ``ndm_u.cpp:253-256`` +
    ``service.cpp:135-139`` one shared instance installed once, libctru
    ``ndm.c:16-26`` client).  This class carries ONLY what those sources make
    real: the session handoff list, the connection counters and the
    fail-closed business-RPC policy.  ``commands_implemented`` stays EMPTY and
    no daemon field exists, so no command can be answered and no NDM state can
    be created by an RPC.
    """
    type = 'NdmUserBackend'

    def __init__(self, daemon_policy: str = ndm_daemons_3ds.POLICY_NONE,
                 daemon_controller: ndm_daemons_3ds.DaemonController | None = None) -> None:
        super().__init__('none')
        self.service_name = ndm_service_3ds.SERVICE_NAME
        self.daemon_policy = daemon_policy
        # The ONE replaceable daemon-control interface object (future real
        # backend); the business layer never hard-codes the state-only policy.
        self.daemon_controller = (daemon_controller if daemon_controller is not None
                                  else ndm_daemons_3ds.controller_for(daemon_policy))
        if self.daemon_controller.policy != daemon_policy:
            raise ValueError('the injected daemon controller policy does not match '
                             f'{daemon_policy!r}')
        self.commands_implemented = tuple(self.daemon_controller.implemented_commands)
        # The label table is the CONTROLLER's own declaration (``command_labels``),
        # so the business layer never hard-codes a concrete backend class or
        # command id.
        self.known_command_labels = (
            {str(int(command)): str(label)
             for command, label in self.daemon_controller.command_labels}
            if self.commands_implemented else {})
        self.source_command_ids = ndm_service_3ds.SOURCE_COMMAND_IDS
        self.server_sessions: dict[int, ServerSession] = {}
        self.disconnect_count = 0
        self.session_high_water = 0
        # None for the fail-closed default; the host-state-only state object when
        # a state backend is explicitly selected.  Never lazily initialised.
        self.daemon_state = self.daemon_controller.state

    def client_connected(self, server_session: ServerSession) -> None:
        super().client_connected(server_session)
        self.server_sessions[server_session.session_id] = server_session
        self.session_high_water = max(self.session_high_water, len(self.server_sessions))

    def client_disconnected(self, client_session: ClientSession) -> None:
        super().client_disconnected(client_session)
        self.server_sessions.pop(client_session.server_session.session_id, None)
        self.disconnect_count += 1

    def owns(self, client_session: ClientSession) -> bool:
        """True only for a live pair this exact object was handed."""
        peer = client_session.server_session
        return (self.server_sessions.get(peer.session_id) is peer
                and peer.client_session is client_session and not peer.closed
                and not client_session.closed)

    def as_record(self) -> dict:
        return {
            'type': self.type,
            'service_name': self.service_name,
            'registration': dict(ndm_service_3ds.REGISTRATION),
            'max_sessions': ndm_service_3ds.MAX_SESSIONS,
            'max_sessions_source': ndm_service_3ds.MAX_SESSIONS_SOURCE,
            'commands_implemented': list(self.commands_implemented),
            'known_command_labels': dict(self.known_command_labels),
            'source_documented_command_ids': list(self.source_command_ids),
            'business_rpc': self.daemon_controller.business_rpc_record(),
            'daemon_state': self.daemon_controller.record(),
            'daemon_controller': self.daemon_controller.as_record(),
            'daemon_policy': self.daemon_policy,
            'host_state_only': True,
            'connected_client_session_ids': list(self.connected_clients),
            'handed_server_session_ids': list(self.handed_server_sessions),
            'strong_owned_server_peers': [s.as_record() for s in self.server_sessions.values()],
            'requests_received': self.requests_received,
            'replies_sent': self.replies_sent,
            'refused_requests': self.refused_requests,
            'disconnects': self.disconnect_count,
            'session_high_water': self.session_high_water,
            'note': ('session lifecycle only. Every NDM command id 0x0..0xFFFF is '
                     'refused with no reply and no Result; the three nullptr source '
                     'handlers and the alwaysSuccess stubs are never followed')
            if not self.commands_implemented else
                    ('session lifecycle + '
                     f'{list(self.commands_implemented)} host-state-only command(s) with '
                     'the exact pinned parameters only. The daemon state values are this '
                     'host model\'s own assignment; no daemon process, socket/network or '
                     'hardware state is involved'),
        }


class FsUserBackend(SrvServerService):
    """The ONE typed ``fs:USER`` backend object: registration + session lifecycle.

    Pinned source facts live in :mod:`fs_service_3ds` (azahar
    ``fs_user.cpp:1799-1800`` explicit 30 sessions + ``fs_user.h:45/57``
    ``ServiceFramework<FS_USER, ClientSlot>``, ``fs_user.cpp:1941-1943``
    ``make_shared<FS_USER>(system)->InstallAsService`` and
    ``service.cpp:135-139``; the ONE instance is shared by every session).
    This class carries ONLY what those sources make real: the session handoff
    list, the typed :class:`fs_service_3ds.FsUserSessionRef` per live pair, the
    connection counters and two replaceable seams that belong to THIS shared
    object:

      * ``fs_user_handler`` -- the business-RPC seam; the default
        :class:`fs_service_3ds.FailClosedFsUserHandler` refuses every command;
      * ``filesystem_session_backend`` -- the future Initialize/read-only
        archive/RomFS point, unimplemented here (no host path is mapped).

    ``commands_implemented`` comes from the handler and is EMPTY by default, so
    no command can be answered.  The per-session ``ClientSlot.program_id`` and
    the FS ``initialized``/SDK/archive state stay ``None`` (explicit unknown):
    nothing is bound from the guest, no PID is bound and no FS state is seeded.
    """
    type = 'FsUserBackend'

    def __init__(self, handler: fs_service_3ds.FsUserCommandHandler | None = None,
                 filesystem_backend=None, registration_backend=None,
                 priority_controller=None) -> None:
        super().__init__('none')
        self.service_name = fs_service_3ds.SERVICE_NAME
        # The ONE replaceable business seam of this shared backend.
        self.fs_user_handler = fs_service_3ds.handler_for(handler)
        # The ONE replaceable client-registration seam of the same shared backend
        # (InitializeWithSdkVersion): fail-closed unless explicitly injected.
        self.registration_backend = fs_service_3ds.registration_for(registration_backend)
        self.commands_implemented = tuple(self.fs_user_handler.commands_implemented)
        self.known_command_labels = {str(int(command)): str(label)
                                     for command, label in self.fs_user_handler.command_labels}
        # The future FS backend point (read-only archive / RomFS): owned here,
        # never mapped to a host path or opened in this round.
        self.filesystem_session_backend = (
            filesystem_backend if filesystem_backend is not None
            else fs_service_3ds.FilesystemSessionBackend())
        self.server_sessions: dict[int, ServerSession] = {}
        # The typed lifecycle object of every live pair (its own class, NOT a
        # field-for-field copy of the ndm:u backend state).
        self.handoff_refs: dict[int, fs_service_3ds.FsUserSessionRef] = {}
        self.disconnect_count = 0
        self.session_high_water = 0
        # Real received/completed split: a received request is NOT a completion.
        self.rpc_received = 0
        self.handler_calls = 0
        self.handler_errors = 0
        self.pid_bindings = 0
        self.program_id_bindings = 0
        # The FS SERVICE-object priority of azahar fs_user.h:770 (`u32 priority =
        # -1` on the ONE FS_USER object, shared by every ClientSlot/session).  The
        # model starts at an explicit UNKNOWN None: the source constructor's
        # 0xFFFFFFFF sentinel is never observed guest state, so it is NOT adopted
        # and 0 is never seeded.  The ONE replaceable priority seam of this same
        # shared object writes it from ``None`` to the accepted u32 zero.
        self.fs_user_priority: int | None = fs_service_3ds.SET_PRIORITY_INITIAL
        self.priority_writes = 0
        self.priority_controller = fs_service_3ds.priority_for(priority_controller)
        # Operator/backend-time binding: the controller may only ever write THIS
        # shared service object, and a record/prepare call before a successful
        # bind can never reach a live field (``available`` stays False).
        self.priority_controller.bind(self)

    def client_connected(self, server_session: ServerSession) -> None:
        super().client_connected(server_session)
        self.server_sessions[server_session.session_id] = server_session
        self.handoff_refs[server_session.session_id] = fs_service_3ds.FsUserSessionRef(
            server_session, self.service_name)
        self.session_high_water = max(self.session_high_water, len(self.server_sessions))

    def client_disconnected(self, client_session: ClientSession) -> None:
        super().client_disconnected(client_session)
        session_id = client_session.server_session.session_id
        self.server_sessions.pop(session_id, None)
        self.handoff_refs.pop(session_id, None)
        self.disconnect_count += 1

    def owns(self, client_session: ClientSession) -> bool:
        """True only for a live pair this exact object was handed."""
        peer = client_session.server_session
        return (self.server_sessions.get(peer.session_id) is peer
                and peer.client_session is client_session and not peer.closed
                and not client_session.closed)

    def ref_for(self, client_session: ClientSession) -> fs_service_3ds.FsUserSessionRef | None:
        """The typed lifecycle reference of this pair (None if not owned)."""
        if not self.owns(client_session):
            return None
        return self.handoff_refs.get(client_session.server_session.session_id)

    #: The observable "known fields" of one typed FS ref: exactly the values a
    #: handler contract violation could try to write before refusing.
    REF_FIELDS = ('program_id', 'initialized', 'archives', 'sdk_version', 'bound_pid')

    def mutable_state(self) -> dict:
        """Snapshot the REAL mutable members a handler could touch (identities)."""
        refs = self.handoff_refs
        return {
            'handler': self.fs_user_handler,
            'registration': self.registration_backend,
            'resolver': getattr(self.registration_backend, 'resolver', None),
            'filesystem': self.filesystem_session_backend,
            'priority': self.priority_controller,
            'priority_value': self.fs_user_priority,
            'priority_writes': self.priority_writes,
            'commands': tuple(self.commands_implemented),
            'labels': tuple(sorted(self.known_command_labels.items())),
            'refs_map': refs,
            'refs_contents': dict(refs),
            'ref_fields': {session_id: (ref, tuple(getattr(ref, field, None)
                                                  for field in self.REF_FIELDS))
                           for session_id, ref in refs.items()},
            'sessions_map': self.server_sessions,
            'sessions_contents': dict(self.server_sessions),
            'handed_obj': self.handed_server_sessions,
            'handed': tuple(self.handed_server_sessions),
            'connected_obj': self.connected_clients,
            'connected': tuple(self.connected_clients),
        }

    @classmethod
    def same_mutable_state(cls, before, after) -> bool:
        """Identity for objects/containers, equality for the recorded known fields."""
        return (before['handler'] is after['handler']
                and before['registration'] is after['registration']
                and before['resolver'] is after['resolver']
                and before['filesystem'] is after['filesystem']
                and before['priority'] is after['priority']
                and before['priority_value'] == after['priority_value']
                and before['priority_writes'] == after['priority_writes']
                and before['commands'] == after['commands']
                and before['labels'] == after['labels']
                and before['refs_map'] is after['refs_map']
                and before['sessions_map'] is after['sessions_map']
                and before['handed_obj'] is after['handed_obj']
                and before['connected_obj'] is after['connected_obj']
                and before['refs_contents'] == after['refs_contents']
                and before['sessions_contents'] == after['sessions_contents']
                and before['handed'] == after['handed']
                and before['connected'] == after['connected']
                and before['ref_fields'] == after['ref_fields'])

    def restore_mutable_state(self, before) -> bool | None:
        """Put every captured member back and VERIFY it; True/False, never a claim.

        A handler that violates the readonly contract may have replaced the
        handler/backends/maps or written the known ref fields; every slot is
        restored by identity and the result is re-read (not assumed).
        """
        try:
            self.fs_user_handler = before['handler']
            self.registration_backend = before['registration']
            if before['resolver'] is not None:
                self.registration_backend.resolver = before['resolver']
            self.filesystem_session_backend = before['filesystem']
            self.priority_controller = before['priority']
            self.fs_user_priority = before['priority_value']
            self.priority_writes = before['priority_writes']
            self.commands_implemented = before['commands']
            self.known_command_labels = dict(before['labels'])
            self.handoff_refs = before['refs_map']
            self.handoff_refs.clear()
            self.handoff_refs.update(before['refs_contents'])
            self.server_sessions = before['sessions_map']
            self.server_sessions.clear()
            self.server_sessions.update(before['sessions_contents'])
            self.handed_server_sessions = before['handed_obj']
            self.handed_server_sessions[:] = before['handed']
            self.connected_clients = before['connected_obj']
            self.connected_clients[:] = before['connected']
            for ref, values in before['ref_fields'].values():
                for field, value in zip(self.REF_FIELDS, values):
                    setattr(ref, field, value)
        except Exception:  # noqa: BLE001 - an unverifiable restore is reported as unknown
            return None
        try:
            return self.same_mutable_state(before, self.mutable_state())
        except Exception:  # noqa: BLE001
            return None

    def prepare_rpc(self, snapshot) -> dict:
        """Ask the injected handler under a REAL readonly boundary.

        The received counter is charged here (a received request is NOT a
        completion).  The handler contract is read-only, so the observable
        members are snapshotted first and re-read afterwards:

        * a raising handler, an illegal decision and any state mutation are
          HOST INTERNAL defects: they are returned with ``internal_error=True``
          and never become an ordinary guest/platform refusal;
        * every mutation is restored (or reported as unconfirmed ``None``) and
          the restored state is verified, never claimed;
        * error text is bounded with the accepted 400-JSON-byte helper and a
          hostile ``__str__`` is never called.
        """
        self.rpc_received = self.rpc_received + 1
        self.handler_calls = self.handler_calls + 1
        command = (snapshot.header.value >> 16
                   if snapshot is not None and snapshot.header.known
                   and type(snapshot.header.value) is int else None)
        before = self.mutable_state()
        raised = None
        try:
            raw = self.fs_user_handler.prepare(snapshot)
        except Exception as error:  # noqa: BLE001 - contained, then judged below
            raised = error
            raw = None
        after = self.mutable_state()
        mutated = not self.same_mutable_state(before, after)
        restored: bool | None = None
        if mutated:
            restored = self.restore_mutable_state(before)
        if raised is not None:
            self.handler_errors = self.handler_errors + 1
            return {'ok': False, 'internal_error': True,
                    'reason': 'fs_user_handler_error',
                    'detail': fs_service_3ds.record_bound.bounded_text(
                        'the injected FsUserCommandHandler raised; no reply, no Result '
                        'and no state change is claimed'),
                    'error': fs_service_3ds.safe_error_fields(raised),
                    'state_mutated': mutated, 'state_restored': restored,
                    'command_id': command, 'reply_sent': False,
                    'result_code_fabricated': False}
        if mutated:
            self.handler_errors = self.handler_errors + 1
            return {'ok': False, 'internal_error': True,
                    'reason': 'fs_user_handler_contract_violation',
                    'detail': fs_service_3ds.record_bound.bounded_text(
                        'the injected FsUserCommandHandler changed host state while it is '
                        'contracted to be read-only; the captured state was restored (or '
                        'its restoration could not be confirmed) and no guest reply/Result '
                        'is written'),
                    'state_mutated': True, 'state_restored': restored,
                    'command_id': command, 'reply_sent': False,
                    'result_code_fabricated': False}
        decision = fs_service_3ds.normalize_decision(raw)
        if not decision['valid']:
            self.handler_errors = self.handler_errors + 1
            return {'ok': False, 'internal_error': True,
                    'reason': decision['reason'], 'detail': decision['detail'],
                    'invalid_decision': {'raw_type': decision.get('raw_type')},
                    'state_mutated': False, 'state_restored': None,
                    'command_id': command, 'reply_sent': False,
                    'result_code_fabricated': False}
        return decision

    def as_record(self) -> dict:
        return {
            'type': self.type,
            'service_name': self.service_name,
            'registration': dict(fs_service_3ds.REGISTRATION),
            'max_sessions': fs_service_3ds.MAX_SESSIONS,
            'max_sessions_source': fs_service_3ds.MAX_SESSIONS_SOURCE,
            'commands_implemented': list(self.commands_implemented),
            'known_command_labels': dict(self.known_command_labels),
            'handler': fs_service_3ds.handler_record(self.fs_user_handler),
            'registration_backend': fs_service_3ds.registration_record(
                self.registration_backend),
            'filesystem_session_backend': self.filesystem_session_backend.as_record(),
            'session_state': dict(fs_service_3ds.SESSION_STATE),
            'business_rpc': dict(fs_service_3ds.BUSINESS_RPC),
            'connected_client_session_ids': list(self.connected_clients),
            'handed_server_session_ids': list(self.handed_server_sessions),
            'strong_owned_server_peers': [s.as_record() for s in self.server_sessions.values()],
            'typed_session_refs': [ref.as_record() for ref in self.handoff_refs.values()],
            'requests_received': self.requests_received,
            'replies_sent': self.replies_sent,
            'refused_requests': self.refused_requests,
            'rpc_received': self.rpc_received,
            'handler_calls': self.handler_calls,
            'handler_errors': self.handler_errors,
            'disconnects': self.disconnect_count,
            'session_high_water': self.session_high_water,
            'pid_bindings': self.pid_bindings,
            'program_id_bindings': self.program_id_bindings,
            'program_id': None,
            'program_id_provenance': ('ClientSlot.program_id (azahar fs_user.h:45) is NOT '
                                      'bound by GetServiceHandle: no guest handle, no PID '
                                      'and no FSInitialize may supply it, so it stays '
                                      'explicitly unknown'),
            'initialized': None,
            'note': ('registration + session lifecycle only. Every fs:USER command id '
                     '0x0..0xFFFF is refused with no reply and no Result; no '
                     'Initialize, archive, RomFS mount, file I/O or SDK version exists'),
        }


class NamedPort:
    """A registered named port: the client_port + server_port pair of the
    reference kernel, bound to one real server-side service object.

    A port with no bound server object refuses to connect -- it never creates
    a session no server owns. ``active_sessions``/``pending_sessions``/
    ``sessions`` are the real capacity and lifecycle state; ``rollback()``
    undoes a connection whose handle allocation failed, so a refused connect
    leaves no open orphan behind.

    ``pending_sessions`` means "created but NOT yet delivered to a server-side
    owner, waiting for AcceptSession" (client_port.cpp:37-39). It is not a
    synonym for "the service has no command implemented yet": a port with a
    bound service object hands every session to that object, so a successful
    connect leaves ``pending_sessions`` EMPTY.
    """

    def __init__(self, name: str, max_sessions: int, max_sessions_source: str,
                 server_backend: SrvServerService, create_pc: int | None = None,
                 create_insn_count: int | None = None):
        self.name = name
        self.client_port_name = name + '_Client'
        self.server_port_name = name + '_Server'
        self.max_sessions = max_sessions
        self.max_sessions_source = max_sessions_source
        self.active_sessions = 0
        self.total_connections = 0
        self.refused_connections = 0
        self.rollbacks = 0
        self.sessions: list[tuple[ClientSession, ServerSession]] = []
        self.pending_sessions: list[ServerSession] = []
        self.server_backend = server_backend
        # None: registered by THIS host guest kernel at setup, not by a guest
        # SVC (the real process gets its ports from the firmware's own
        # service registration, which was never captured).
        self.create_pc = create_pc
        self.create_insn_count = create_insn_count

    @property
    def open_sessions(self) -> int:
        return sum(1 for c, _ in self.sessions if not c.closed)

    def connect(self, owner: dict, create_pc: int | None,
                create_insn_count: int | None,
                owner_pid: int | None = None) -> dict:
        """Create one real session pair, or report why it is refused.

        ``owner_pid`` is this kernel's own process identity for the connecting
        process; it is stored on both session ends and is the ONLY source a
        later IPC CallingPid translation may use.
        """
        if self.server_backend is None:
            self.refused_connections += 1
            return {'ok': False, 'reason': 'no_server_backend',
                    'detail': ('this named port has no server-side service object '
                               'bound; refusing to create a session nobody owns')}
        if self.active_sessions >= self.max_sessions:
            self.refused_connections += 1
            return {'ok': False, 'reason': 'max_connections_reached',
                    'detail': (f'{self.active_sessions} active sessions at the port '
                               f'capacity of {self.max_sessions} (", "'
                               'client_port.cpp:28); no Result code is guessed')}
        server = ServerSession(self, owner, owner_pid)
        client = ClientSession(self, server, owner, create_pc, create_insn_count,
                               owner_pid)
        server.client_session = client
        self.active_sessions += 1
        self.total_connections += 1
        self.sessions.append((client, server))
        # Reference (azahar src/core/hle/kernel/client_port.cpp:35-39):
        #     if (server_port->hle_handler)
        #         server_port->hle_handler->ClientConnected(server);
        #     else
        #         server_port->pending_sessions.push_back(server);
        # This port HAS a bound service object (the hle_handler analog), so the
        # session is handed off and must NOT also sit in the accept-pending
        # queue. "No command is implemented yet" is a property of the service,
        # not a pending accept: the queue is only for sessions nobody owns yet,
        # and connect() above refuses a port with no backend
        # (reason 'no_server_backend'), so that branch cannot occur here.
        server.handed_to_backend = True
        self.server_backend.client_connected(server)
        return {'ok': True, 'client': client, 'server': server}

    def connection_closed(self, client: ClientSession) -> None:
        """Release the session slot of a closing client session."""
        if self.active_sessions > 0:
            self.active_sessions -= 1
        self.pending_sessions = [s for s in self.pending_sessions
                                 if s.client_session is not client]
        if self.server_backend is not None:
            self.server_backend.client_disconnected(client)

    def rollback(self, conn: dict) -> None:
        """Undo a connection whose guest handle could not be allocated.

        Everything the connection created is removed again (both session ends,
        the handoff record and the capacity slot), so a failed allocation
        cannot leave an orphaned open session.
        """
        client: ClientSession = conn['client']
        server: ServerSession = conn['server']
        client.closed = True
        server.closed = True
        self.sessions = [p for p in self.sessions if p[0] is not client]
        self.connection_closed(client)
        if self.total_connections > 0:
            self.total_connections -= 1
        self.rollbacks += 1

    def as_record(self) -> dict:
        return {
            'name': self.name,
            'client_port_name': self.client_port_name,
            'server_port_name': self.server_port_name,
            'registered_by': ('this host guest kernel at setup (not by a guest SVC; '
                              'the real firmware-side registration was never captured)'
                              if self.create_pc is None else 'guest SVC'),
            'max_sessions': self.max_sessions,
            'max_sessions_source': self.max_sessions_source,
            'active_sessions': self.active_sessions,
            'open_sessions': self.open_sessions,
            'total_connections': self.total_connections,
            'refused_connections': self.refused_connections,
            'rollbacks': self.rollbacks,
            'pending_session_ids': [s.session_id for s in self.pending_sessions],
            'pending_sessions_note': ('sessions created but NOT delivered to a '
                                      'server-side owner (client_port.cpp:37-39). A '
                                      'port with a bound service object hands every '
                                      'connect to it, so this stays EMPTY'),
            'sessions': [{'client': c.as_record(), 'server': s.as_record()}
                         for c, s in self.sessions],
            'server_backend': (self.server_backend.as_record()
                               if self.server_backend is not None else None),
            'note': ('session capacity/lifecycle semantics follow client_port.cpp:25-51 '
                     'of the reference emulator kernel; the capacity value is '
                     'emulator-derived, not retail-verified'),
        }


class ThreadRef:
    """A guest handle reference to the EXISTING current ThreadState.

    Azahar handle_table.cpp:58-86 Duplicate=GetGeneric+Create. This entry
    owns a strong Python reference while open; close drops only that reference,
    never exits a thread or frees TLS. Kernel3DS.thread_state is the independent
    strong owner. Host handle counts are not retail object refcounts.
    """
    def __init__(self, backing: ThreadState, source_handle: int, pc: int, count: int):
        self.type = 'ThreadRef'
        self.handle = 0
        self.backing: ThreadState | None = backing
        self.source_handle = source_handle
        self.create_pc = pc
        self.create_insn_count = count
        self.closed = False
        self.identity = {'thread_id': backing.thread_id, 'tls_base': backing.slot_base,
                         'backing_owner': 'Kernel3DS.thread_state (existing object, not a clone)'}

    def close(self) -> None:
        self.closed = True
        self.backing = None  # drop ONLY this guest-handle reference

    def as_record(self) -> dict:
        return {'type': self.type, 'handle': self.handle, 'source_handle': self.source_handle,
                'create_pc': self.create_pc, 'create_insn_count': self.create_insn_count,
                'closed': self.closed, 'holds_backing_reference': self.backing is not None,
                'backing_identity': dict(self.identity),
                'lifecycle': 'close drops this handle ref, not the kernel current-thread owner/TLS'}


KernelHandleObject = (AddressArbiter | ClientSession | ResourceLimitQuery | ThreadRef
                      | mutex_3ds.MutexRef | notification_3ds.SemaphoreRef | apt_lock_3ds.ServiceMutexRef
                      | apt_init_3ds.ServiceEventRef | event_3ds.EventRef)


class HandleTable:
    """Maintains records of actually-allocated kernel objects.

    Each record is a real host object -- an ``AddressArbiter`` or a
    ``ClientSession`` -- with a unique guest handle, a creation point and a
    lifecycle. Handles are process-local identifiers (not real 3DS/Vita kernel
    handles). ``lookup()`` of an unknown or already-closed handle returns
    ``None`` -- it never returns an arbitrary object. Exhausting the capacity
    raises ``KernelLimitExceeded`` (fail closed, no guessed Result), and the
    caller that created the object behind the handle must roll it back.
    """

    KINDS = ('AddressArbiter', 'ClientSession', 'ResourceLimitQuery', 'ThreadRef', 'Mutex', 'SemaphoreRef', 'ServiceMutexRef', 'ServiceEventRef', 'ApplicationEventRef')

    def __init__(self, capacity: int = 0x100):
        self.capacity = capacity
        self.objects: dict[int, KernelHandleObject] = {}
        self._next_handle = 1
        self.created = 0
        self.closed = 0

    @property
    def open_count(self) -> int:
        return self.created - self.closed

    def allocate(self, kind: str, create_pc: int, create_insn_count: int,
                 session: ClientSession | ResourceLimitQuery | ThreadRef | mutex_3ds.MutexRef | notification_3ds.SemaphoreRef | apt_lock_3ds.ServiceMutexRef | apt_init_3ds.ServiceEventRef | event_3ds.EventRef | None = None,
                 arbiter_owner: dict | None = None
                 ) -> KernelHandleObject:
        """Bind the next guest handle to a real object of ``kind``.

        ``AddressArbiter`` is constructed here; a ``ClientSession`` or a
        ``ResourceLimitQuery`` must be passed in, because the object (and, for
        a session, the port's capacity slot) is created before the handle
        exists and must be rollable back if this allocation fails.
        """
        if self.open_count >= self.capacity:
            raise KernelLimitExceeded(
                f'handle table full: {self.open_count} open objects at capacity {self.capacity}')
        handle = self._next_handle
        if kind == 'AddressArbiter':
            obj: KernelHandleObject = AddressArbiter(
                handle, create_pc, create_insn_count, arbiter_owner)
        elif kind == 'ClientSession':
            if session is None:
                raise ValueError('a ClientSession handle requires the session object')
            obj = session
            obj.handle = handle
        elif kind == 'ApplicationEventRef':
            if (not isinstance(session, event_3ds.EventRef) or session.closed or session.backing is None
                    or session.backing.destroyed):
                raise ValueError('ApplicationEventRef requires a live application backing')
            if not 0 < handle <= 0xFFFFFFFF or handle in (CUR_THREAD_HANDLE, CUR_PROCESS_HANDLE) or handle in self.objects:
                raise KernelLimitExceeded('opaque u32 handle namespace exhausted')
            obj = session
            obj.handle = handle
            session.backing.guest_refs += 1
        elif kind == 'ServiceEventRef':
            if (not isinstance(session, apt_init_3ds.ServiceEventRef) or session.closed or session.backing is None
                    or not session.backing.service_owned or session.backing.destroyed):
                raise ValueError('ServiceEventRef requires a live service-owned backing')
            if not 0 < handle <= 0xFFFFFFFF or handle in (CUR_THREAD_HANDLE, CUR_PROCESS_HANDLE):
                raise KernelLimitExceeded('opaque u32 handle namespace exhausted')
            obj = session
            obj.handle = handle
            session.backing.guest_refs += 1
        elif kind == 'ServiceMutexRef':
            if (not isinstance(session, apt_lock_3ds.ServiceMutexRef) or session.closed or session.backing is None
                    or not session.backing.service_owned or session.backing.destroyed):
                raise ValueError('ServiceMutexRef requires a live service-owned backing')
            if not 0 < handle <= 0xFFFFFFFF or handle in (CUR_THREAD_HANDLE, CUR_PROCESS_HANDLE):
                raise KernelLimitExceeded('opaque u32 handle namespace exhausted')
            obj = session
            obj.handle = handle
            session.backing.guest_refs += 1
        elif kind == 'SemaphoreRef':
            if not isinstance(session, notification_3ds.SemaphoreRef) or session.closed or session.backing is None:
                raise ValueError('SemaphoreRef requires an open typed reference')
            if not 0 < handle <= 0xFFFFFFFF or handle in (CUR_THREAD_HANDLE, CUR_PROCESS_HANDLE):
                raise KernelLimitExceeded('opaque u32 handle namespace exhausted')
            if not session.backing.service_owned:
                raise ValueError('notification semaphore must retain service owner')
            obj = session
            obj.handle = handle
            session.backing.guest_refs += 1
        elif kind == 'Mutex':
            if not isinstance(session, mutex_3ds.MutexRef) or session.closed or session.backing is None:
                raise ValueError('Mutex allocation requires an open typed reference')
            if not 0 < handle <= 0xFFFFFFFF or handle in (CUR_THREAD_HANDLE, CUR_PROCESS_HANDLE):
                raise KernelLimitExceeded('opaque u32 handle namespace exhausted')
            if session.backing.destroyed:
                raise ValueError('destroyed Mutex backing')
            obj = session
            obj.handle = handle
            session.backing.guest_refs += 1
        elif kind == 'ThreadRef':
            if not isinstance(session, ThreadRef) or session.closed or session.backing is None:
                raise ValueError('ThreadRef allocation requires an open typed reference')
            if not 0 < handle <= 0xFFFFFFFF or handle in (CUR_THREAD_HANDLE, CUR_PROCESS_HANDLE):
                raise KernelLimitExceeded('opaque u32 handle namespace exhausted')
            obj = session
            obj.handle = handle
        elif kind == 'ResourceLimitQuery':
            if session is None:
                raise ValueError('a ResourceLimitQuery handle requires the query object')
            if not isinstance(session, ResourceLimitQuery):
                raise ValueError('a ResourceLimitQuery handle requires a ResourceLimitQuery object')
            obj = session
            obj.handle = handle
        else:
            raise ValueError(f'unknown handle object kind {kind!r}; known: {self.KINDS}')
        if obj.type != kind:
            # Guard against a type drift between the caller and the object class.
            raise ValueError(f'allocated object type {obj.type!r} != requested {kind!r}')
        self._next_handle = handle + 1
        self.objects[handle] = obj
        self.created += 1
        return obj

    def lookup(self, handle: int) -> KernelHandleObject | None:
        obj = self.objects.get(handle)
        if obj is None or obj.closed:
            return None
        return obj

    def close(self, handle: int) -> KernelHandleObject:
        obj = self.objects.get(handle)
        if obj is None or obj.closed:
            raise KeyError(f'close of unknown or already-closed handle {handle}')
        obj.close()
        self.closed += 1
        return obj

    def as_record(self) -> dict:
        return {
            'capacity': self.capacity,
            'created': self.created,
            'closed': self.closed,
            'open': self.open_count,
            'next_handle': self._next_handle,
            'objects': [o.as_record() for o in self.objects.values()],
        }


# Per 3dbrew Thread_Local_Storage: each thread gets a 0x200-byte block from a
# per-process KThreadLocalPage (one 0x1000 page = 8 blocks). The block base VA
# is chosen by the kernel from process memory; it is NOT a fixed real-hardware
# address. Offsets 0x00-0x40 are undefined/application-use, 0x80-0x180 the IPC
# command buffer, 0x180-0x200 the static buffer -- none of which this host
# kernel pre-initializes: a byte is "initialized" ONLY if the guest wrote it.
TLS_SLOT_SIZE = 0x200
TLS_PAGE_SLOTS = 8
TLS_PAGE_SIZE = TLS_SLOT_SIZE * TLS_PAGE_SLOTS  # 0x1000

# The page this simulated guest kernel would hand out for the main thread's TLS
# page. It is a host-chosen free VA, documented as such in the report; it is
# never claimed to be the real 3DS TLS base of any captured hardware.
TLS_DEFAULT_PAGE_BASE = 0x1ff82000

# Guest-kernel FP launch policies (opt-in). This is the HOST guest-kernel's
# launch policy for the original .code, NOT a captured real-3DS state: no
# real CPACR/FPEXC/FPSCR values at main-thread entry were captured. 'none'
# keeps the baseline (every VFP/CP10/CP11 use is a fail-closed stop);
# 'kernel-enabled-vfp' licenses CP10/CP11 full access and sets FPEXC.EN while
# preserving every other CPACR/FPEXC bit, and leaves FPSCR at the backend reset
# value -- the original guest's own `vmsr fpscr,r0` is the only writer of
# FPSCR (no host pre-write of 0x03000000 and no libctru state init).
FP_CONTEXTS = ('none', 'kernel-enabled-vfp')
FP_CONTEXT_POLICY = {
    'none': ('no VFP/CP10/CP11 access is licensed; an original VFP access is '
             'the baseline fail-closed stop'),
    'kernel-enabled-vfp': (
        'host guest-kernel launch policy, NOT a real-3DS capture: CP10/CP11 full '
        'access in CPACR (p15,0,c1,c0,2 bits 20..23) with all other CPACR bits '
        'preserved, plus FPEXC.EN (bit 30) with all other FPEXC bits preserved; '
        'FPSCR is left at the backend reset value and is written only by the '
        'original guest VMSR instruction'),
}


# ---------------------------------------------------------------------------
# Process layout from the REAL exheader (opt-in --process-context ctr-exheader).
#
# Authority used here (source-verified, re-derived independently by the parent):
#  * The ARM11 kernel-capability block is 28 u32 descriptors at exheader offset
#    0x370 (azahar ncch_container.h:200-204 `ExHeader_ARM11_KernelCaps
#    { NUM_DESCRIPTORS = 28; u32_le descriptors[28]; ... }`, the half block that
#    follows arm11_system_local_caps; the header is statically 0x800 bytes).
#  * Process::ParseKernelCaps (azahar core/hle/kernel/process.cpp:138-199):
#    type = descriptor >> 20, the kernel-release branch is
#    (type & 0xFE0) == 0xFC0 and kernel_version = descriptor & 0xFFFF.
#  * Process::GetLinearHeapAreaAddress (process.cpp:291-294):
#    kernel_version < 0x22C -> Memory::LINEAR_HEAP_VADDR (0x14000000), else
#    Memory::NEW_LINEAR_HEAP_VADDR (0x30000000) (mem.h).
#  * SVC 0x2B GetProcessInfo type 20 = LINEAR_BASE_ADDR_OFFSET
#    (azahar svc.cpp:207 and :1975-1977):
#        *out = Memory::FCRAM_PADDR - process->GetLinearHeapAreaAddress();
#    both operands are u32 (common_types.h `typedef u32 VAddr/PAddr`), so the
#    subtraction WRAPS in 32 bits and the u32 result is then zero-extended into
#    the s64 output. R1 = low word, R2 = high word (svcwrap SetParam).
#  * the main-thread stack is HeapAllocate(HEAP_VADDR_END - stack_size,
#    stack_size, ReadWrite, Locked) (process.cpp:247-248) with
#    HEAP_VADDR_END = HEAP_VADDR + HEAP_SIZE = 0x10000000 (mem.h:202-204).
#
# This is an EMULATED profile derived from the sample's own exheader, NOT a
# real-hardware capture: the exheader declares the kernel capability set the
# title asks for, not the firmware that ends up running it, so kernel_version
# is never mapped to a retail system version here. The type-20 HIGH word is the
# azahar implementation's value; 3dbrew documents only the low u32, so no
# real-kernel upper word is claimed.
EXHEADER_SIZE = 0x400
EXHEADER_STACK_SIZE_OFFSET = 0x1C
EXHEADER_KERNEL_CAPS_OFFSET = 0x370
EXHEADER_KERNEL_CAPS_COUNT = 28
KERNEL_RELEASE_TYPE_MASK = 0xFE0
KERNEL_RELEASE_TYPE_VALUE = 0xFC0
# ParseKernelCaps "Misc. flags" descriptor (process.cpp:165-167):
# type = descriptor >> 20; (type & 0xFF8) == 0xFF0; flags = descriptor &
# 0xFFFF with the default memory region in flags bits [8:11]
# (process.h:50-51 BitField<8, 4, MemoryRegion>).
MISC_TYPE_MASK = 0xFF8
MISC_TYPE_VALUE = 0xFF0
# azahar kernel.h:87-91 `enum class MemoryRegion : u16`.
MEMORY_REGION_APPLICATION = 1
MEMORY_REGION_SYSTEM = 2
MEMORY_REGION_BASE = 3
MEMORY_REGION_NAMES = {
    MEMORY_REGION_APPLICATION: 'APPLICATION',
    MEMORY_REGION_SYSTEM: 'SYSTEM',
    MEMORY_REGION_BASE: 'BASE',
}
LINEAR_HEAP_VADDR_LEGACY = 0x14000000
LINEAR_HEAP_VADDR_NEW = 0x30000000
LINEAR_HEAP_SWITCH_KERNEL_VERSION = 0x22C
FCRAM_PADDR = 0x20000000
HEAP_VADDR = 0x08000000
HEAP_SIZE = 0x08000000
HEAP_VADDR_END = HEAP_VADDR + HEAP_SIZE

# libctru `include/3ds/svc.h:10`: the pseudo handle naming the current process.
# It is NOT a handle-table entry and must never be confused with this kernel's
# AddressArbiter handles (1, 2, ... of HandleTable).
CUR_PROCESS_HANDLE = 0xFFFF8001
# libctru `include/3ds/svc.h:133` `#define CUR_THREAD_HANDLE 0xFFFF8000`: the
# pseudo handle naming the CURRENT THREAD. It is not a HandleTable entry either
# (azahar handle_table.cpp:81-85 resolves it to the current thread object) and
# must never be confused with CUR_PROCESS_HANDLE above.
CUR_THREAD_HANDLE = 0xFFFF8000
# azahar svc.cpp:207 `LINEAR_BASE_ADDR_OFFSET = 20` -- the only GetProcessInfo
# type this round implements.
PROCESS_INFO_TYPE_LINEAR_BASE_ADDR_OFFSET = 20


class ProcessStateError(Exception):
    """The exheader does not declare a usable process layout (missing or
    conflicting kernel-release descriptor, implausible stack size). Fail
    closed: no kernel version, linear base or stack placement is guessed."""


class ProcessState:
    """The process layout declared by the REAL exheader of this title.

    Built from the exheader's ARM11 kernel-capability descriptors (the kernel
    release descriptor gives ``kernel_version``) and its declared
    ``stack_size``. Everything derived here is recorded with its rule and
    source; nothing is inferred from the running firmware, which was never
    captured.
    """

    def __init__(self, raw_descriptor: int, descriptor_index: int,
                 stack_size: int,
                 misc_descriptor: dict | None = None):
        self.service_acl_raw: bytes | None = None
        self.program_id: int | None = None
        self.main_thread_priority: int | None = None
        self.ideal_processor: int | None = None
        self.affinity_mask: int | None = None
        self.memory_region: int | None = None
        self.misc_descriptor: dict | None = None
        if misc_descriptor is not None:
            self.memory_region = misc_descriptor['memory_region']
            self.misc_descriptor = misc_descriptor
        if not 0 <= descriptor_index < EXHEADER_KERNEL_CAPS_COUNT:
            raise ProcessStateError(
                f'descriptor index {descriptor_index} outside the '
                f'{EXHEADER_KERNEL_CAPS_COUNT} kernel-capability words')
        raw = raw_descriptor & 0xFFFFFFFF
        if ((raw >> 20) & KERNEL_RELEASE_TYPE_MASK) != KERNEL_RELEASE_TYPE_VALUE:
            raise ProcessStateError(
                f'descriptor {raw:#010x} is not an ARM11 kernel-release-version '
                f'descriptor ((type & {KERNEL_RELEASE_TYPE_MASK:#x}) != '
                f'{KERNEL_RELEASE_TYPE_VALUE:#x})')
        if stack_size <= 0 or stack_size % PAGE_SIZE:
            raise ProcessStateError(
                f'exheader stack size {stack_size:#x} is not a positive '
                f'{PAGE_SIZE:#x} multiple')
        if stack_size > HEAP_SIZE:
            raise ProcessStateError(
                f'exheader stack size {stack_size:#x} does not fit the '
                f'{HEAP_SIZE:#x}-byte heap region the reference kernel places it in')
        self.raw_descriptor = raw
        self.descriptor_index = descriptor_index
        self.descriptor_offset = EXHEADER_KERNEL_CAPS_OFFSET + 4 * descriptor_index
        self.kernel_version = raw & 0xFFFF
        if self.kernel_version < LINEAR_HEAP_SWITCH_KERNEL_VERSION:
            self.linear_base = LINEAR_HEAP_VADDR_LEGACY
            self.linear_base_rule = (
                f'kernel_version {self.kernel_version:#x} < '
                f'{LINEAR_HEAP_SWITCH_KERNEL_VERSION:#x} -> LINEAR_HEAP_VADDR '
                f'{LINEAR_HEAP_VADDR_LEGACY:#x} (process.cpp:291-294)')
        else:
            self.linear_base = LINEAR_HEAP_VADDR_NEW
            self.linear_base_rule = (
                f'kernel_version {self.kernel_version:#x} >= '
                f'{LINEAR_HEAP_SWITCH_KERNEL_VERSION:#x} -> NEW_LINEAR_HEAP_VADDR '
                f'{LINEAR_HEAP_VADDR_NEW:#x} (process.cpp:291-294)')
        self.fcram_paddr = FCRAM_PADDR
        # u32 - u32 in the reference implementation, THEN widening to s64.
        self.offset_u32 = (FCRAM_PADDR - self.linear_base) & 0xFFFFFFFF
        self.offset_low = self.offset_u32
        self.offset_high = (self.offset_u32 >> 32) & 0xFFFFFFFF  # always 0
        self.stack_size = stack_size
        self.stack_start = HEAP_VADDR_END - stack_size
        self.stack_end = HEAP_VADDR_END
        if self.stack_start < HEAP_VADDR:
            raise ProcessStateError(
                f'canonical stack start {self.stack_start:#x} would fall below the '
                f'heap region base {HEAP_VADDR:#x}')
        if self.stack_start % PAGE_SIZE:
            raise ProcessStateError(
                f'canonical stack start {self.stack_start:#x} is not page aligned')

    @classmethod
    def from_exheader(cls, blob: bytes) -> ProcessState:
        """Parse the REAL exheader bytes; fail closed on a missing/ambiguous
        kernel-release descriptor rather than assuming a kernel version."""
        if len(blob) != EXHEADER_SIZE:
            raise ProcessStateError(
                f'exheader must be {EXHEADER_SIZE:#x} bytes, got {len(blob)}')
        stack_size = struct.unpack_from('<I', blob, EXHEADER_STACK_SIZE_OFFSET)[0]
        caps = struct.unpack_from(
            f'<{EXHEADER_KERNEL_CAPS_COUNT}I', blob, EXHEADER_KERNEL_CAPS_OFFSET)
        releases = [(i, w) for i, w in enumerate(caps)
                    if ((w >> 20) & KERNEL_RELEASE_TYPE_MASK) == KERNEL_RELEASE_TYPE_VALUE]
        if not releases:
            raise ProcessStateError(
                'the exheader declares no ARM11 kernel-release-version descriptor '
                f'((type & {KERNEL_RELEASE_TYPE_MASK:#x}) == '
                f'{KERNEL_RELEASE_TYPE_VALUE:#x}); refusing to guess a kernel '
                'version or a linear-heap base')
        if len(releases) > 1:
            raise ProcessStateError(
                'conflicting ARM11 kernel-release-version descriptors: '
                + ', '.join(f'[{i}]={w:#010x}' for i, w in releases)
                + '; refusing to pick one')
        index, raw = releases[0]
        try:
            misc_descriptor = memory_3ds.parse_memory_region_descriptor(blob)
        except memory_3ds.MemoryControlError as e:
            raise ProcessStateError(str(e)) from e
        state = cls(raw, index, stack_size, misc_descriptor)
        state.program_id = system_3ds.parse_arm11_system_local_caps(blob)['program_id']
        state.service_acl_raw = bytes(blob[notification_3ds.ACL_OFFSET:notification_3ds.ACL_OFFSET + notification_3ds.ACL_BYTES])
        state.main_thread_priority = blob[0x20F]
        state.ideal_processor = blob[0x20E] & 3
        state.affinity_mask = (blob[0x20E] >> 2) & 3
        return state

    def get_process_info(self, process_handle: int | None,
                         info_type: int | None) -> dict:
        """Answer SVC 0x2B for this process, or report why it is refused.

        Refusals are ``ok: False`` records -- the caller stops the run and
        records them. No Result code is invented for them because the real
        error encodings were not verified here.
        """
        if process_handle is None or info_type is None:
            return {'ok': False, 'reason': 'missing_input',
                    'detail': ('the guest R1 (process handle) / R2 (info type) were '
                               'not supplied; the host will not guess them')}
        if info_type != PROCESS_INFO_TYPE_LINEAR_BASE_ADDR_OFFSET:
            return {'ok': False, 'reason': 'unsupported_type',
                    'process_handle': process_handle, 'info_type': info_type,
                    'detail': (f'GetProcessInfo type {info_type} is not the one type this '
                               f'host kernel implements ('
                               f'{PROCESS_INFO_TYPE_LINEAR_BASE_ADDR_OFFSET} = '
                               'LINEAR_BASE_ADDR_OFFSET); no Result code is invented')}
        if process_handle != CUR_PROCESS_HANDLE:
            return {'ok': False, 'reason': 'unknown_process_handle',
                    'process_handle': process_handle, 'info_type': info_type,
                    'detail': (f'process handle {process_handle:#010x} is not the libctru '
                               f'pseudo-current handle {CUR_PROCESS_HANDLE:#010x}; this '
                               'host knows only its own AddressArbiter handles otherwise, '
                               'and a handle-table entry is not a process')}
        return {'ok': True, 'result': 0, 'low': self.offset_low,
                'high': self.offset_high, 'process_handle': process_handle,
                'info_type': info_type}

    def as_record(self) -> dict:
        return {
            'provenance': (
                'emulated profile derived from this title\'s REAL exheader kernel-'
                'capability descriptors and stack_size; NOT a real-hardware capture '
                'and not a statement about the firmware that ran the title'),
            'exheader_kernel_caps': {
                'offset': hex(EXHEADER_KERNEL_CAPS_OFFSET),
                'count': EXHEADER_KERNEL_CAPS_COUNT,
                'release_type_mask': hex(KERNEL_RELEASE_TYPE_MASK),
                'release_type_value': hex(KERNEL_RELEASE_TYPE_VALUE),
                'source': ('ExHeader_ARM11_KernelCaps (ncch_container.h:200-204) and '
                           'Process::ParseKernelCaps (process.cpp:138-199)'),
            },
            'thread_launch_metadata': {'priority_offset': '0x20F', 'priority': self.main_thread_priority,
                                       'flags_offset': '0x20E', 'ideal_processor': self.ideal_processor,
                                       'affinity_mask': self.affinity_mask,
                                       'rule': 'flags0 bits0..1 ideal, bits2..3 affinity; NOT program_id byte204'},
            'service_acl_metadata': {'offset': '0x250', 'end': '0x360', 'slot_bytes': 8,
                                     'raw_hex': self.service_acl_raw.hex() if self.service_acl_raw is not None else None,
                                     'note': 'raw exheader metadata only; interpretation requires explicit launch policy'},
            'raw_descriptor': hex(self.raw_descriptor),
            'descriptor_index': self.descriptor_index,
            'descriptor_offset': hex(self.descriptor_offset),
            'kernel_version': hex(self.kernel_version),
            'kernel_version_rule': 'kernel_version = descriptor & 0xFFFF (process.cpp:197)',
            'kernel_version_note': ('declared by the exheader, NOT a retail firmware '
                                    'version; no sysver mapping is asserted'),
            'linear_base': hex(self.linear_base),
            'linear_base_rule': self.linear_base_rule,
            'fcram_paddr': hex(self.fcram_paddr),
            'offset_u32': hex(self.offset_u32),
            'offset_u32_rule': (
                '(FCRAM_PADDR - linear_base) in u32 arithmetic (both operands are u32 '
                'VAddr/PAddr), wrapping in 32 bits, THEN zero-extended into the s64 '
                'output (azahar svc.cpp:1975-1977)'),
            'offset_low_word': hex(self.offset_low),
            'offset_high_word': hex(self.offset_high),
            'offset_high_word_note': (
                'the azahar implementation yields high = 0 after the u32->s64 widening; '
                '3dbrew documents only the low u32, so the real-kernel upper word is '
                'NOT claimed'),
            'stack_size': self.stack_size,
            'stack_start': hex(self.stack_start),
            'stack_end': hex(self.stack_end),
            'stack_rule': (
                'HEAP_VADDR_END(0x10000000) - exheader stack_size, ReadWrite/Locked '
                '(process.cpp:247-248); an emulated profile, not a captured real-3DS '
                'stack address'),
            'process_handle_pseudo_current': hex(CUR_PROCESS_HANDLE),
            'memory_region': self.memory_region,
            'memory_region_name': (MEMORY_REGION_NAMES.get(self.memory_region)
                                    if self.memory_region is not None else None),
            'misc_descriptor': self.misc_descriptor,
        }


# ---------------------------------------------------------------------------
# Thread identity (opt-in thread queries).
#
# Provenance: the real thread id of this guest's main thread was never captured
# from hardware, and this host kernel has no thread handle table (there is no
# 'Thread' kind in HandleTable and no CreateThread is executed). The identity is
# therefore ALLOCATED by this host kernel, ONCE, when the ThreadState is created,
# from a small monotonic per-kernel counter:
#   * the first allocated value is THREAD_ID_START = 1, which keeps the value the
#     already-accepted runs recorded (ThreadState.thread_id == 1) while replacing
#     the bare literal with an allocation record;
#   * the value is stored on the ThreadState and never recomputed, so a repeated
#     query returns the SAME id (the counter does not advance per query);
#   * it is NOT derived from the TLS slot address, NOT the synthetic process PID
#     and NOT a PSV host thread id;
#   * the shape is azahar's (kernel.cpp:46 `next_thread_id = 1`, :175 `return
#     next_thread_id++`, thread.cpp:419 `thread->thread_id = NewThreadId()`), i.e.
#     an EMULATED id-allocation convention, NOT a real-console captured id.
THREAD_ID_START = 1
THREAD_QUERIES = ('none', 'current-id')


class ThreadIdAllocator:
    """Monotonic per-kernel thread-identity allocator (host allocation).

    Values are handed out once and never reused inside one kernel lifetime, so
    the id a query answers can always be traced back to its creation. Nothing
    here is a handle: the id names this host kernel's ThreadState object only.
    """

    def __init__(self, start: int = THREAD_ID_START):
        if not 1 <= start <= 0xFFFFFFFF:
            raise ValueError(f'thread id start {start!r} is not a usable u32 base')
        self.start = start
        self._next = start
        self.issued: list[int] = []

    def allocate(self) -> int:
        thread_id = self._next
        if thread_id > 0xFFFFFFFF:
            raise KernelLimitExceeded(
                f'thread id allocator exhausted at {thread_id:#x}')
        self._next += 1
        self.issued.append(thread_id)
        return thread_id

    def as_record(self) -> dict:
        return {
            'policy': 'host-kernel thread-identity allocator',
            'start_value': hex(self.start),
            'next_value': hex(self._next),
            'issued': [hex(t) for t in self.issued],
            'monotonic_within_kernel_lifetime': True,
            'reuses_values': False,
            'allocs_per_query': 0,
            'source': ('host policy shaped like azahar kernel/kernel.cpp:46 '
                       '`next_thread_id = 1`, :175 `return next_thread_id++` and '
                       'thread.cpp:419 `thread->thread_id = NewThreadId()`; the '
                       'value itself is NOT a captured real-console thread id'),
        }


class ThreadState:
    """The guest main thread's TLS block: identity, slot, and byte mask.

    ``slot_base`` is the VA the kernel programmed into TPIDRURO. ``slot_index``
    is which of the 8 blocks of the shared page this thread owns (the main
    thread takes slot 0; the other 7 slots remain unallocated and any access
    to them must stop the run -- the page being mapped does not license them).
    ``initialized`` is a byte mask of the slot: 1 only where the ORIGINAL
guest code actually stored a byte. The underlying page is zero at the
engine level, but a zero is NOT treated as initialized content: a CPU read
of an unmasked byte stops the run (no guessed SDK defaults).

    ``kernel_written`` is a SECOND mask, disjoint in provenance: 1 only where
    THIS host guest kernel actually wrote a reply into the slot (the IPC reply
    words). It is never merged into ``initialized``, so "guest-written" stays
    an honest statement, while the guest-read license is the UNION of the two
    masks (:meth:`is_initialized`). A kernel reply therefore cannot launder any
    other TLS byte: exactly the bytes written are marked.

    ``thread_id`` is this host kernel's identity for the thread, allocated ONCE
    from :class:`ThreadIdAllocator` when this state was created (SVC 0x37
    GetThreadId answers it for ``CUR_THREAD_HANDLE``). ``thread_id_provenance``
    carries that allocation record; it is None only for a ThreadState built
    outside :meth:`Kernel3DS.allocate_main_thread` (e.g. a unit-test state).
    """

    def __init__(self, slot_base: int, thread_id: int, slot_index: int,
                 thread_id_provenance: dict | None = None):
        if slot_base % TLS_SLOT_SIZE != 0:
            raise ValueError(f'TLS slot base {slot_base:#x} is not {TLS_SLOT_SIZE:#x}-aligned')
        if not 0 <= slot_index < TLS_PAGE_SLOTS:
            raise ValueError(f'TLS slot index {slot_index} out of range 0..{TLS_PAGE_SLOTS - 1}')
        self.slot_base = slot_base
        self.held_mutexes: set[apt_lock_3ds.ServiceMutexBacking] = set()
        self.pending_mutexes: set[apt_lock_3ds.ServiceMutexBacking] = set()
        self.thread_id = thread_id
        # Where the id came from (a host-kernel allocation record). Kept as an
        # Optional that is NARROWED before use: only a ThreadState created by
        # Kernel3DS.allocate_main_thread carries one.
        self.thread_id_provenance = thread_id_provenance
        self.slot_index = slot_index
        self.slot_size = TLS_SLOT_SIZE
        self.initialized = bytearray(TLS_SLOT_SIZE)
        # Host-kernel reply provenance: 1 only where a kernel reply actually
        # wrote. Never merged into `initialized` (which stays guest-only).
        self.kernel_written = bytearray(TLS_SLOT_SIZE)
        self.kernel_writes: list[dict] = []
        # Filled by Kernel3DS.record_fp_context() when the FP launch policy is
        # opted in; None keeps the baseline (no FP context was licensed).
        self.fp_context: dict | None = None

    @property
    def page_start(self) -> int:
        return self.slot_base & ~(TLS_PAGE_SIZE - 1)

    def slot_end(self) -> int:
        return self.slot_base + self.slot_size

    def covers(self, addr: int, size: int) -> str:
        """Classify a guest access at [addr, addr+size) against this page.

        Returns 'none' (outside the page), 'slot' (entirely inside this
        thread's block) or 'slot_plus_other' (touches the block AND other
        page bytes, which belong to unallocated slots)."""
        end = addr + size
        if end <= self.page_start or addr >= self.page_start + TLS_PAGE_SIZE:
            return 'none'
        if end <= self.slot_end() and addr >= self.slot_base:
            return 'slot'
        return 'slot_plus_other'

    def record_write(self, addr: int, size: int) -> int:
        """Mark the exact guest-written bytes [addr, addr+size) as initialized.

        The caller guarantees the access is wholly inside the slot (anything
        touching other page bytes has already stopped the run). Returns the
        number of bytes marked. Never marks a byte the guest did not write.
        """
        n = 0
        for a in range(addr, addr + size):
            off = a - self.slot_base
            if 0 <= off < self.slot_size and not self.initialized[off]:
                self.initialized[off] = 1
                n += 1
        return n

    def record_kernel_write(self, addr: int, size: int, reason: str,
                            pc: int | None = None) -> int:
        """Mark the exact bytes a HOST KERNEL reply wrote into this slot.

        Only called after the bytes were really written into the engine
        (``uc.mem_write`` does not fire the guest hooks, so the host must do
        this explicitly). Returns the number of newly marked bytes. Never marks
        a byte the kernel did not write, and never touches ``initialized``.
        """
        n = 0
        for a in range(addr, addr + size):
            off = a - self.slot_base
            if not (0 <= off < self.slot_size):
                raise ValueError(f'kernel reply byte {a:#x} is outside the TLS slot')
            if not self.kernel_written[off]:
                self.kernel_written[off] = 1
                n += 1
        self.kernel_writes.append({'address': hex(addr), 'size': size,
                                   'reason': reason,
                                   'pc': hex(pc) if pc is not None else None,
                                   'newly_marked_bytes': n})
        return n

    def is_guest_written(self, addr: int, size: int) -> bool:
        """True only if EVERY byte was written by the ORIGINAL guest code."""
        for a in range(addr, addr + size):
            off = a - self.slot_base
            if not (0 <= off < self.slot_size) or not self.initialized[off]:
                return False
        return True

    def is_initialized(self, addr: int, size: int) -> bool:
        """True if EVERY byte of the access is KNOWN content.

        Known = written by the guest OR written by a host kernel reply (the
        union mask). A single unknown byte in the access is False, so an
        engine-zeroed byte is still not readable.
        """
        for a in range(addr, addr + size):
            off = a - self.slot_base
            if not (0 <= off < self.slot_size):
                return False
            if not (self.initialized[off] or self.kernel_written[off]):
                return False
        return True

    def set_fp_context(self, record: dict) -> dict:
        """Attach the FP launch-policy record to this thread. Set once only."""
        if self.fp_context is not None:
            raise ValueError('FP context policy already recorded for this thread')
        self.fp_context = record
        return record

    @property
    def initialized_bytes(self) -> int:
        """Guest-written bytes only (the historical counter, unchanged)."""
        return sum(self.initialized)

    @property
    def kernel_written_bytes(self) -> int:
        return sum(self.kernel_written)

    def _known_mask(self) -> bytearray:
        """Union of guest-written and kernel-written bytes."""
        return bytearray(1 if (g or k) else 0
                         for g, k in zip(self.initialized, self.kernel_written,
                                         strict=True))

    @property
    def known_bytes(self) -> int:
        return sum(self._known_mask())

    def as_record(self) -> dict:
        known = self._known_mask()
        return {
            'thread_id': self.thread_id,
            'thread_id_kind': ('u32 identity of this host kernel\'s ThreadState; '
                               'NOT a handle, NOT the PID and NOT the TLS base'),
            'thread_id_provenance': self.thread_id_provenance,
            'slot_index': self.slot_index,
            'slot_base': self.slot_base,
            'slot_end': self.slot_end(),
            'slot_size': self.slot_size,
            'held_service_mutexes': [{'object_key': 'service:' + m.name,
                'owner_is_this_thread': m.holding_owner is self, 'recursion': m.recursion}
                for m in self.held_mutexes],
            'pending_service_mutexes': [{'object_key': 'service:' + m.name,
                'waiter_is_this_thread': any(t is self for t in m.waiters)}
                for m in self.pending_mutexes],
            'page_start': self.page_start,
            'page_size': TLS_PAGE_SIZE,
            'unallocated_slots_on_page': TLS_PAGE_SLOTS - 1,
            'initialized_bytes': self.initialized_bytes,
            'initialized_range_bytes': [[hex(s), hex(e)] for s, e in _mask_runs(self.initialized)],
            'kernel_written_bytes': self.kernel_written_bytes,
            'kernel_written_range_bytes': [[hex(s), hex(e)]
                                           for s, e in _mask_runs(self.kernel_written)],
            'kernel_writes': self.kernel_writes,
            'known_bytes': self.known_bytes,
            'known_range_bytes': [[hex(s), hex(e)] for s, e in _mask_runs(known)],
            'provenance_split': ('initialized_* = bytes the ORIGINAL guest stored; '
                                 'kernel_written_* = bytes a host kernel reply wrote; '
                                 'known_* = the union the guest-read check uses'),
            'fp_context': self.fp_context,
            'note': ('a byte counts as guest-written only where the original guest '
                     'code stored it; engine-zeroed bytes are NOT initialized '
                     'content, and a kernel reply marks ONLY the bytes it actually '
                     'wrote. No SDK/libctru default is guessed for any field'),
        }


def _mask_runs(mask: bytearray) -> list:
    """Contiguous initialized byte ranges of a mask as (start, end) offsets."""
    runs, start = [], None
    for i, v in enumerate(mask):
        if v and start is None:
            start = i
        if not v and start is not None:
            runs.append((start, i))
            start = None
    if start is not None:
        runs.append((start, len(mask)))
    return runs


class Kernel3DS:
    """Host kernel adaptation with an explicit dispatch table.

    Mode ``'none'`` implements nothing: every SVC fails closed (the baseline
    first-SVC stop). Mode ``'minimal-arbiter'`` implements exactly
    ``SVC_CREATE_ADDRESS_ARBITER`` (0x21). Mode ``'minimal-memory-query'``
    inherits ``minimal-arbiter`` and additionally answers
    ``SVC_QUERY_MEMORY`` (0x02) from this host kernel's GuestMemoryMap. Mode
    ``'minimal-process-info'`` inherits ``minimal-memory-query`` and
    additionally answers ``SVC_GET_PROCESS_INFO`` (0x2B) for this process'
    pseudo-handle with type 20 from a ProcessState built out of the REAL
    exheader. Any other SVC number -- including the SVC 0x22 address-
    arbitration wait and every memory-management service (ControlMemory etc.)
    -- is NOT handled and must stop the run; there is no default success for
    any other service.

    Mode ``'minimal-srv-connect'`` inherits ``minimal-process-info`` and adds
exactly one named port, ``srv:``, with a real server-side service object, plus
``SVC_CONNECT_TO_PORT`` (0x2D) for that name only. A connect creates a real
ClientSession/ServerSession pair and binds the returned guest handle to the
ClientSession OBJECT (never a bare integer). The service behind the port
implements no command, so ``SVC_SEND_SYNC_REQUEST`` (0x32) is still NOT handled
and must stop the run with no reply and no implied success. Any other SVC
number -- including the SVC 0x22 address-arbitration wait and every memory-
management service (ControlMemory etc.) -- is NOT handled and must stop the
run; there is no default success for any other service.

    ``thread_context='kernel-tls'`` (opt-in, arbiter-family modes only) adds
    the guest main thread's TLS state: a real ThreadState whose 0x200-byte
    block base the runner programs into TPIDRURO so the ORIGINAL
    ``mrc p15,#0,r0,c13,c0,#3`` executes on the CPU instead of stopping.

    ``fp_context='kernel-enabled-vfp'`` (opt-in, requires kernel-tls) records
    this guest kernel's FP launch policy and the actual CPACR/FPEXC/FPSCR
    readbacks on the thread; it is a host policy, not a real-3DS capture.

    ``srv_protocol='register-client'`` (opt-in, requires the minimal-srv-connect
    mode, a ProcessState from the REAL exheader and thread_context='kernel-tls')
    answers exactly ONE ``srv:`` IPC command: command 1 (RegisterClient), with
    the Luma3DS/3ds_sm-compatible whole-word header/descriptor match of
    :mod:`srv_ipc`. It binds the session's ServerSession to this kernel's
    synthetic process identity (:class:`ProcessIdentity`, allocated at process
    creation) and replies ``0x00010040 / 0`` into the client's command buffer.
    No ACL, no privilege, no PM/srv:pm registration and no other command is
    added, and every other command still stops the run without a reply.

    ``thread_queries='current-id'`` (opt-in, requires thread_context='kernel-tls')
    answers exactly ONE thread service: ``SVC_GET_THREAD_ID`` (0x37) for the
    libctru pseudo-handle ``CUR_THREAD_HANDLE`` (0xFFFF8000) of the ONE thread
    this kernel already carries. The id is the value :class:`ThreadIdAllocator`
    assigned to that ThreadState at creation; it is never recomputed, has no
    handle and is not the PID/TLS base. Every other handle (a handle-table
    entry, the pseudo-PROCESS handle, an unknown/closed one) and a missing R1
    fail closed with no invented Result. Without the opt-in, SVC 0x37 stays an
    unhandled boundary exactly as before.

    ``resource_limits='application-commit'`` (opt-in, requires the
    minimal-srv-connect mode, a ProcessState parsed from the REAL exheader,
    an old3ds-exheader SystemMemoryState for the capacity and a seeded
    :class:`resource_3ds.ResourceLimit` backing) answers exactly THREE resource
    services for this process's own Application category: ``SVC_GET_RESOURCE_LIMIT``
    (0x38) mints a new typed query handle that references the shared backing
    (it never resets the charges), ``SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES``
    (0x3A) for the single name id 1 (Commit) writes the seeded s64 into the
    caller's values array, and ``SVC_CLOSE_HANDLE`` (0x23) drops the query
    reference while the backing and its charges survive. Every other resource
    type id, count, category, handle kind or closed/unknown/pseudo handle
    fails closed with no invented Result. Without the opt-in, 0x38/0x3A/0x23
    stay unhandled fail-closed boundaries exactly as before.
    """

    ARBITER_MODES = ('minimal-arbiter', 'minimal-memory-query', 'minimal-process-info',
                     'minimal-srv-connect')
    # Modes that carry the optionally-answered QueryMemory service and therefore
    # need the runner's VMA model attached.
    MEMORY_QUERY_MODES = ('minimal-memory-query', 'minimal-process-info',
                          'minimal-srv-connect')
    # Modes that answer SVC 0x2B GetProcessInfo for this process' pseudo-handle
    # with type 20 only.
    PROCESS_INFO_MODES = ('minimal-process-info', 'minimal-srv-connect')
    # Modes that register a named port and answer SVC 0x2D ConnectToPort.
    SRV_MODES = ('minimal-srv-connect',)
    # The resource-limit policy values and the modes that carry the answered
    # resource services (the current profile's srv-connect mode).
    RESOURCE_LIMIT_POLICIES = ('none', 'application-commit')
    RESOURCE_LIMIT_MODES = ('minimal-srv-connect',)
    # The memory-control policy values and the modes that carry the answered
    # SVC 0x01 ControlMemory service (the current profile's srv-connect mode;
    # it must ride on top of the application-commit resource policy because
    # every successful commit charges that ledger).
    MEMORY_CONTROL_POLICIES = ('none', 'application-commit', 'application-linear')
    MEMORY_CONTROL_MODES = ('minimal-srv-connect',)
    SYSTEM_CLOCK_POLICIES = ('none', 'host-monotonic')
    HANDLE_OP_POLICIES = ('none', 'current-thread-duplicate')
    SYNC_OBJECT_POLICIES = ('none', 'mutex-create-unlocked')

    def __init__(self, mode: str = 'none', capacity: int = 0x100,
                 thread_context: str = 'none', fp_context: str = 'none',
                 process_state: ProcessState | None = None,
                 srv_protocol: str = 'none', thread_queries: str = 'none',
                 system_state: system_3ds.SystemMemoryState | None = None,
                 resource_limits: str = 'none',
                 resource_limit_state: resource_3ds.ResourceLimit | None = None,
                 memory_control: str = 'none', system_clock: str = 'none',
                 clock_state: clock_3ds.MonotonicClock | None = None,
                 handle_ops: str = 'none', sync_objects: str = 'none', threading: str = 'none',
                 thread_waits: str = 'none', service_handles: str = 'none', apt_lock: str = 'none',
                 mutex_waits: str = 'none', apt_init: str = 'none', sync_events: str = 'none',
                 apt_parameters: str = 'none', apt_screen_capture: str = 'none',
                 apt_target_platform: str = 'none', ndm_daemons: str = 'none',
                 fs_user_handler: fs_service_3ds.FsUserCommandHandler | None = None,
                 fs_user_filesystem_backend=None, fs_user_init: str = 'none',
                 fs_user_client_registration=None,
                 fs_user_priority: str = 'none',
                 fs_user_priority_controller=None):
        if sync_events not in ('none', 'event-create-oneshot'):
            raise ValueError('unknown sync-events policy')
        if sync_events != 'none' and (mode not in self.ARBITER_MODES or thread_context != 'kernel-tls'
                or process_state is None or resource_limit_state is None or resource_limit_state.category != 0):
            raise ValueError('event-create-oneshot requires handles, kernel-tls, process and Application backing')
        self.sync_events = sync_events
        self.event_registry = (event_3ds.ApplicationEventRegistry(resource_limit_state)
                               if sync_events != 'none' and resource_limit_state is not None else None)
        if handle_ops not in self.HANDLE_OP_POLICIES:
            raise ValueError(f'unknown handle-ops policy {handle_ops!r}')
        if handle_ops != 'none' and (mode not in self.ARBITER_MODES or thread_context != 'kernel-tls'):
            raise ValueError('current-thread-duplicate requires an active handle table and kernel-tls context; it never creates a thread')
        if sync_objects not in self.SYNC_OBJECT_POLICIES:
            raise ValueError(f'unknown sync-objects policy {sync_objects!r}')
        if sync_objects != 'none' and (mode not in self.ARBITER_MODES or thread_context != 'kernel-tls'
                or process_state is None or resource_limit_state is None
                or resource_limit_state.category != resource_3ds.RESOURCE_LIMIT_CATEGORY_APPLICATION):
            raise ValueError('mutex-create-unlocked requires handles, kernel-tls, exheader process and Application backing')
        self.sync_objects = sync_objects
        self.mutex_registry = (mutex_3ds.MutexRegistry(resource_limit_state)
                               if sync_objects != 'none' and resource_limit_state is not None else None)
        self.mutex_creates = 0
        self.mutex_closes = 0
        if threading not in threading_3ds.POLICIES:
            raise ValueError('unknown threading policy')
        if threading != 'none' and (process_state is None or process_state.main_thread_priority is None
                or mode not in self.ARBITER_MODES or thread_context != 'kernel-tls'
                or fp_context != 'kernel-enabled-vfp' or resource_limit_state is None
                or resource_limit_state.category != 0):
            raise ValueError('create-preempt-core0 requires exheader, handles, kernel-tls/VFP and Application backing')
        if thread_waits not in thread_wait_3ds.POLICIES:
            raise ValueError('unknown thread-waits policy')
        if thread_waits != 'none' and (threading not in threading_3ds.REAL_POLICIES or srv_protocol != 'app-notifications'):
            raise ValueError('notification-infinite requires create-preempt-core0 and app-notifications')
        if service_handles not in service_handles_3ds.POLICIES:
            raise ValueError('unknown service-handles policy')
        if service_handles != 'none' and srv_protocol != 'app-notifications':
            raise ValueError('apt-a service handles require existing app-notifications ProcessData')
        if ndm_daemons not in ndm_daemons_3ds.POLICIES:
            raise ValueError(f'unknown ndm-daemons policy {ndm_daemons!r} (known: '
                             + ', '.join(ndm_daemons_3ds.POLICIES) + ')')
        if ndm_daemons != ndm_daemons_3ds.POLICY_NONE and (
                not service_handles_3ds.ndm_enabled(service_handles)
                or srv_protocol != 'app-notifications'
                or mode not in self.SRV_MODES or thread_context != 'kernel-tls'
                or process_state is None or threading == 'none'):
            # The deferred stopped-engine transaction needs the REAL typed ndm:u
            # endpoint (superset profile), the srv: process identity, the running
            # kernel-TLS thread/manager and the exheader process record. Nothing
            # here is enabled implicitly.
            raise ValueError(f'{ndm_daemons} requires the real ndm:u endpoint '
                             '(service-handles apt-a-and-ndm-u), app-notifications srv '
                             'protocol, srv-connect kernel, kernel-tls, an exheader '
                             'process and a real ThreadManager (--threading)')
        self.ndm_daemons = ndm_daemons
        if fs_user_init not in fs_service_3ds.FS_INIT_POLICIES:
            raise ValueError(f'unknown fs-user-init policy {fs_user_init!r} (known: '
                             + ', '.join(fs_service_3ds.FS_INIT_POLICIES) + ')')
        if fs_user_init != 'none' and (
                not service_handles_3ds.fs_user_enabled(service_handles)
                or srv_protocol != 'app-notifications'
                or mode not in self.SRV_MODES or thread_context != 'kernel-tls'
                or process_state is None or threading == 'none'):
            # The deferred 0x861 transaction needs the REAL typed fs:USER endpoint of
            # the superset profile, the running kernel-TLS thread/manager and the
            # exheader process record.  Nothing is enabled implicitly.
            raise ValueError(f'{fs_user_init} requires the real fs:USER endpoint '
                             '(service-handles apt-a-and-ndm-u-and-fs-user), '
                             'app-notifications srv protocol, srv-connect kernel, '
                             'kernel-tls, an exheader process and a real ThreadManager')
        self.fs_user_init = fs_user_init
        if (fs_user_client_registration is not None
                and not isinstance(fs_user_client_registration,
                                   fs_service_3ds.FsClientRegistrationBackend)):
            raise TypeError('fs_user_client_registration must be a '
                            'FsClientRegistrationBackend')
        if (fs_user_client_registration is not None
                and fs_user_init == 'none'):
            raise ValueError('an injected client-registration backend requires the '
                             'explicit --fs-user-init profile (default off)')
        if fs_user_client_registration is None and fs_user_init != 'none':
            fs_user_client_registration = (
                fs_service_3ds.CurrentCallerProgramRegistration(
                    KernelProcessStateCallerResolver()))
        self.fs_user_client_registration = fs_user_client_registration
        if fs_user_priority not in fs_service_3ds.FS_USER_PRIORITY_POLICIES:
            raise ValueError(f'unknown fs-user-priority policy {fs_user_priority!r} '
                             '(known: '
                             + ', '.join(fs_service_3ds.FS_USER_PRIORITY_POLICIES) + ')')
        if fs_user_priority != 'none' and (
                not service_handles_3ds.fs_user_enabled(service_handles)
                or srv_protocol != 'app-notifications'
                or mode not in self.SRV_MODES or thread_context != 'kernel-tls'
                or process_state is None or threading == 'none'):
            # The deferred 0x862 transaction needs the REAL typed fs:USER endpoint
            # of the superset profile, the running kernel-TLS thread/manager and the
            # exheader process record.  It does NOT need an SDK version, a resolved
            # caller ProgramResolver or a known program id: the pinned
            # SetPriority handler touches the FS service OBJECT only
            # (fs_user.cpp:1106-1115), so requiring either would be a narrow local
            # policy rather than a real API precondition.  Nothing is enabled
            # implicitly.
            raise ValueError(f'{fs_user_priority} requires the real fs:USER endpoint '
                             '(service-handles apt-a-and-ndm-u-and-fs-user), '
                             'app-notifications srv protocol, srv-connect kernel, '
                             'kernel-tls, an exheader process and a real ThreadManager')
        self.fs_user_priority_policy = fs_user_priority
        if (fs_user_priority_controller is not None
                and not isinstance(fs_user_priority_controller,
                                   fs_service_3ds.FsUserPriorityController)):
            raise TypeError('fs_user_priority_controller must be a '
                            'FsUserPriorityController')
        if (fs_user_priority_controller is not None
                and fs_user_priority == 'none'):
            raise ValueError('an injected priority controller requires the explicit '
                             '--fs-user-priority profile (default off)')
        if fs_user_priority_controller is None and fs_user_priority != 'none':
            fs_user_priority_controller = (
                fs_service_3ds.SourceZeroFsUserPriority())
        self.fs_user_priority_controller = fs_user_priority_controller
        if apt_lock not in apt_lock_3ds.POLICIES or (apt_lock != 'none' and not
                                                    service_handles_3ds.apt_enabled(service_handles)):
            raise ValueError('apt-lock get-lock-attr0 requires registered service-handles apt-a')
        if mutex_waits not in apt_mutex_3ds.POLICIES or (mutex_waits != 'none' and
                (apt_lock != 'get-lock-attr0' or not service_handles_3ds.apt_enabled(service_handles)
                 or threading not in threading_3ds.REAL_POLICIES)):
            raise ValueError('mutex-waits apt-unlocked requires APT lock/service and real ThreadManager')
        if apt_init not in ('none', 'application-first') or (apt_init != 'none' and
                (mutex_waits not in apt_mutex_3ds.FIRST_ACQUIRE_PROFILES
                 or not service_handles_3ds.apt_enabled(service_handles) or process_state is None
                 or process_state.program_id is None or not process_state.program_id)):
            raise ValueError('apt-init application-first requires APT mutex, service, and exheader program id')
        if apt_parameters not in APT_PARAMETER_POLICIES:
            raise ValueError(f'unknown apt-parameters policy {apt_parameters!r} (known: '
                             + ', '.join(APT_PARAMETER_POLICIES) + ')')
        if apt_parameters != 'none' and (
                apt_init != 'application-first' or apt_lock == 'none'
                or not service_handles_3ds.apt_enabled(service_handles)
                or mode not in self.SRV_MODES or thread_context != 'kernel-tls'
                or process_state is None or threading == 'none'):
            # The Glance transaction needs the REAL owned APT backend/session, the
            # ApplicationFirst slot, the running current TLS thread/manager and the
            # exheader program id. Nothing here is enabled implicitly.
            raise ValueError('apt-parameters glance-wakeup requires application-first APT init, '
                             'APT lock/service handles, srv-connect, kernel-tls and a real ThreadManager')
        self.apt_parameters = apt_parameters
        if apt_screen_capture not in apt_screen_capture_3ds.POLICIES:
            raise ValueError(f'unknown apt-screen-capture policy {apt_screen_capture!r} (known: '
                             + ', '.join(apt_screen_capture_3ds.POLICIES) + ')')
        if apt_screen_capture != 'none' and (
                not service_handles_3ds.apt_enabled(service_handles)
                or srv_protocol != 'app-notifications'
                or mode not in self.SRV_MODES or thread_context != 'kernel-tls'
                or process_state is None or threading == 'none'):
            # The command needs the REAL registered APT:A backend/session (typed
            # owner + shared module field), the srv: process identity, the current
            # kernel-TLS thread, the exheader process record AND the real
            # ThreadManager that owns the deferred stopped-engine transaction.
            # Nothing here is enabled implicitly.
            raise ValueError('apt-screen-capture set-zero requires the real APT backend/session, '
                             'app-notifications srv protocol, srv-connect, kernel-tls, an '
                             'exheader process and a real ThreadManager (--threading)')
        if apt_target_platform not in apt_target_platform_3ds.POLICIES:
            raise ValueError(f'unknown apt-target-platform policy {apt_target_platform!r} '
                             '(known: ' + ', '.join(apt_target_platform_3ds.POLICIES) + ')')
        if apt_target_platform != 'none' and (
                not service_handles_3ds.apt_enabled(service_handles)
                or srv_protocol != 'app-notifications'
                or mode not in self.SRV_MODES or thread_context != 'kernel-tls'
                or process_state is None or threading == 'none'
                or apt_init != 'application-first' or apt_lock == 'none'):
            # Command 0x101 is answered in the real post-Initialize scene: it needs
            # the real registered APT:A backend/session (typed owner + shared
            # replaceable provider), the ApplicationFirst slot, the srv: process
            # identity, the running kernel-TLS thread/manager and the exheader
            # process record. Nothing here is enabled implicitly.
            raise ValueError('apt-target-platform requires the real APT backend/session, '
                             'apt-lock/apt-init application-first, app-notifications srv '
                             'protocol, srv-connect, kernel-tls, an exheader process and a '
                             'real ThreadManager (--threading)')
        self.apt_target_platform = apt_target_platform
        self.apt_screen_capture = apt_screen_capture
        self.apt_init = apt_init
        self.mutex_waits = mutex_waits
        self.apt_lock = apt_lock
        self.service_handles = service_handles
        self.service_registry: dict[str, service_handles_3ds.ServiceEntry] = {}
        # The ONE shared ndm:u backend object of the explicit `apt-a-and-ndm-u`
        # profile; None in every other profile (no lazy creation anywhere).
        self.ndm_backend: NdmUserBackend | None = None
        # The ONE shared fs:USER backend of the explicit
        # `apt-a-and-ndm-u-and-fs-user` profile with its injected seams; None in
        # every other profile (never lazily created).
        self.fs_user_handler = fs_user_handler
        self.fs_user_filesystem_backend = fs_user_filesystem_backend
        self.fs_user_backend: FsUserBackend | None = None
        self.thread_waits = thread_waits
        self.threading = threading
        self.thread_manager: threading_3ds.ThreadManager | None = None
        self.handle_ops = handle_ops
        self.thread_ref_duplicates = 0
        self.thread_ref_closes = 0
        if system_clock not in self.SYSTEM_CLOCK_POLICIES:
            raise ValueError(f'unknown system clock policy {system_clock!r}')
        if (system_clock != 'none' and mode == 'none') or (clock_state is not None and system_clock == 'none'):
            raise ValueError('host-monotonic requires an active kernel and explicit system-clock policy')
        self.system_clock = system_clock
        self.clock_state = (clock_state if clock_state is not None else clock_3ds.MonotonicClock()) if system_clock != 'none' else None
        if mode not in ('none',) + self.ARBITER_MODES:
            raise ValueError(f'unknown kernel mode {mode!r}')
        if system_state is not None and mode not in self.MEMORY_QUERY_MODES:
            # The read-only config page must be registered in the guest VMA
            # model that is built (and cross-checked against the engine) only
            # in the memory-query family of modes; without that model the
            # page would have no proven mapping to stand behind.
            raise ValueError(
                f'system_state profile {system_state.profile!r} requires a kernel '
                'mode that carries the guest VMA model (' +
                ' or '.join(self.MEMORY_QUERY_MODES) + '); the read-only '
                'CONFIG_MEMORY page is registered in the map built from this '
                'run\'s real engine mappings')
        if thread_context not in ('none', 'kernel-tls'):
            raise ValueError(f'unknown thread context {thread_context!r}')
        if thread_context == 'kernel-tls' and mode not in self.ARBITER_MODES:
            raise ValueError('kernel-tls thread context requires an arbiter kernel mode')
        if fp_context not in FP_CONTEXTS:
            raise ValueError(f'unknown FP context policy {fp_context!r}')
        if fp_context != 'none' and thread_context != 'kernel-tls':
            raise ValueError('an FP context policy requires thread_context=kernel-tls '
                             '(the policy is recorded on the guest main thread)')
        if thread_queries not in THREAD_QUERIES:
            raise ValueError(f'unknown thread query policy {thread_queries!r} (known: '
                             + ', '.join(THREAD_QUERIES) + ')')
        if thread_queries != 'none' and thread_context != 'kernel-tls':
            # The answer comes from the real ThreadState of this kernel's one
            # thread; without that state there is nothing to answer from.
            raise ValueError(f'thread_queries={thread_queries!r} requires '
                             'thread_context=kernel-tls (SVC 0x37 is answered from the '
                             'real ThreadState created for the guest main thread)')
        if mode in self.PROCESS_INFO_MODES and process_state is None:
            raise ValueError(
                f'kernel mode {mode} requires a ProcessState parsed from the '
                'REAL exheader (--process-context ctr-exheader); without it SVC 0x2B '
                'would have to guess a kernel version/linear base')
        if process_state is not None and mode not in self.PROCESS_INFO_MODES:
            raise ValueError('a ProcessState is only valid with kernel mode '
                             + ' or '.join(self.PROCESS_INFO_MODES))
        if srv_protocol not in SRV_PROTOCOLS:
            raise ValueError(f'unknown srv protocol {srv_protocol!r} (known: '
                             + ', '.join(SRV_PROTOCOLS) + ')')
        if srv_protocol != 'none':
            # The command can only be answered on a REAL connected srv: session
            # (mode), with a process layout (process_state) and with a TLS
            # command buffer of this host's own thread (thread_context): every
            # one of them is required, none is assumed.
            if mode not in self.SRV_MODES:
                raise ValueError(f'srv_protocol={srv_protocol!r} requires kernel mode '
                                 + ' or '.join(self.SRV_MODES))
            if process_state is None:
                raise ValueError(f'srv_protocol={srv_protocol!r} requires a ProcessState '
                                 'parsed from the REAL exheader')
            if thread_context != 'kernel-tls':
                raise ValueError(f'srv_protocol={srv_protocol!r} requires '
                                 'thread_context=kernel-tls (the IPC command buffer '
                                 'lives in the guest thread TLS block)')
        if resource_limits not in self.RESOURCE_LIMIT_POLICIES:
            raise ValueError(f'unknown resource-limit policy {resource_limits!r} (known: '
                             + ', '.join(self.RESOURCE_LIMIT_POLICIES) + ')')
        if resource_limits != 'none':
            # The resource services are answered only on the current profile:
            # the srv-connect mode (a handle table + the VMA model), a real
            # ProcessState (the process the pseudo-handle names), the
            # old3ds-exheader system profile (the APPMEMALLOC capacity source)
            # and a ResourceLimit backing built from the real exheader category
            # and that capacity. The backing's ledger is seeded later by the
            # runner from THIS run's actual mappings; until then it cannot
            # answer a Commit query.
            if mode not in self.RESOURCE_LIMIT_MODES:
                raise ValueError(f'resource_limits={resource_limits!r} requires kernel mode '
                                 + ' or '.join(self.RESOURCE_LIMIT_MODES))
            if process_state is None:
                raise ValueError(f'resource_limits={resource_limits!r} requires a ProcessState '
                                 'parsed from the REAL exheader')
            if system_state is None:
                raise ValueError(f'resource_limits={resource_limits!r} requires the '
                                 'old3ds-exheader system profile (the APPMEMALLOC '
                                 'capacity is its region size)')
            if resource_limit_state is None:
                raise ValueError(f'resource_limits={resource_limits!r} requires a '
                                 'ResourceLimit backing built from the real exheader '
                                 'category and the selected capacity')
            if resource_limit_state.category != resource_3ds.RESOURCE_LIMIT_CATEGORY_APPLICATION:
                raise ValueError(f'resource_limits={resource_limits!r} supports only the '
                                 'Application category (exheader category byte 0x00); '
                                 f'the supplied backing is category {resource_limit_state.category} '
                                 f"({resource_limit_state.category_name!r})")
        if (memory_control == 'application-linear' and resource_limit_state is not None
                and system_state is not None
                and resource_limit_state.capacity != system_state.sizes[0]):
            raise ValueError('application-linear physical capacity must match the selected APPLICATION profile')
        if memory_control not in self.MEMORY_CONTROL_POLICIES:
            raise ValueError(f'unknown memory-control policy {memory_control!r} (known: '
                             + ', '.join(self.MEMORY_CONTROL_POLICIES) + ')')
        if memory_control != 'none':
            # The memory service is answered only on the current profile:
            # the srv-connect mode (a handle table + the VMA model), a real
            # ProcessState whose exheader MISC descriptor names the
            # APPLICATION region (the owner-App check -- the resource-
            # category byte at 0x36F is a different field and never
            # substitutes), the old3ds-exheader system profile (the
            # APPMEMALLOC capacity) and a seeded Application ledger to
            # charge. The backing's ledger is seeded later by the runner
            # from THIS run's actual mappings; until then it cannot answer
            # a commit.
            if mode not in self.MEMORY_CONTROL_MODES:
                raise ValueError(f'memory_control={memory_control!r} requires kernel mode '
                                 + ' or '.join(self.MEMORY_CONTROL_MODES))
            if process_state is None:
                raise ValueError(f'memory_control={memory_control!r} requires a ProcessState '
                                 'parsed from the REAL exheader')
            if system_state is None:
                raise ValueError(f'memory_control={memory_control!r} requires the '
                                 'old3ds-exheader system profile (the APPMEMALLOC '
                                 'capacity is its region size)')
            if resource_limits != 'application-commit':
                raise ValueError(f'memory_control={memory_control!r} requires '
                                 "resource_limits='application-commit' (every successful "
                                 'commit charges that ledger)')
            if resource_limit_state is None:
                raise ValueError(f'memory_control={memory_control!r} requires a '
                                 'ResourceLimit backing built from the real exheader '
                                 'category and the selected capacity')
            if process_state.memory_region != MEMORY_REGION_APPLICATION:
                region = process_state.memory_region
                region_name = (MEMORY_REGION_NAMES.get(region)
                                if region is not None else None)
                raise ValueError(
                    f'memory_control={memory_control!r} supports only a process '
                    'whose exheader MISC descriptor names the APPLICATION '
                    'memory region (kernel.h:87-91); the supplied ProcessState '
                    f'names region {region} ({region_name!r})')
        self.mode = mode
        self.thread_context = thread_context
        self.fp_context = fp_context
        self.thread_queries = thread_queries
        self.process_state = process_state
        self.srv_protocol = srv_protocol
        # The explicit old3ds-exheader system profile (None = the accepted
        # baseline, which maps no CONFIG_MEMORY page and still stops at the
        # unmapped read of 0x1FF80040). The runner maps the page, guards its
        # reads with the known-byte mask and reports the field provenance.
        self.system_memory_state = system_state
        # The resource-limit policy and the per-category backing object this
        # kernel answers 0x38/0x3A/0x23 from. None keeps the accepted
        # baseline: every resource service stays an unhandled boundary.
        self.resource_limits = resource_limits
        self.resource_limit_state = resource_limit_state
        # The memory-control policy and whether SVC 0x01 ControlMemory is
        # answered (the opt-in application-commit policy) or stays an
        # unhandled fail-closed boundary.
        self.memory_control = memory_control
        self.application_physical_pool: physical_3ds.ApplicationPool | None = None
        self.application_physical_seed: dict | None = None
        # Thread identities THIS kernel has handed out. Created with the thread
        # context, because that is when the one ThreadState exists; the id is
        # allocated ONCE there (never per query).
        self.thread_id_allocator: ThreadIdAllocator | None = (
            ThreadIdAllocator() if thread_context == 'kernel-tls' else None)
        self.thread_id_queries = 0
        # Synthetic process identity: allocated ONCE at process creation (i.e.
        # here), stable for the kernel's lifetime. Only srv_protocol runs need
        # it, so no other mode grows a PID it never uses.
        self.pid_allocator: SyntheticPidAllocator | None = None
        self.process_identity: ProcessIdentity | None = None
        if srv_protocol != 'none':
            self.pid_allocator = SyntheticPidAllocator()
            self.process_identity = ProcessIdentity(
                self.pid_allocator.allocate(), self.pid_allocator,
                'Kernel3DS construction (this host guest kernel\'s process creation)')
        self.sync_requests_answered = 0
        self.sync_requests_refused = 0
        self.handles = HandleTable(capacity) if mode in self.ARBITER_MODES else None
        self.thread_state: ThreadState | None = None
        # Guest VMA model, attached by the runner only for
        # 'minimal-memory-query'; None means SVC 0x02 has nothing to answer
        # from and must fail closed.
        self.memory_map: GuestMemoryMap | None = None
        self.query_count = 0
        self.process_info_count = 0
        # Resource-limit service counters (the opt-in application-commit policy):
        # 0x38 queries, 0x3A value queries and 0x23 closes actually answered.
        self.resource_limit_queries = 0
        self.resource_limit_value_queries = 0
        self.resource_limit_closes = 0
        # Memory-control service counter (the opt-in application-commit
        # policy): 0x01 COMMIT operations actually answered and mapped.
        self.memory_control_commits = 0
        # Named ports registered in THIS guest kernel. Empty except in the
        # explicit minimal-srv-connect mode, and never auto-filled with names
        # the run has not proven: a name other than 'srv:' is unknown here.
        self.named_ports: dict[str, NamedPort] = {}
        self.connect_count = 0
        if mode in self.SRV_MODES:
            # This host kernel registers the one port the run actually asks
            # for. The server-side object is bound at registration, so a
            # connect always has a real owner for the new server session.
            self.register_named_port(SRV_PORT_NAME, SRV_PORT_MAX_SESSIONS,
                                     SRV_PORT_CAPACITY_SOURCE,
                                     server_backend=SrvServerService(srv_protocol))
        if srv_protocol == 'app-notifications':
            service = self.srv_service()
            if service is None or self.process_identity is None or process_state is None:
                raise ValueError('app-notifications requires existing service/process identity')
            registry = notification_3ds.ProcessRegistry(notification_3ds.LAUNCH_POLICY)
            registry.register_launch(self.process_identity.pid, process_state.service_acl_raw)
            service.notification_registry = registry
        if service_handles in service_handles_3ds.APT_PROFILES:
            transport = NamedPort('APT:A', 2, 'AZ_apt_a.cpp:10-14/AZ_apt.h:31-32 MaxAPTSessions=2',
                                  server_backend=APTServerService(
                                      apt_lock, apt_init, self.apt_parameters,
                                      self.apt_screen_capture, self.apt_target_platform))
            self.service_registry['APT:A'] = service_handles_3ds.ServiceEntry(
                transport, service_handles_3ds.APT_DESCRIPTOR)
            service = self.srv_service()
            assert service is not None
            service.commands_implemented = (1, 2, 5)
        if service_handles_3ds.ndm_enabled(service_handles):
            # The explicit SUPERSET adds exactly ONE more SM service: the typed
            # ndm:u endpoint of ndm_service_3ds. The single backend object is bound
            # to the registry transport here and shared by every session; no APT
            # object, permission, counter or public named port is touched.
            self.ndm_backend = NdmUserBackend(self.ndm_daemons)
            ndm_transport = NamedPort(ndm_service_3ds.SERVICE_NAME,
                                      ndm_service_3ds.MAX_SESSIONS,
                                      ndm_service_3ds.MAX_SESSIONS_SOURCE,
                                      server_backend=self.ndm_backend)
            self.service_registry[ndm_service_3ds.SERVICE_NAME] = service_handles_3ds.ServiceEntry(
                ndm_transport, service_handles_3ds.NDM_DESCRIPTOR)
        if service_handles_3ds.fs_user_enabled(service_handles):
            # The next explicit SUPERSET adds exactly ONE more SM service: the typed
            # fs:USER endpoint (azahar fs_user.cpp:1799-1800, 30 sessions). Its ONE
            # backend object (with the injected handler / future filesystem backend)
            # is bound here and shared by every session; it is NOT a public
            # named port, so svcConnectToPort cannot reach it.
            self.fs_user_backend = FsUserBackend(
                self.fs_user_handler, self.fs_user_filesystem_backend,
                self.fs_user_client_registration,
                self.fs_user_priority_controller)
            fs_transport = NamedPort(fs_service_3ds.SERVICE_NAME,
                                     fs_service_3ds.MAX_SESSIONS,
                                     fs_service_3ds.MAX_SESSIONS_SOURCE,
                                     server_backend=self.fs_user_backend)
            self.service_registry[fs_service_3ds.SERVICE_NAME] = service_handles_3ds.ServiceEntry(
                fs_transport, service_handles_3ds.FS_USER_DESCRIPTOR)

    def register_named_port(self, name: str, max_sessions: int,
                            max_sessions_source: str,
                            server_backend: SrvServerService,
                            create_pc: int | None = None,
                            create_insn_count: int | None = None) -> NamedPort:
        """Register ONE named port with its server-side service object.

        Only the minimal-srv-connect mode has named ports. A port is never
        registered implicitly for a name the run has not proven, and the server
        object must be supplied explicitly: connecting to a name with no server
        backend is refused rather than fabricated.
        """
        if self.mode not in self.SRV_MODES:
            raise ValueError('named ports exist only in kernel mode '
                             + ' or '.join(self.SRV_MODES))
        if not isinstance(name, str) or not name:
            raise ValueError('a named port needs a non-empty name')
        if len(name) > PORT_NAME_MAX_LENGTH:
            raise ValueError(f'port name {name!r} exceeds {PORT_NAME_MAX_LENGTH} '
                             'characters (azahar svc.cpp:644)')
        if '\x00' in name:
            raise ValueError('a port name cannot contain NUL')
        if name in self.named_ports:
            raise ValueError(f'named port {name!r} is already registered')
        if not isinstance(max_sessions, int) or max_sessions < 1:
            raise ValueError(f'max_sessions must be a positive int, got {max_sessions!r}')
        if not isinstance(server_backend, SrvServerService):
            raise TypeError('a named port needs a real server-side service object')
        port = NamedPort(name, max_sessions, max_sessions_source, server_backend,
                         create_pc, create_insn_count)
        self.named_ports[name] = port
        return port

    def owner_record(self) -> dict:
        """Owner-process state attached to every session this kernel creates."""
        ps = self.process_state
        rec = {
            'process_handle_pseudo_current': hex(CUR_PROCESS_HANDLE),
            'process_state_source': ('ProcessState parsed from the REAL exheader'
                                     if ps is not None else 'no ProcessState attached'),
            'kernel_version': hex(ps.kernel_version) if ps is not None else None,
            'linear_base': hex(ps.linear_base) if ps is not None else None,
        }
        identity = self.process_identity
        if identity is not None:
            rec['host_pid'] = hex(identity.pid)
            rec['host_pid_provenance'] = ('synthetic PID from this host kernel\'s own '
                                          'process identity allocation; NOT '
                                          'exheader-derived and NOT a retail PID')
        return rec

    @property
    def srv_commands_implemented(self) -> list[int]:
        """The srv: commands this kernel can actually reply to (ids only)."""
        if self.srv_protocol == 'none':
            return []
        if self.service_handles != 'none':
            return [1, 2, 5]
        return [1, 2] if self.srv_protocol == 'app-notifications' else [srv_ipc.SRV_COMMAND_REGISTER_CLIENT]

    def srv_service(self) -> SrvServerService | None:
        port = self.named_ports.get(SRV_PORT_NAME)
        return port.server_backend if port is not None else None

    def refuse_send_sync_request(self, reason: str, detail: str,
                                 **extra) -> SyncRequestAnswer:
        """Record a refusal the RUNNER detected while reading the request.

        Used when the command buffer itself cannot be turned into a snapshot
        (the header is not fully guest-written, the declared span is oversize).
        It keeps the request/refusal counters truthful instead of reporting a
        second, less precise cause.
        """
        self.sync_requests_refused += 1
        service = self.srv_service()
        if service is not None:
            service.refused_requests += 1
        return SyncRequestAnswer.refuse(reason, detail, **extra)

    def answer_send_sync_request(self, session: object,
                                 snapshot: srv_ipc.RequestSnapshot | None,
                                 uc=None) -> SyncRequestAnswer:
        """Answer (or refuse) ONE ``srv:`` IPC request -- pure, no guest memory.

        Only reached in an opted-in ``srv_protocol`` run; the caller has already
        resolved the SVC 0x32 handle and read the request snapshot from the
        client thread's TLS command buffer. An ``ok`` answer carries the reply
        plan the caller writes into the command buffer; a refusal carries the
        record the caller stops the run with and NO reply.
        """
        # Local import: apt_glance_3ds imports this module at its top, so a
        # module-import-time reference here would create a cycle.
        import apt_glance_3ds  # noqa: PLC0415 - deliberate cycle-breaking local import
        if self.srv_protocol == 'none':
            self.sync_requests_refused += 1
            return SyncRequestAnswer.refuse(
                'srv_protocol_disabled',
                'no srv: command is enabled in this kernel: the run has to stop at '
                'the IPC request without a reply')
        if session is None:
            self.sync_requests_refused += 1
            return SyncRequestAnswer.refuse(
                'unknown_session_handle',
                'SVC 0x32 R0 is not an open ClientSession of this process; refusing '
                'to parse or answer an IPC request on an unknown handle')
        if not isinstance(session, ClientSession):
            # A real kernel object that is NOT a session (e.g. an AddressArbiter)
            # cannot carry an IPC request: refused by KIND, never guessed.
            self.sync_requests_refused += 1
            return SyncRequestAnswer.refuse(
                'wrong_handle_kind',
                'SVC 0x32 R0 names a kernel object that is not a ClientSession; only '
                'a session can carry an IPC request',
                object_type=getattr(session, 'type', None))
        if session.closed:
            self.sync_requests_refused += 1
            return SyncRequestAnswer.refuse(
                'session_closed',
                'the ClientSession behind R0 is closed; no reply is written',
                session_id=session.session_id)
        if (self.service_handles != 'none'
                and isinstance(session.server_session.port.server_backend, APTServerService)):
            if (self.apt_lock != 'none' and snapshot is not None and snapshot.header.value is not None
                    and snapshot.header.value >> 16 == 1):
                lock_checked = apt_lock_3ds.prepare(self, session, snapshot)
                if not lock_checked['ok']:
                    return SyncRequestAnswer.refuse(lock_checked['reason'], 'GetLockHandle attr0 prerequisites failed; no reply', service_name='APT:A')
                answer = SyncRequestAnswer(True, session=session)
                answer.apt_lock = lock_checked['plan']
                return answer
            if (self.apt_init != 'none' and snapshot is not None and snapshot.header.value is not None
                    and snapshot.header.value >> 16 == 2):
                init_checked = apt_init_3ds.prepare(self, session, snapshot)
                if not init_checked['ok']:
                    return SyncRequestAnswer.refuse(init_checked['reason'], 'Initialize first application prerequisites failed; no reply', service_name='APT:A')
                answer = SyncRequestAnswer(True, session=session)
                answer.apt_init = init_checked['plan']
                return answer
            if (self.apt_parameters != 'none' and snapshot is not None and snapshot.header.known
                    and snapshot.header.value is not None and snapshot.header.value >> 16 == 0xE):
                glance_checked = apt_glance_3ds.prepare(self, session, snapshot, uc)
                if not glance_checked['ok']:
                    # Charge the SAME one refusal this request would have received
                    # as unimplemented, but report the precise prerequisite reason.
                    refusal = self.refuse_apt_request(session, snapshot)
                    refusal.reason = glance_checked['reason']
                    refusal.detail = ('GlanceParameter ApplicationFirst Wakeup subset prerequisites '
                                      'failed; no Result, reply, handle or guest state fabricated')
                    refusal.failclosed = {**(refusal.failclosed or {}),
                        'reason': glance_checked['reason'], 'detail': refusal.detail,
                        'known_command_label': 'GlanceParameter',
                        'glance_prepare_reason': glance_checked['reason']}
                    return refusal
                answer = SyncRequestAnswer(True, session=session)
                answer.apt_glance = glance_checked['plan']
                return answer
            if (self.apt_screen_capture != 'none' and snapshot is not None and snapshot.header.known
                    and snapshot.header.value is not None and snapshot.header.value >> 16 == 0x55):
                capture_checked = apt_screen_capture_3ds.prepare(self, session, snapshot)
                if not capture_checked['ok']:
                    # Charge the SAME one refusal this request would have received
                    # as unimplemented, but report the precise prerequisite reason.
                    refusal = self.refuse_apt_request(session, snapshot)
                    refusal.reason = capture_checked['reason']
                    refusal.detail = ('SetScreenCapturePostPermission zero-input subset '
                                      'prerequisites failed; no Result, reply or shared-module '
                                      'write fabricated')
                    refusal.failclosed = {**(refusal.failclosed or {}),
                        'reason': capture_checked['reason'], 'detail': refusal.detail,
                        'known_command_label': 'SetScreenCapturePostPermission',
                        'screen_capture_prepare_reason': capture_checked['reason']}
                    return refusal
                answer = SyncRequestAnswer(True, session=session)
                answer.apt_screen_capture = capture_checked['plan']
                return answer
            if (self.apt_target_platform != 'none' and snapshot is not None
                    and snapshot.header.known and type(snapshot.header.value) is int
                    and snapshot.header.value >> 16 == 0x101):
                target_checked = apt_target_platform_3ds.prepare(self, session, snapshot, uc)
                if not target_checked['ok']:
                    # Charge the SAME one refusal this request would have received
                    # as unimplemented, but report the precise prerequisite reason.
                    refusal = self.refuse_apt_request(session, snapshot)
                    refusal.reason = target_checked['reason']
                    refusal.detail = ('GetTargetPlatform declared effective-target subset '
                                      'prerequisites failed; no Result, reply or provider '
                                      'state fabricated')
                    refusal.failclosed = {**(refusal.failclosed or {}),
                        'reason': target_checked['reason'], 'detail': refusal.detail,
                        'known_command_label': 'GetTargetPlatform',
                        'target_platform_prepare_reason': target_checked['reason']}
                    return refusal
                answer = SyncRequestAnswer(True, session=session)
                answer.apt_target_platform = target_checked['plan']
                return answer
            return self.refuse_apt_request(session, snapshot)
        if (service_handles_3ds.fs_user_enabled(self.service_handles)
                and isinstance(session.server_session.port.server_backend, FsUserBackend)):
            # fs:USER answers through the ONE replaceable FsUserCommandHandler of
            # the shared backend. The default FailClosed handler refuses every
            # command before any state change; no reply/Result/guest byte exists.
            return self.answer_fs_user_request(session, snapshot)
        if (service_handles_3ds.ndm_enabled(self.service_handles)
                and isinstance(session.server_session.port.server_backend, NdmUserBackend)):
            # ndm:u answers through the ONE replaceable daemon controller. The
            # default FailClosedBackend refuses every command before any state
            # change; azahar-override-all-state accepts only the exact 0x14/0xF
            # request and returns a read-only plan for the deferred transaction.
            return self.answer_ndm_request(session, snapshot)
        if session.port_name != SRV_PORT_NAME:
            self.sync_requests_refused += 1
            return SyncRequestAnswer.refuse(
                'not_the_srv_port',
                f'this session is connected to {session.port_name!r}, not to '
                f'{SRV_PORT_NAME!r}; the implemented protocol belongs to the srv: '
                'endpoint only',
                port_name=session.port_name)
        owner_pid = session.server_session.owner_pid
        if (self.service_handles != 'none' and snapshot is not None and snapshot.header.value is not None
                and snapshot.header.value >> 16 == 5):
            prepared = service_handles_3ds.prepare(self, session, snapshot)
            if not prepared['ok']:
                return SyncRequestAnswer.refuse(prepared['reason'], 'GetServiceHandle success subset refused; no reply', **{k: v for k, v in prepared.items() if k != 'reason'})
            answer = SyncRequestAnswer(True, session=session, bound_pid=owner_pid)
            answer.service_handle = prepared['plan']
            answer.service_authorization = prepared['authorization']
            return answer
        if (self.srv_protocol == 'app-notifications' and snapshot is not None
                and snapshot.header.value is not None and snapshot.header.value >> 16 == 2):
            return self.prepare_enable_notification(session, snapshot)
        decision = srv_ipc.evaluate_register_client(snapshot, owner_pid)
        service = self.srv_service()
        if service is not None:
            service.requests_received += 1
        if not decision.ok:
            self.sync_requests_refused += 1
            if service is not None:
                service.refused_requests += 1
            return SyncRequestAnswer(False, reason=decision.reason,
                                     detail=decision.detail, decision=decision,
                                     session=session, failclosed=decision.record)
        if decision.reply is None or decision.translated_words is None or owner_pid is None:
            raise AssertionError('internal: RegisterClient decision without a plan')
        # The ONE state change Luma performs: bind the session to the caller
        # PID (a repeat legal command overwrites the same value).
        session.server_session.bind_pid(owner_pid)
        session.replies_sent += 1
        session.server_session.requests_serviced += 1
        self.sync_requests_answered += 1
        if service is not None:
            service.replies_sent += 1
        return SyncRequestAnswer(True, decision=decision, session=session,
                                 bound_pid=owner_pid)

    def service_endpoint_identity(self, session: object) -> dict:
        if (isinstance(session, ClientSession)
                and isinstance(session.server_session.port.server_backend, APTServerService)):
            entry = self.service_registry.get('APT:A')
            backend = session.server_session.port.server_backend
            # The backend is the authoritative list of what this APT:A endpoint can
            # actually answer (1 GetLockHandle / 2 Initialize / 0xE GlanceParameter /
            # 0x55 SetScreenCapturePostPermission), including the enabled policies.
            return {'service_name': 'APT:A',
                    'implemented_commands': list(backend.commands_implemented),
                    'registered_peer_backend': bool(entry is not None and session.port is entry.transport
                                                    and session.server_session.port is entry.transport),
                    'known_command_labels': dict(backend.known_command_labels)}
        if (isinstance(session, ClientSession)
                and isinstance(session.server_session.port.server_backend, FsUserBackend)):
            entry = self.service_registry.get(fs_service_3ds.SERVICE_NAME)
            backend = session.server_session.port.server_backend
            return {'service_name': fs_service_3ds.SERVICE_NAME,
                    'implemented_commands': list(backend.commands_implemented),
                    'registered_peer_backend': bool(entry is not None and session.port is entry.transport
                                                    and session.server_session.port is entry.transport),
                    'known_command_labels': dict(backend.known_command_labels)}
        if (isinstance(session, ClientSession)
                and isinstance(session.server_session.port.server_backend, NdmUserBackend)):
            entry = self.service_registry.get(ndm_service_3ds.SERVICE_NAME)
            backend = session.server_session.port.server_backend
            return {'service_name': ndm_service_3ds.SERVICE_NAME,
                    'implemented_commands': list(backend.commands_implemented),
                    'registered_peer_backend': bool(entry is not None and session.port is entry.transport
                                                    and session.server_session.port is entry.transport),
                    'known_command_labels': dict(backend.known_command_labels)}
        return {'service_name': 'srv:', 'implemented_commands': self.srv_commands_implemented}

    def _ndm_endpoint(self, session: object):
        """The typed ndm:u endpoint of ``session`` and whether this process owns it."""
        entry = self.service_registry.get(ndm_service_3ds.SERVICE_NAME)
        backend = entry.transport.server_backend if entry is not None else None
        if not isinstance(session, ClientSession):
            return entry, backend, False
        peer = session.server_session
        owned = (entry is not None and session.port is entry.transport
                 and peer.port is entry.transport
                 and isinstance(backend, NdmUserBackend) and backend.owns(session)
                 and self.handles is not None and self.handles.lookup(session.handle) is session
                 and self.process_identity is not None
                 and session.owner_pid == self.process_identity.pid
                 and peer.owner_pid == self.process_identity.pid)
        return entry, backend, owned

    def _fs_user_endpoint(self, session: object):
        """The typed fs:USER endpoint of ``session`` and whether this process owns it."""
        entry = self.service_registry.get(fs_service_3ds.SERVICE_NAME)
        backend = entry.transport.server_backend if entry is not None else None
        if not isinstance(session, ClientSession):
            return entry, backend, False
        peer = session.server_session
        owned = (entry is not None and session.port is entry.transport
                 and peer.port is entry.transport
                 and isinstance(backend, FsUserBackend) and backend.owns(session)
                 and self.handles is not None and self.handles.lookup(session.handle) is session
                 and self.process_identity is not None
                 and session.owner_pid == self.process_identity.pid
                 and peer.owner_pid == self.process_identity.pid)
        return entry, backend, owned

    def answer_fs_user_request(self, session: ClientSession,
                               snapshot: srv_ipc.RequestSnapshot | None) -> SyncRequestAnswer:
        """Ask the injected handler for a decision; never writes state or a reply.

        ``prepare_rpc`` is READ-ONLY: it charges the received counter and calls
        the ONE handler. The default handler refuses every command; a handler
        that returns an ``ok`` plan is refused anyway by this round (the plan
        shape is not committed), so no reply, no Result code, no Initialize, no
        archive/RomFS mount and no guest byte can be produced here.
        """
        entry, backend, owned = self._fs_user_endpoint(session)
        command = (snapshot.header.value >> 16 if snapshot is not None
                   and snapshot.header.known and type(snapshot.header.value) is int
                   else None)
        if (self.fs_user_init == fs_service_3ds.FS_INIT_POLICY_SDK_CALLER
                and command == fs_service_3ds.INITIALIZE_WITH_SDK_VERSION):
            # The ONE opt-in business command of this profile: a typed, sealed
            # plan is prepared READ-ONLY here; the runner commits it outside
            # emu_start (fs_registration_boot) if and only if it verifies.
            return self.answer_fs_user_registration(session, snapshot, entry, backend,
                                                    owned, command)
        if (self.fs_user_priority_policy != 'none'
                and command == fs_service_3ds.SET_PRIORITY):
            # The ONE opt-in FS-service priority command: a typed, sealed plan is
            # prepared READ-ONLY here (the controller's own methods only run in
            # the stopped-engine protected region); the runner commits it outside
            # emu_start (fs_priority_boot) if and only if it verifies.
            return self.answer_fs_user_priority(session, snapshot, entry, backend,
                                                owned, command)
        if not owned or not isinstance(backend, FsUserBackend):
            self.sync_requests_refused += 1
            return SyncRequestAnswer.refuse(
                'foreign_fs_user_session',
                ('the session is not an owned open fs:USER client session of this '
                 'process; no FS state is touched'),
                service_name=fs_service_3ds.SERVICE_NAME, known_command_label=None,
                command_id=command, implemented_commands=[],
                registered_peer_backend=False, no_error_reply_fabricated=True,
                reply_sent=False, service_identity=self.service_endpoint_identity(session))
        decision = backend.prepare_rpc(snapshot)
        self.sync_requests_refused += 1
        backend.refused_requests += 1
        label = (backend.known_command_labels.get(str(command))
                 if command is not None else None)
        reason = decision.get('reason') or 'fs_user_command_unimplemented'
        detail = decision.get('detail') or (
            'fs:USER business RPC is not modeled: registration + session '
            'lifecycle only; no reply, Result code, initialized flag, archive, '
            'RomFS mount or file I/O is fabricated')
        internal = decision.get('internal_error') is True
        extra: dict = {'fs_user_policy': self.fs_user_handler_policy(),
                       'initialized': None,
                       'handler': fs_service_3ds.handler_record(backend.fs_user_handler),
                       'service_identity': self.service_endpoint_identity(session)}
        if internal:
            # A host-side handler defect (exception / illegal decision / readonly
            # contract violation). It is NOT a guest or platform boundary: the
            # state was restored (or its restoration is honestly unknown) and
            # code_boot turns this into a TOOL ERROR, never an accepted stop.
            extra.update({'fs_user_internal_error': True,
                          'fs_user_state_mutated': decision.get('state_mutated'),
                          'fs_user_state_restored': decision.get('state_restored'),
                          'fs_user_handler_error': decision.get('error'),
                          'fs_user_invalid_decision': decision.get('invalid_decision')})
        elif decision.get('ok'):
            # A plan is NOT implemented by this round: refuse WITHOUT a reply and
            # keep the plan out of the guest-visible state entirely. This is the
            # explicit "unimplemented", never a success.
            reason, detail = ('fs_user_command_plan_unsupported',
                              'an fs:USER command plan was prepared but this round '
                              'commits no FS business action; no reply is written')
        return SyncRequestAnswer.refuse(
            reason, detail,
            service_name=fs_service_3ds.SERVICE_NAME, known_command_label=label,
            command_id=decision.get('command_id', command),
            implemented_commands=list(backend.commands_implemented),
            registered_peer_backend=True, no_error_reply_fabricated=True,
            reply_sent=False, **extra)

    def _fs_user_endpoint_context(self, session, entry, backend, *,
                                  require_program_id: bool):
        """Build the sealed caller context from the LIVE graph, or None.

        Nothing is inferred from the request: a session that is not the exact
        owned pair of this backend, a handle that does not resolve to the same
        object, a foreign owner PID, or a thread manager whose current thread is
        not the primary Running kernel-TLS thread all yield None (refused).

        ``require_program_id`` is the ONLY difference between the two FS seams:
        the 0x861 registration resolves the caller's program id and therefore
        needs the frozen ProcessState program id, while the pinned 0x862
        SetPriority handler touches the FS service OBJECT only and needs no
        program id at all.
        """
        if (entry is None or not isinstance(session, ClientSession)
                or not isinstance(backend, FsUserBackend)
                or entry.transport.server_backend is not backend
                or not backend.owns(session)):
            return None
        peer = session.server_session
        ref = backend.handoff_refs.get(peer.session_id)
        identity, state = self.process_identity, self.process_state
        handles, manager, primary = self.handles, self.thread_manager, self.thread_state
        if (ref is None or identity is None or state is None or handles is None
                or manager is None or primary is None):
            return None
        if (session.port is not entry.transport or peer.port is not entry.transport
                or peer.client_session is not session
                or ref.client_session is not session or ref.server_session is not peer):
            return None
        try:
            if handles.lookup(session.handle) is not session:
                return None
        except Exception:  # noqa: BLE001 - an unresolvable handle is not trusted
            return None
        if (type(identity.pid) is not int
                or session.owner_pid != identity.pid or peer.owner_pid != identity.pid):
            return None
        if (manager.primary is not primary or manager.current_id != primary.thread_id
                or manager.status.get(manager.current_id) != 'Running'):
            return None
        if require_program_id and state.program_id is None:
            return None
        return TrustedCallContext(
            kernel=self, profile=self.service_handles, entry=entry, backend=backend,
            session=session, server_session=peer, ref=ref,
            process_identity=identity, process_state=state, handles=handles,
            manager=manager, primary=primary)

    def _fs_user_registration_context(self, session, entry, backend):
        """The 0x861 caller context (the frozen program id is REQUIRED)."""
        return self._fs_user_endpoint_context(session, entry, backend,
                                              require_program_id=True)

    def prepare_fs_user_registration(self, session, snapshot) -> dict:
        """Prepare the typed 0x861 plan (READ-ONLY; no resolver, no write)."""
        def refuse(reason: str, detail: str, **extra) -> dict:
            return {'ok': False, 'reason': reason, 'detail': detail,
                    'internal_error': False, **extra}

        if self.fs_user_init != fs_service_3ds.FS_INIT_POLICY_SDK_CALLER:
            return refuse('fs_user_registration_profile_disabled',
                          'the fs-user-init registration profile is not enabled')
        if not service_handles_3ds.fs_user_enabled(self.service_handles):
            return refuse('fs_user_registration_profile_unsupported',
                          'the typed fs:USER endpoint requires the superset '
                          'service-handles profile')
        entry = self.service_registry.get(fs_service_3ds.SERVICE_NAME)
        backend = entry.transport.server_backend if entry is not None else None
        if (backend is not self.fs_user_backend or not isinstance(backend, FsUserBackend)):
            return refuse('fs_user_registration_backend_unavailable',
                          'the live registered fs:USER backend is not this kernel backend')
        context = self._fs_user_registration_context(session, entry, backend)
        if context is None:
            return refuse('fs_user_registration_untrusted_call_context',
                          'the caller is not the live owned session/thread/process of '
                          'this kernel, so no PID or program id may be resolved')
        checked = fs_service_3ds.validate_initialize_with_sdk_version(snapshot)
        if not checked['ok']:
            return checked
        registration = backend.registration_backend
        if not registration.supports(checked['command_id']):
            return refuse('fs_user_registration_backend_unimplemented',
                          'the injected registration backend implements no 0x861 '
                          'client registration; no reply and no program id write')
        plan = FsUserRegistrationPlan(
            command_id=checked['command_id'], header=checked['header'],
            sdk_version=checked['sdk_version'], descriptor=checked['descriptor'],
            raw_payload=checked['raw_payload'], address=checked['address'],
            words=checked['words'], snapshot=snapshot, session=session,
            server_session=session.server_session, entry=entry, backend=backend,
            ref=context.ref, registration=registration,
            resolver=getattr(registration, 'resolver', None), context=context,
            expected_pid=context.process_identity.pid,
            expected_program_id=context.process_state.program_id)
        before = registration.snapshot()
        try:
            decision = registration.prepare(plan)
        except Exception as error:  # noqa: BLE001 - a host defect is a TOOL error
            return {'ok': False, 'internal_error': True,
                    'reason': 'fs_user_registration_backend_error',
                    'detail': 'the injected registration backend raised while '
                              'preparing the read-only plan; no reply and no write',
                    'error': fs_service_3ds.safe_error_fields(error)}
        after = registration.snapshot()
        if not registration.same_state(before, after):
            restored = registration.restore(before)
            return {'ok': False, 'internal_error': True,
                    'reason': 'fs_user_registration_backend_contract_violation',
                    'detail': 'the registration backend changed its private state '
                              'while contracted to be read-only; it was restored '
                              '(or its restore could not be confirmed)',
                    'state_mutated': True, 'state_restored': restored}
        if not isinstance(decision, dict) or not isinstance(decision.get('ok'), bool):
            return {'ok': False, 'internal_error': True,
                    'reason': 'fs_user_registration_backend_invalid_decision',
                    'detail': "a registration decision must be a dict with a bool 'ok'"}
        if not decision['ok']:
            reason = decision.get('reason')
            if not isinstance(reason, str) or not reason:
                return {'ok': False, 'internal_error': True,
                        'reason': 'fs_user_registration_backend_invalid_decision',
                        'detail': 'a registration refusal needs a non-empty reason'}
            return refuse(fs_service_3ds.record_bound.bounded_text(
                              reason[:fs_service_3ds.HOSTILE_STR_CHAR_LIMIT]),
                          fs_service_3ds.record_bound.bounded_text(
                              str(decision.get('detail') or 'registration refused')
                              [:fs_service_3ds.HOSTILE_STR_CHAR_LIMIT]))
        return {'ok': True, 'plan': plan, 'internal_error': False}

    def answer_fs_user_registration(self, session, snapshot, entry, backend, owned,
                                    command) -> SyncRequestAnswer:
        """Answer exactly one 0x861 request with a typed deferred plan or a refusal."""
        label = 'InitializeWithSdkVersion'
        if not owned or not isinstance(backend, FsUserBackend):
            self.sync_requests_refused += 1
            return SyncRequestAnswer.refuse(
                'foreign_fs_user_session',
                ('the session is not an owned open fs:USER client session of this '
                 'process; no FS state is touched'),
                service_name=fs_service_3ds.SERVICE_NAME, known_command_label=label,
                command_id=command, implemented_commands=[],
                registered_peer_backend=False, no_error_reply_fabricated=True,
                reply_sent=False, service_identity=self.service_endpoint_identity(session))
        prepared = self.prepare_fs_user_registration(session, snapshot)
        extra: dict = {'fs_user_policy': self.fs_user_handler_policy(),
                       'initialized': None,
                       'handler': fs_service_3ds.handler_record(backend.fs_user_handler),
                       'registration_backend': fs_service_3ds.registration_record(
                           backend.registration_backend),
                       'service_identity': self.service_endpoint_identity(session)}
        if prepared.get('internal_error') is True:
            self.sync_requests_refused += 1
            backend.refused_requests += 1
            extra.update({'fs_user_internal_error': True,
                          'fs_user_state_mutated': prepared.get('state_mutated'),
                          'fs_user_state_restored': prepared.get('state_restored'),
                          'fs_user_handler_error': prepared.get('error')})
            return SyncRequestAnswer.refuse(prepared['reason'], prepared['detail'],
                                            reply_sent=False, **extra)
        if not prepared['ok']:
            self.sync_requests_refused += 1
            backend.refused_requests += 1
            return SyncRequestAnswer.refuse(prepared['reason'], prepared['detail'],
                                            reply_sent=False,
                                            registration_plan=None, **extra)
        answer = SyncRequestAnswer(True, session=session)
        answer.fs_user_registration = prepared['plan']
        return answer

    def prepare_fs_user_priority(self, session, snapshot) -> dict:
        """Prepare the typed 0x862 plan (PURE: zero replaceable-controller methods).

        This runs INSIDE the real SVC hook, so it is deliberately limited to the
        pure request validator, the static profile policy and the proof that the
        caller is the live owned fs:USER endpoint.  It calls NO replaceable
        controller method (not ``available``/``supports``/``prepare``/
        ``snapshot``/``same_state``/``restore``/``record_completion``/
        ``as_record``) and it neither restores nor loads any CPU/TLS context: the
        sealed plan only names the live controller, and every controller method
        runs later in the deferred ``fs_priority_boot.apply_transition`` region,
        after the engine stopped and after the full graph/CPU/TLS recovery
        baseline was captured.  A controller that mutates anything can therefore
        never do so from inside this hook.
        """
        def refuse(reason: str, detail: str, **extra) -> dict:
            return {'ok': False, 'reason': reason, 'detail': detail,
                    'internal_error': False, **extra}

        if self.fs_user_priority_policy == 'none':
            return refuse('fs_user_priority_profile_disabled',
                          'the fs-user-priority profile is not enabled')
        if not service_handles_3ds.fs_user_enabled(self.service_handles):
            return refuse('fs_user_priority_profile_unsupported',
                          'the typed fs:USER endpoint requires the superset '
                          'service-handles profile')
        entry = self.service_registry.get(fs_service_3ds.SERVICE_NAME)
        backend = entry.transport.server_backend if entry is not None else None
        if (backend is not self.fs_user_backend or not isinstance(backend, FsUserBackend)):
            return refuse('fs_user_priority_backend_unavailable',
                          'the live registered fs:USER backend is not this kernel backend')
        # The pinned SetPriority handler touches the FS service OBJECT only
        # (fs_user.cpp:1106-1115): no SDK version, no resolved caller program id
        # and no PID descriptor is required, so the context is built WITHOUT the
        # registration seam's frozen-program-id requirement.
        context = self._fs_user_endpoint_context(session, entry, backend,
                                                 require_program_id=False)
        if context is None:
            return refuse('fs_user_priority_untrusted_call_context',
                          'the caller is not the live owned session/thread/process of '
                          'this kernel, so no FS service priority may be written')
        checked = fs_service_3ds.validate_set_priority(snapshot)
        if not checked['ok']:
            return checked
        controller = backend.priority_controller
        request_bytes = b''.join(int(word).to_bytes(4, 'little')
                                 for word in checked['words'])
        plan = FsUserPriorityPlan(
            command_id=checked['command_id'], header=checked['header'],
            expected_priority=checked['priority'], address=checked['address'],
            words=checked['words'], request_bytes=request_bytes, snapshot=snapshot,
            session=session, server_session=session.server_session, entry=entry,
            backend=backend, ref=context.ref, controller=controller, context=context)
        return {'ok': True, 'plan': plan, 'internal_error': False}

    def answer_fs_user_priority(self, session, snapshot, entry, backend, owned,
                                command) -> SyncRequestAnswer:
        """Answer exactly one 0x862 request with a typed deferred plan or a refusal."""
        label = 'SetPriority'
        if not owned or not isinstance(backend, FsUserBackend):
            self.sync_requests_refused += 1
            return SyncRequestAnswer.refuse(
                'foreign_fs_user_session',
                ('the session is not an owned open fs:USER client session of this '
                 'process; no FS state is touched'),
                service_name=fs_service_3ds.SERVICE_NAME, known_command_label=label,
                command_id=command, implemented_commands=[],
                registered_peer_backend=False, no_error_reply_fabricated=True,
                reply_sent=False, service_identity=self.service_endpoint_identity(session))
        prepared = self.prepare_fs_user_priority(session, snapshot)

        def refusal_extra() -> dict:
            """Static refusal metadata only: NO replaceable method on ANY branch.

            A refusal record must not fabricate a provider's public record (an
            ``as_record`` call could mutate TLS/namespace/inactive SDK state or
            raise, and the SVC hook has no undo).  Only the static class name,
            the owned service identity and an explicit ``record_not_queried``
            marker are reported; a real public record is collected later (in the
            protected deferred region or after the halt) when that is safe.
            """
            handler_type = type(backend.fs_user_handler).__name__
            controller_type = type(backend.priority_controller).__name__
            return {'fs_user_policy': handler_type,
                    'initialized': None,
                    'handler': {'type': handler_type,
                                'record_not_queried': True},
                    'priority_backend': {'type': controller_type,
                                         'record_not_queried': True},
                    'service_identity': self.service_endpoint_identity(session)}

        if prepared.get('internal_error') is True:
            self.sync_requests_refused += 1
            backend.refused_requests += 1
            extra = refusal_extra()
            extra.update({'fs_user_internal_error': True,
                          'fs_user_state_mutated': prepared.get('state_mutated'),
                          'fs_user_state_restored': prepared.get('state_restored'),
                          'fs_user_handler_error': prepared.get('error')})
            return SyncRequestAnswer.refuse(prepared['reason'], prepared['detail'],
                                            reply_sent=False, **extra)
        if not prepared['ok']:
            self.sync_requests_refused += 1
            backend.refused_requests += 1
            return SyncRequestAnswer.refuse(prepared['reason'], prepared['detail'],
                                            reply_sent=False,
                                            fs_user_priority_plan=None,
                                            **refusal_extra())
        answer = SyncRequestAnswer(True, session=session)
        answer.fs_user_priority = prepared['plan']
        return answer

    def fs_user_handler_policy(self) -> str:
        backend = self.fs_user_backend
        if backend is None:
            return 'disabled'
        return getattr(backend.fs_user_handler, 'type', 'unknown')

    def answer_ndm_request(self, session: ClientSession,
                           snapshot: srv_ipc.RequestSnapshot | None) -> SyncRequestAnswer:
        """Ask the daemon controller for a decision; never writes state here.

        The controller is the replacement seam: ``prepare`` is read-only and the
        only accepted answer carries an ``ndm_override`` plan that the runner
        commits OUTSIDE ``emu_start`` (``ndm_daemons_boot``).  Every refusal keeps
        the published fail-closed boundary: no reply, no Result, no state change.
        """
        entry, backend, owned = self._ndm_endpoint(session)
        if not owned or not isinstance(backend, NdmUserBackend):
            self.sync_requests_refused += 1
            command = (snapshot.header.value >> 16 if snapshot is not None
                       and snapshot.header.known and snapshot.header.value is not None
                       else None)
            return SyncRequestAnswer.refuse(
                'foreign_ndm_session',
                'the session is not an owned open ndm:u client session of this '
                'process; no NDM state is touched',
                service_name=ndm_service_3ds.SERVICE_NAME, known_command_label=None,
                command_id=command, implemented_commands=[],
                registered_peer_backend=False, no_error_reply_fabricated=True,
                reply_sent=False, service_identity=self.service_endpoint_identity(session))
        backend.requests_received += 1
        decision = backend.daemon_controller.prepare(snapshot)
        command = (snapshot.header.value >> 16 if snapshot is not None
                   and snapshot.header.known and snapshot.header.value is not None
                   else None)
        if not decision.get('ok'):
            backend.refused_requests += 1
            self.sync_requests_refused += 1
            command = decision.get('command_id', command)
            label = (backend.known_command_labels.get(str(command))
                     if command is not None else None)
            return SyncRequestAnswer.refuse(
                decision['reason'], decision['detail'],
                service_name=ndm_service_3ds.SERVICE_NAME, known_command_label=label,
                command_id=command,
                implemented_commands=list(backend.commands_implemented),
                registered_peer_backend=True, no_error_reply_fabricated=True,
                reply_sent=False, ndm_daemons_policy=backend.daemon_policy,
                service_identity=self.service_endpoint_identity(session))
        answer = SyncRequestAnswer(True, session=session)
        answer.ndm_override = {'entry': entry, 'backend': backend,
                               'controller': backend.daemon_controller,
                               'decision': decision, 'snapshot': snapshot}
        return answer

    def refuse_ndm_request(self, session: ClientSession,
                           snapshot: srv_ipc.RequestSnapshot | None) -> SyncRequestAnswer:
        """Refuse EVERY ndm:u business command; no reply, no Result, no state.

        The Azahar source handlers are stubs, several have side effects and three
        are nullptrs whose host path rewrites the reply header and pushes Result
        0 (``service.cpp:155-183`` "ignore error" hack). None of that is adopted
        here: only the registration + session lifecycle are backed by the pinned
        source, so an NDM request is a true fail-closed boundary.
        """
        entry = self.service_registry.get(ndm_service_3ds.SERVICE_NAME)
        backend = entry.transport.server_backend if entry is not None else None
        peer = session.server_session
        owned = (entry is not None and session.port is entry.transport and peer.port is entry.transport
                 and isinstance(backend, NdmUserBackend) and backend.owns(session)
                 and self.handles is not None and self.handles.lookup(session.handle) is session
                 and self.process_identity is not None and session.owner_pid == self.process_identity.pid
                 and peer.owner_pid == self.process_identity.pid)
        self.sync_requests_refused += 1
        if owned and isinstance(backend, NdmUserBackend):
            backend.requests_received += 1
            backend.refused_requests += 1
        command = (snapshot.header.value >> 16 if snapshot is not None and snapshot.header.known
                   and snapshot.header.value is not None else None)
        return SyncRequestAnswer.refuse(
            'ndm_command_unimplemented' if owned else 'foreign_ndm_session',
            ('ndm:u business RPC is not modeled: registration + session lifecycle only; '
             'no reply, Result code, daemon state or completion is fabricated'),
            service_name=ndm_service_3ds.SERVICE_NAME,
            known_command_label=None,
            command_id=command,
            implemented_commands=(list(backend.commands_implemented)
                                  if isinstance(backend, NdmUserBackend) else []),
            registered_peer_backend=owned,
            no_error_reply_fabricated=True, reply_sent=False,
            service_identity=self.service_endpoint_identity(session))

    def refuse_apt_request(self, session: ClientSession,
                           snapshot: srv_ipc.RequestSnapshot | None) -> SyncRequestAnswer:
        entry = self.service_registry.get('APT:A')
        backend = entry.transport.server_backend if entry is not None else None
        peer = session.server_session
        owned = (entry is not None and session.port is entry.transport and peer.port is entry.transport
                 and isinstance(backend, APTServerService)
                 and backend.server_sessions.get(peer.session_id) is peer and peer.client_session is session
                 and not peer.closed and self.handles is not None and self.handles.lookup(session.handle) is session
                 and self.process_identity is not None and session.owner_pid == self.process_identity.pid
                 and peer.owner_pid == self.process_identity.pid)
        self.sync_requests_refused += 1
        if owned and isinstance(backend, APTServerService):
            backend.requests_received += 1
            backend.refused_requests += 1
        command = (snapshot.header.value >> 16 if snapshot is not None and snapshot.header.known
                   and snapshot.header.value is not None else None)
        names = APT_COMMAND_NAMES
        implemented = (list(backend.commands_implemented)
                       if isinstance(backend, APTServerService) else [])
        return SyncRequestAnswer.refuse('apt_command_unimplemented' if owned else 'foreign_apt_session',
            'APT:A request outside explicit subset; no reply or additional state fabricated',
            service_name='APT:A', known_command_label=names.get(str(command)) if command is not None else None,
            implemented_commands=implemented, registered_peer_backend=owned,
            service_identity=self.service_endpoint_identity(session))

    def complete_get_service_handle(self, answer: SyncRequestAnswer,
                                    write_reply: Callable[[srv_ipc.ReplyPlan], None], pc: int, count: int) -> dict:
        plan, session, handles = answer.service_handle, answer.session, self.handles
        if plan is None or plan.committed or session is None or handles is None:
            return {'ok': False, 'reason': 'invalid_service_transfer_transaction'}
        checked = service_handles_3ds.prepare(self, session, plan.snapshot)
        if not checked['ok'] or checked['plan'].entry is not plan.entry:
            return {'ok': False, 'reason': checked.get('reason', 'service_registration_changed')}
        entry = plan.entry
        before = entry.as_record()
        conn = entry.transport.connect(self.owner_record(), pc, count, plan.pid)
        if not conn['ok']:
            return {'ok': False, 'reason': 'service_capacity_would_block'}
        move = service_handles_3ds.OutgoingMove(conn['client'])
        next_handle = handles._next_handle
        obj = None
        try:
            obj = handles.allocate('ClientSession', pc, count, session=conn['client'])
            reply = srv_ipc.ReplyPlan(plan.address, (0x50042, 0, 0x10, obj.handle))
            move.consume(obj.handle)  # staged single transfer; published only if reply write verifies
            write_reply(reply)  # writer restores opaque bytes on failure, or reports unconfirmed recovery
        except Exception:
            if obj is not None:
                handles.close(obj.handle)
                del handles.objects[obj.handle]
                handles.created -= 1
                handles.closed -= 1
                handles._next_handle = next_handle
                # close() already released this capacity; rollback must not release another peer.
                entry.transport.sessions = [p for p in entry.transport.sessions if p[0] is not obj]
                entry.transport.total_connections -= 1
                entry.transport.rollbacks += 1
            else:
                entry.transport.rollback(conn)
            raise
        plan.committed = True
        transfer = move.as_record()
        entry.moves.append(transfer)
        entry.moves = entry.moves[-16:]
        session.replies_sent += 1
        session.server_session.requests_serviced += 1
        self.sync_requests_answered += 1
        service = self.srv_service()
        if service is not None:
            service.requests_received += 1
            service.replies_sent += 1
        return {'ok': True, 'handle': obj.handle, 'object': obj, 'reply': reply,
                'transfer': transfer, 'entry_before': before, 'entry_after': entry.as_record()}

    def prepare_enable_notification(self, session: ClientSession,
                                    snapshot: srv_ipc.RequestSnapshot) -> SyncRequestAnswer:
        def refuse(reason):
            return self.refuse_send_sync_request(reason, 'EnableNotification prerequisites unproven; no reply or shared handle')
        if (not snapshot.header.known or snapshot.header.value != notification_3ds.ENABLE_HEADER
                or snapshot.normal_words or snapshot.translate_words):
            return refuse('invalid_notification_request')
        if self.process_identity is None or self.handles is None or self.thread_state is None:
            return refuse('missing_notification_context')
        pid = self.process_identity.pid
        if (session.owner_pid != pid or session.server_session.owner_pid != pid
                or self.handles.lookup(session.handle) is not session
                or session.port is not self.named_ports.get(SRV_PORT_NAME)):
            return refuse('foreign_notification_session')
        if session.server_session.bound_pid != pid:
            return refuse('notification_session_not_bound_to_process')
        service = self.srv_service()
        registry = service.notification_registry if service is not None else None
        record = registry.records.get(pid) if registry is not None else None
        if record is None:
            return refuse('unregistered_notification_process')
        if (snapshot.command_buffer != self.thread_state.slot_base + IPC_COMMAND_BUFFER_OFFSET
                or snapshot.span_limit < 16):
            return refuse('invalid_notification_reply_span')
        answer = SyncRequestAnswer(True, session=session, bound_pid=pid)
        answer.notification = notification_3ds.EnablePlan(record, snapshot.command_buffer)
        return answer

    def complete_enable_notification(self, answer: SyncRequestAnswer,
                                     write_reply: Callable[[srv_ipc.ReplyPlan], None],
                                     pc: int, count: int) -> dict:
        """Kernel shared-handle translation; publish enabled state only after reply write.

        Caller must first prove the full16B TLS span writable and retain rollback
        bytes. The synchronous writer restores bytes on failure before raising.
        """
        plan, session, handles = answer.notification, answer.session, self.handles
        if plan is None or plan.committed or session is None or handles is None:
            return {'ok': False, 'reason': 'invalid_notification_transaction'}
        before = plan.record.as_record()
        ref = notification_3ds.SemaphoreRef(plan.record.semaphore, pc, count)
        next_handle = handles._next_handle
        try:
            handles.allocate('SemaphoreRef', pc, count, session=ref)
        except KernelLimitExceeded:
            return {'ok': False, 'reason': 'notification_handle_capacity'}
        reply = srv_ipc.ReplyPlan(plan.address, plan.reply_words(ref.handle))
        try:
            write_reply(reply)
        except Exception:
            handles.close(ref.handle)
            del handles.objects[ref.handle]
            handles.created -= 1
            handles.closed -= 1
            handles._next_handle = next_handle
            raise
        plan.record.notification_enabled = True
        plan.committed = True
        decision_record = {'action': 'reply', 'command_id': 2, 'reply': reply.as_record(),
                           'shared_handle_translation': {'descriptor': 0, 'mode': 'copy, not move',
                               'guest_handle': ref.handle, 'backing_before': before['notification_semaphore'],
                               'same_service_backing': ref.backing is plan.record.semaphore},
                           'process_before': before, 'process_after': plan.record.as_record()}
        answer.decision = srv_ipc.Decision('reply', None, 'EnableNotification shared reply', reply, None, decision_record)
        session.replies_sent += 1
        session.server_session.requests_serviced += 1
        self.sync_requests_answered += 1
        service = self.srv_service()
        if service is not None:
            service.requests_received += 1
            service.replies_sent += 1
        return {'ok': True, 'handle': ref.handle, 'ref': ref, 'reply': reply,
                'process_before': before, 'process_after': plan.record.as_record()}

    def attach_memory_map(self, memory_map: GuestMemoryMap) -> GuestMemoryMap:
        """Attach the VMA model the runner built from its REAL Unicorn
        mappings. Only the memory-query-capable modes may answer SVC 0x02."""
        if self.mode not in self.MEMORY_QUERY_MODES:
            raise ValueError(
                f'attach_memory_map requires a memory-query kernel mode, got {self.mode!r}')
        if not isinstance(memory_map, GuestMemoryMap):
            raise TypeError('memory_map must be a GuestMemoryMap')
        if not memory_map.finalized:
            raise ValueError('memory_map must be finalized before it is attached')
        self.memory_map = memory_map
        return memory_map

    def record_fp_context(self, actual: dict) -> dict:
        """Record the FP launch policy + actual engine readbacks on the thread.

        Called by the runner only after the CPACR/FPEXC writes and their
        readbacks actually happened. The record is the engine's truth; the
        policy text says explicitly that this is a host guest-kernel policy,
        not a captured real-3DS CPACR/FPEXC/FPSCR state.
        """
        if self.fp_context == 'none':
            raise ValueError('no FP context policy is enabled for this kernel')
        if self.thread_state is None:
            raise ValueError('record_fp_context requires an allocated main thread')
        record = {
            'policy': self.fp_context,
            'policy_source': FP_CONTEXT_POLICY[self.fp_context],
            'provenance': ('host guest-kernel launch policy, NOT a real-hardware capture; '
                           'the real 3DS entry CPACR/FPEXC/FPSCR values were not captured'),
            **actual,
        }
        return self.thread_state.set_fp_context(record)

    def allocate_main_thread(self, used_ranges: list[tuple[int, int]] | None = None,
                             candidate: int = TLS_DEFAULT_PAGE_BASE) -> ThreadState:
        """Pick this guest kernel's TLS page for the main thread and create its
        ThreadState.

        The page is a host allocation for THIS simulated guest kernel -- not a
        captured real-3DS address. The candidate page must not overlap any
        already-mapped range of the boot image (text/rodata/data/BSS/stack);
        on overlap it steps down by whole pages until a free page is found,
        and the actually chosen base is recorded. Only slot 0 (the first
        0x200 bytes) is handed to the main thread; the remaining 7 slots of
        the page stay unallocated and are not licensed for use.
        """
        if self.thread_context != 'kernel-tls':
            raise ValueError('allocate_main_thread requires thread_context=kernel-tls')
        used = used_ranges or []
        base, scans = candidate, 0
        while any(lo < base + TLS_PAGE_SIZE and base < hi for lo, hi in used):
            base -= TLS_PAGE_SIZE
            scans += 1
            if scans > 256:
                raise ValueError(f'no free TLS page found within {scans} pages of {candidate:#x}')
        allocator = self.thread_id_allocator
        if allocator is None:  # unreachable: kernel-tls implies the allocator
            raise ValueError('allocate_main_thread requires a thread-identity allocator')
        # The identity is allocated HERE, once, at thread creation -- not per
        # query, not from the slot address and not from a literal.
        thread_id = allocator.allocate()
        identity = {
            'source': ('allocated ONCE by this host guest kernel when the guest main '
                       "thread's ThreadState was created; a repeated query returns "
                       'this same value'),
            'allocated_at': 'Kernel3DS.allocate_main_thread (guest main-thread creation)',
            'allocator': allocator.as_record(),
            'policy_source': ('azahar kernel/kernel.cpp:46 `next_thread_id = 1` / :175 '
                              '`return next_thread_id++` / thread.cpp:419 '
                              '`thread->thread_id = NewThreadId()` -- an EMULATED '
                              'id-allocation convention, NOT a captured real-console '
                              'thread id'),
            'start_value_rule': (f'the allocator starts at {THREAD_ID_START}, which keeps '
                                 'the thread_id the already-accepted runs recorded '
                                 'while replacing the bare literal with this '
                                 'allocation record'),
            'distinct_from': {
                'process_pid': (hex(self.process_identity.pid)
                                if self.process_identity is not None
                                else 'no synthetic process identity in this kernel'),
                'tls_slot_base': hex(base),
                'psv_host_thread_id': 'not modelled by this host kernel',
            },
            'not_a_handle': ('not a HandleTable entry, not CUR_THREAD_HANDLE '
                             f'{CUR_THREAD_HANDLE:#010x} (the pseudo-handle that names '
                             'this thread) and not the pseudo-process handle '
                             f'{CUR_PROCESS_HANDLE:#010x}'),
        }
        self.thread_state = ThreadState(base, thread_id=thread_id, slot_index=0,
                                       thread_id_provenance=identity)
        if base != candidate:
            self.thread_state_page_note = (
                f'default candidate {candidate:#x} overlapped a mapped range; '
                f'allocated {base:#x} instead ({scans} pages down)')
        else:
            self.thread_state_page_note = (
                f'host-chosen page {base:#x} for this guest kernel allocation; '
                'verified non-overlapping with all mapped image ranges; NOT a '
                'real-3DS captured TLS address')
        if self.threading != 'none':
            assert self.process_state is not None and self.process_state.main_thread_priority is not None
            capacity = 8 if self.threading == 'create-preempt-core0-page8' else 2
            self.thread_manager = threading_3ds.ThreadManager(self.thread_state, self.process_state.main_thread_priority,
                                                              implementation_capacity=capacity)
        return self.thread_state

    @property
    def primary_thread(self) -> ThreadState | None:
        return self.thread_manager.primary if self.thread_manager is not None else self.thread_state

    def owns_thread(self, thread: ThreadState | None) -> bool:
        return (self.thread_manager.owns(thread) if self.thread_manager is not None
                else thread is not None and thread is self.thread_state)

    def tls_owner(self, address: int, size: int) -> ThreadState | None:
        if self.thread_manager is not None:
            return self.thread_manager.tls_owner(address, size)
        ts = self.thread_state
        return ts if ts is not None and ts.covers(address, size) == 'slot' else None

    def get_thread_id(self, thread_handle: int | None) -> dict:
        """Resolve the current thread's identity without creating a thread.

        The default path resolves pseudo 0xFFFF8000. Only the explicit handle
        policy also accepts an open ThreadRef whose backing IS the same owned
        ThreadState. Neither query allocates a TID/TLS or clones the object.
        Refusals carry no invented Result code. SVC dispatch remains gated by
        thread_queries='current-id'.
        """
        if thread_handle is None:
            return {'ok': False, 'reason': 'missing_input',
                    'detail': ('the guest R1 (thread handle) was not supplied; SVC 0x37 '
                               'takes the handle in R1 and the host will not guess it')}
        ts = self.thread_state
        if ts is None:
            return {'ok': False, 'reason': 'no_thread_context',
                    'thread_handle': thread_handle,
                    'detail': ('this guest kernel carries no ThreadState, so there is no '
                               'thread whose id it could answer; the id is never taken '
                               'from a constant or from a TLS slot address')}
        if thread_handle == CUR_PROCESS_HANDLE:
            return {'ok': False, 'reason': 'process_pseudo_handle',
                    'thread_handle': thread_handle,
                    'detail': (f'{CUR_PROCESS_HANDLE:#010x} is the pseudo-PROCESS handle, '
                               f'not the pseudo-CURRENT-THREAD handle '
                               f'{CUR_THREAD_HANDLE:#010x}; a process is not a thread')}
        if thread_handle != CUR_THREAD_HANDLE and (self.handle_ops != 'none' or self.threading != 'none') and self.handles is not None:
            ref = self.handles.objects.get(thread_handle)
            if isinstance(ref, ThreadRef):
                if ref.closed:
                    return {'ok': False, 'reason': 'closed_thread_handle', 'thread_handle': thread_handle,
                            'detail': 'the ThreadRef entry is closed'}
                if not self.owns_thread(ref.backing):
                    return {'ok': False, 'reason': 'foreign_thread_backing', 'thread_handle': thread_handle,
                            'detail': 'ThreadRef does not reference this kernel current ThreadState'}
                assert ref.backing is not None
                return {'ok': True, 'result': 0, 'thread_id': ref.backing.thread_id,
                        'thread_handle': thread_handle, 'thread_state': ref.backing,
                        'resolution': 'open ThreadRef -> kernel owned ThreadState'}
        if thread_handle != CUR_THREAD_HANDLE:
            obj = (self.handles.lookup(thread_handle)
                   if self.handles is not None else None)
            if obj is not None:
                # A real kernel object of this process that is NOT a thread:
                # refused by KIND (this kernel has no Thread kind to match).
                return {'ok': False, 'reason': 'wrong_handle_kind',
                        'thread_handle': thread_handle,
                        'object_type': obj.type, 'object_handle': obj.handle,
                        'detail': ('this handle names an object of a kind that is not a '
                                   'thread; only the pseudo-current-thread handle '
                                   f'{CUR_THREAD_HANDLE:#010x} can be answered')}
            return {'ok': False, 'reason': 'unknown_thread_handle',
                    'thread_handle': thread_handle,
                    'detail': (f'thread handle {thread_handle:#010x} is not the libctru '
                               f'pseudo-current-thread handle '
                               f'{CUR_THREAD_HANDLE:#010x}, and no such handle is open '
                               'in this process; no Result code is guessed')}
        return {'ok': True, 'result': 0, 'thread_id': ts.thread_id,
                'thread_handle': thread_handle, 'thread_state': ts}

    def _resource_backing(self) -> resource_3ds.ResourceLimit | None:
        """The Application backing this policy answers from, or None."""
        return self.resource_limit_state

    def control_memory(self, op: int | None, addr0: int | None,
                       addr1: int | None, size: int | None,
                       perms: int | None, pc: int, insn_count: int) -> dict:
        """Plan ordinary COMMIT or the separately opted-in automatic LINEAR.

        application-linear additionally copy-plans a shared seeded physical
        pool. Exact op10003 / addr0=addr1=0 resolves a low-first-fit physical
        interval into linear_base+offset and Continuous7. application-commit
        retains its previous LINEAR refusal; no other operation is added.

        Plain COMMIT (``op == 3``: no LINEAR bit, no region bits) with a zero
        ``addr1``, RW permissions, a non-zero page-aligned ``size``, whose
        whole range ``[addr0, addr0+size)`` fits the APPLICATION heap
        ``[0x08000000, 0x10000000)`` without a u32 wrap, lands in a FREE VMA
        extent of this host's model covering the entire range, and charges
        the seeded Application ledger without exceeding its capacity.
        ``op`` is the guest R0 word (NOT an output pointer), ``addr0``/``addr1``
        are R1/R2, ``size`` is R3 and ``perms`` is R4 (libctru
        ``svcControlMemory``; azahar ``svc.cpp:517-571``). The reference
        kernel answers with Result in R0 and the allocated address in R1
        (``HeapAllocate`` ``*out_addr = target``, process.cpp:348).

        This method is PURE: it performs no engine access and no charge. It
        returns the verified plan (the caller performs the engine mapping,
        the kernel-semantics zero fill, the VMA-model rebuild and the ledger
        charge as ONE transaction) or a ``ok: False`` refusal record. No
        Nintendo Result encoding is copied: the real error codes were not
        verified here, so a refusal carries its structural reason only.
        """
        backing = self._resource_backing()
        if backing is None:
            return {'ok': False, 'reason': 'no_resource_limit_backing',
                    'detail': ('no ResourceLimit backing is attached to this '
                               'kernel; refusing to answer a memory operation '
                               'with a guessed object')}
        if not backing.seeded:
            return {'ok': False, 'reason': 'unseeded_backing',
                    'detail': ('the Application ledger is not seeded from '
                               "this run's actual mappings; a commit would "
                               'have nothing to charge against')}
        ps = self.process_state
        if ps is None:
            return {'ok': False, 'reason': 'no_process_state',
                    'detail': ('no exheader-derived process state is '
                               'attached; the process default memory region '
                               'cannot be proven')}
        if ps.memory_region != MEMORY_REGION_APPLICATION:
            return {'ok': False, 'reason': 'region_not_application',
                    'memory_region': ps.memory_region,
                    'memory_region_name': (MEMORY_REGION_NAMES.get(
                        ps.memory_region, f'unknown ({ps.memory_region})')
                        if ps.memory_region is not None else None),
                    'region_descriptor': ps.misc_descriptor,
                    'detail': ('this process\'s exheader MISC descriptor does '
                               'not name the APPLICATION memory region; the '
                               'commit target region is unproven, so nothing '
                               'is answered')}
        if None in (op, addr0, addr1, size, perms):
            return {'ok': False, 'reason': 'missing_input',
                    'op': op, 'addr0': addr0, 'addr1': addr1, 'size': size,
                    'perms': perms,
                    'detail': ('the guest register inputs (R0 op, R1 addr0, '
                               'R2 addr1, R3 size, R4 permissions) were not '
                               'all supplied; the host will not guess them')}
        assert op is not None and addr0 is not None and addr1 is not None
        assert size is not None and perms is not None
        if self.memory_control == 'application-linear' and op & memory_3ds.MEMOP_LINEAR:
            plan = memory_3ds.plan_linear(op, addr0, addr1, size, perms)
        else:
            plan = memory_3ds.plan_commit(op, addr0, addr1, size, perms)
        if not plan['ok']:
            return {'ok': False, **plan}
        plan['requested_addr0'] = addr0
        if self.memory_control == 'application-linear':
            plan = memory_3ds.plan_physical(self.application_physical_pool, plan,
                                          ps.linear_base, backing.commit_value(), backing.capacity)
            if not plan['ok']:
                return plan
        target, end, span = plan['target'], plan['end'], plan['size']
        mm = self.memory_map
        if mm is None or not mm.finalized:
            return {'ok': False, 'reason': 'no_memory_map',
                    'detail': ('no VMA model is attached to this guest '
                               'kernel; the requested range has no address '
                               'space to be checked against')}
        res = mm.resolve(target)
        if not res['ok']:
            return {'ok': False, 'reason': 'vma_query_failed',
                    'vma': res.get('vma'), 'detail': res['detail'],
                    'window': res.get('window')}
        if not res['is_free_gap']:
            return {'ok': False, 'reason': 'existing_mapping_overlap',
                    'vma': res['vma'],
                    'detail': (f'the range starts inside a mapped VMA '
                               f'({res["state_name"]}, origin '
                               f'{res["vma"]["origins"]}); a fresh heap '
                               'commit must land in a free extent -- the '
                               'reference kernel answers '
                               'ResultInvalidAddressState there '
                               '(process.cpp:312-317), which is not copied')}
        if res['end'] < end:
            return {'ok': False, 'reason': 'free_extent_insufficient',
                    'vma': res['vma'], 'target': target, 'end': end,
                    'detail': ('the containing free extent does not cover '
                               'the whole requested range (process.cpp:'
                               '315 base + size < target + size)')}
        commit = backing.commit_value()
        if commit is None:  # unreachable: the seeded check above
            return {'ok': False, 'reason': 'unseeded_backing',
                    'detail': 'internal: seeded check passed but no commit value'}
        if commit + span > backing.capacity:
            return {'ok': False, 'reason': 'budget_exceeded',
                    'commit_before': commit, 'size': span,
                    'capacity': backing.capacity,
                    'detail': (f'the commit of {span:#x} would raise the '
                               f'ledger to {commit + span:#x}, exceeding the '
                               f'{backing.category_name} capacity '
                               f'{backing.capacity:#x}; refused fail-closed '
                               '(the reference kernel\'s Reserve only logs '
                               'on overflow and still succeeds -- that '
                               'defect is not copied)')}
        return {**plan, 'ok': True, 'result': 0, 'target': target, 'addr1': addr1,
                'size': span, 'end': end, 'perms': plan['perms'],
                'state': plan['state'], 'state_name': plan['state_name'],
                'op': plan['op'], 'commit_before': commit,
                'commit_after': commit + span,
                'capacity': backing.capacity,
                'headroom_after': backing.capacity - commit - span,
                'region_descriptor': ps.misc_descriptor,
                'free_extent': res['vma'],
                'note': ('plan only: no mapping, no zero fill, no ledger '
                         'charge has happened yet; the caller performs them '
                         'as one transaction and writes R0/R1 on success')}

    def get_resource_limit(self, process_handle: int | None,
                           pc: int, insn_count: int) -> dict:
        """Answer SVC 0x38 GetResourceLimit for the pseudo-CURRENT process.

        The guest R1 must be the libctru pseudo-process handle
        ``CUR_PROCESS_HANDLE`` (0xFFFF8001); the reference kernel resolves it
        to the current process and returns a new handle to that process's
        category ResourceLimit (``svc.cpp:1194-1202``). Each call mints a NEW
        :class:`ResourceLimitQuery` object and a NEW guest handle, but every
        query references the SAME shared backing -- the charges are never
        reset and no bare constant is returned. A missing R1, a handle-table
        entry, the pseudo-THREAD handle, an unknown handle, an unseeded or
        non-Application backing all fail closed with no Result code invented.
        """
        backing = self._resource_backing()
        if backing is None:
            return {'ok': False, 'reason': 'no_resource_limit_backing',
                    'detail': ('no ResourceLimit backing is attached to this kernel; '
                               'refusing to answer a resource-limit query with a '
                               'guessed object')}
        if process_handle is None:
            return {'ok': False, 'reason': 'missing_input',
                    'process_handle': process_handle,
                    'detail': ('the guest R1 (process handle) was not supplied; SVC 0x38 '
                               'takes the process handle in R1 and the host will not guess it')}
        if process_handle == CUR_THREAD_HANDLE:
            return {'ok': False, 'reason': 'thread_pseudo_handle',
                    'process_handle': process_handle,
                    'detail': (f'{CUR_THREAD_HANDLE:#010x} is the pseudo-THREAD handle, '
                               f'not the pseudo-process handle {CUR_PROCESS_HANDLE:#010x}; '
                               'a thread is not a process and owns no category ResourceLimit')}
        if process_handle != CUR_PROCESS_HANDLE:
            obj = (self.handles.lookup(process_handle)
                   if self.handles is not None else None)
            if obj is not None:
                return {'ok': False, 'reason': 'wrong_handle_kind',
                        'process_handle': process_handle,
                        'object_type': obj.type, 'object_handle': obj.handle,
                        'detail': ('this handle names a kernel object that is not a '
                                   'process; only the pseudo-current-process handle '
                                   f'{CUR_PROCESS_HANDLE:#010x} can be answered')}
            return {'ok': False, 'reason': 'unknown_process_handle',
                    'process_handle': process_handle,
                    'detail': (f'process handle {process_handle:#010x} is not the libctru '
                               f'pseudo-current handle {CUR_PROCESS_HANDLE:#010x}, and no '
                               'such handle is open in this process; no Result code is '
                               'guessed')}
        if backing.category != resource_3ds.RESOURCE_LIMIT_CATEGORY_APPLICATION:
            return {'ok': False, 'reason': 'unsupported_category',
                    'process_handle': process_handle,
                    'category': backing.category,
                    'category_name': backing.category_name,
                    'detail': (f'this process names category {backing.category} '
                               f'({backing.category_name!r}); this feature answers only '
                               'the Application category')}
        if not backing.seeded:
            return {'ok': False, 'reason': 'unseeded_backing',
                    'process_handle': process_handle,
                    'detail': ('the Application backing is not seeded from this run\'s '
                               'actual mappings; a query would have nothing real to '
                               'reference')}
        if self.handles is None:
            raise AssertionError('internal: a resource query requires a handle table')
        try:
            query = ResourceLimitQuery(backing, pc, insn_count)
            obj = self.handles.allocate('ResourceLimitQuery', pc, insn_count,
                                        session=query)
        except KernelLimitExceeded as e:
            return {'limit': True, 'detail': str(e)}
        return {'ok': True, 'result': 0, 'handle': obj.handle, 'query': obj,
                'process_handle': process_handle, 'backing': backing,
                'category': backing.category, 'category_name': backing.category_name}

    def get_resource_limit_current_values(self, handle: int | None, names: list,
                                          count: int | None, values_dst: int | None,
                                          pc: int, insn_count: int) -> dict:
        """Answer SVC 0x3A for a live query handle, count 1, name id 1 (Commit).

        The reference kernel reads ``names[i]`` and writes
        ``GetCurrentValue(name)`` as an s64 into ``values[i]``
        (``svc.cpp:1205-1222``). This round answers the single Commit name;
        any other id, a count other than 1, a wrong-kind/closed/unknown handle
        or a missing input fails closed. The computed value is returned for the
        runner to write into guest memory; the handle/owner/liveness and the
        name/count checks happen here so the runner only performs the write.
        """
        backing = self._resource_backing()
        if backing is None:
            return {'ok': False, 'reason': 'no_resource_limit_backing',
                    'detail': ('no ResourceLimit backing is attached to this kernel; '
                               'refusing to answer a resource-limit value query')}
        if handle is None:
            return {'ok': False, 'reason': 'missing_input', 'handle': handle,
                    'detail': ('the guest R1 (resource handle) was not supplied; SVC '
                               '0x3A takes the handle in R1 and the host will not guess it')}
        if count is None:
            return {'ok': False, 'reason': 'missing_input', 'handle': handle,
                    'detail': ('the guest R3 (count) was not supplied; the host will not '
                               'guess a name-array length')}
        if count != 1:
            return {'ok': False, 'reason': 'unsupported_count', 'handle': handle,
                    'count': count, 'names': list(names),
                    'detail': (f'this feature answers the single Commit value (count 1); '
                               f'a count of {count} is unsupported and no partial array '
                               'is written')}
        if len(names) != count:
            return {'ok': False, 'reason': 'names_count_mismatch', 'handle': handle,
                    'count': count, 'names': list(names),
                    'detail': ('the name array length does not match the guest count; '
                               'the request is malformed and no value is written')}
        name_id = names[0]
        if name_id != resource_3ds.RESOURCE_LIMIT_TYPE_COMMIT:
            return {'ok': False, 'reason': 'unsupported_name_id', 'handle': handle,
                    'count': count, 'names': list(names), 'name_id': name_id,
                    'name': resource_3ds.RESOURCE_LIMIT_TYPE_NAMES.get(name_id),
                    'detail': (f'name id {name_id} is not the Commit id '
                               f'{resource_3ds.RESOURCE_LIMIT_TYPE_COMMIT}; this feature '
                               'answers only Commit and writes no default for other ids')}
        if values_dst is None:
            return {'ok': False, 'reason': 'missing_input', 'handle': handle,
                    'detail': ('the guest R0 (values destination) was not supplied; the '
                               'host will not choose an output address')}
        if self.handles is None:
            return {'ok': False, 'reason': 'no_handle_table', 'handle': handle,
                    'detail': 'no handle table is attached to this kernel'}
        obj = self.handles.lookup(handle)
        if obj is None:
            return {'ok': False, 'reason': 'unknown_resource_handle', 'handle': handle,
                    'detail': (f'resource handle {handle:#x} is not open in this process; '
                               'no backing is referenced and no value is written')}
        if not isinstance(obj, ResourceLimitQuery):
            return {'ok': False, 'reason': 'wrong_handle_kind', 'handle': handle,
                    'object_type': obj.type, 'object_handle': obj.handle,
                    'detail': ('this handle names a kernel object that is not a '
                               'ResourceLimitQuery; only a query handle can carry a '
                               'resource-limit value request')}
        if obj.backing is not backing:
            return {'ok': False, 'reason': 'backing_mismatch', 'handle': handle,
                    'detail': ('the query handle references a different backing than the '
                               'one this kernel answers; refusing to mix categories')}
        if not backing.seeded:
            return {'ok': False, 'reason': 'unseeded_backing', 'handle': handle,
                    'detail': ('the Application backing is not seeded; a Commit query '
                               'would have nothing real to return')}
        value = backing.commit_value()
        return {'ok': True, 'result': 0, 'handle': handle, 'query': obj,
                'backing': backing, 'names': list(names), 'count': count,
                'name_id': name_id, 'name': resource_3ds.RESOURCE_LIMIT_TYPE_NAMES[name_id],
                'values_dst': values_dst, 'commit_value': value,
                'commit_value_bytes': value, 'category': backing.category}

    def thread_ref_graph(self) -> dict:
        ts = self.thread_state
        refs = ([r for r in self.handles.objects.values()
                 if isinstance(r, ThreadRef) and not r.closed and r.backing is ts]
                if self.handles is not None and ts is not None else [])
        return {'kernel_owns_current_thread': ts is not None,
                'thread_id': ts.thread_id if ts is not None else None,
                'tls_base': ts.slot_base if ts is not None else None,
                'open_guest_thread_refs': len(refs), 'guest_handles': [r.handle for r in refs],
                'same_backing': all(r.backing is ts for r in refs),
                'count_semantics': 'host open guest-handle references ONLY, not retail refcount'}

    def duplicate_current_thread(self, source: int | None, pc: int, count: int) -> dict:
        if self.handle_ops != 'current-thread-duplicate':
            return {'ok': False, 'reason': 'feature_off', 'detail': 'DuplicateHandle policy is off'}
        if self.handles is None:
            return {'ok': False, 'reason': 'no_handle_table', 'detail': 'no handle namespace'}
        resolved = self.get_thread_id(source)
        if not resolved['ok']:
            return {**resolved, 'source_handle': source}
        # Capacity is checked before creating even the reference object.
        if self.handles.open_count >= self.handles.capacity:
            return {'limit': True, 'detail': 'handle table full; no ThreadRef created'}
        assert source is not None  # get_thread_id(None) was refused above
        ts = resolved['thread_state']
        before = self.thread_ref_graph()
        ref = ThreadRef(ts, source, pc, count)
        if self.thread_manager is not None:
            ref.identity['backing_owner'] = 'Kernel ThreadManager (owned existing ThreadState)'
        try:
            obj = self.handles.allocate('ThreadRef', pc, count, session=ref)
        except KernelLimitExceeded as e:
            ref.close()
            return {'limit': True, 'detail': str(e)}
        self.thread_ref_duplicates += 1
        return {'ok': True, 'result': 0, 'handle': obj.handle, 'object': obj,
                'source_handle': source, 'source_resolution': ('pseudo current ThreadState' if source == CUR_THREAD_HANDLE
                    else 'open current-owned ThreadRef alias'),
                'same_backing_as_current': ref.backing is self.thread_state,
                'object_graph_before': before, 'object_graph_after': self.thread_ref_graph()}

    def create_mutex_unlocked(self, initial_locked: int | None, pc: int, count: int) -> dict:
        registry, handles, thread = self.mutex_registry, self.handles, self.thread_state
        if type(initial_locked) is not int or initial_locked != 0:
            return {'ok': False, 'reason': 'unsupported_initial_locked',
                    'initial_locked': initial_locked, 'detail': 'only canonical R1=0 is supported; no Result guessed'}
        if registry is None or handles is None or thread is None:
            return {'ok': False, 'reason': 'missing_mutex_context',
                    'detail': 'requires existing Application registry, handle table and current thread'}
        if len(registry.live) >= registry.maximum:
            return {'limit': True, 'detail': 'Application Mutex count at maximum32; no object created'}
        before = registry.as_record()
        backing = mutex_3ds.MutexBacking(registry, thread.thread_id)
        ref = mutex_3ds.MutexRef(backing, pc, count)
        try:
            obj = handles.allocate('Mutex', pc, count, session=ref)
        except KernelLimitExceeded as e:
            return {'limit': True, 'detail': str(e)}
        registry.publish(backing)
        self.mutex_creates += 1
        return {'ok': True, 'result': 0, 'handle': obj.handle, 'object': obj,
                'initial_locked': initial_locked, 'registry_before': before,
                'registry_after': registry.as_record()}

    def close_handle(self, handle: int | None, pc: int, insn_count: int) -> dict:
        """Close an opted-in ResourceLimitQuery or current-owned ThreadRef.

        A ThreadRef close drops only that handle's strong reference; current
        ThreadState/TLS and other aliases survive under the kernel owner.

        The reference kernel's ``CloseHandle`` (``svc.cpp:726-729``) closes the
        handle-table entry and drops the reference the 0x38 call created; the
        backing ``ResourceLimit`` survives because it is owned by the
        ``ResourceLimitList`` (kernel lifetime). This host closes only a
        ResourceLimitQuery handle of this process: a wrong-kind object, a
        pseudo handle, an unknown or already-closed handle fails closed. The
        backing and its Commit charges are never touched by the close.
        """
        if handle is None:
            return {'ok': False, 'reason': 'missing_input', 'handle': handle,
                    'detail': ('the guest R0 (handle) was not supplied; SVC 0x23 takes '
                               'the handle in R0 and the host will not guess it')}
        if handle in (CUR_PROCESS_HANDLE, CUR_THREAD_HANDLE):
            return {'ok': False, 'reason': 'pseudo_handle', 'handle': handle,
                    'detail': (f'{handle:#010x} is a pseudo handle naming the current '
                               'process or thread, not a closeable kernel object; closing '
                               'it would free nothing and is refused')}
        if self.handles is None:
            return {'ok': False, 'reason': 'no_handle_table', 'handle': handle,
                    'detail': 'no handle table is attached to this kernel'}
        obj = self.handles.objects.get(handle)
        if obj is None or obj.closed:
            return {'ok': False, 'reason': 'unknown_or_closed_handle', 'handle': handle,
                    'detail': (f'handle {handle:#x} is not open (or is already closed) in '
                               'this process; nothing is freed and no Result is invented')}
        if isinstance(obj, (apt_init_3ds.ServiceEventRef, event_3ds.EventRef)):
            backing = obj.backing
            if backing is not None and event_wait_retention.retained(backing):
                return {'ok': False, 'reason': 'active_group_wait_retains_backing',
                        'handle': handle,
                        'detail': ('an active multi-object wait retains this event backing; '
                                   'close/wake is not implemented, nothing is freed')}
        if isinstance(obj, apt_init_3ds.ServiceEventRef) and self.apt_init != 'none':
            entry = self.service_registry.get('APT:A')
            backend = entry.transport.server_backend if entry is not None else None
            slot = backend.application if isinstance(backend, APTServerService) else None
            backing = obj.backing
            if (slot is None or backing not in (slot.notification_event, slot.parameter_event)
                    or self.process_identity is None or obj.owner_pid != self.process_identity.pid):
                return {'ok': False, 'reason': 'foreign_service_event'}
            before = backing.as_record()
            closed = self.handles.close(handle)
            return {'ok': True, 'result': 0, 'handle': handle, 'object': closed,
                    'closed_kind': 'ServiceEventRef', 'backing_before': before, 'backing_after': backing.as_record()}
        if isinstance(obj, apt_lock_3ds.ServiceMutexRef) and self.apt_lock != 'none':
            entry = self.service_registry.get('APT:A')
            backend = entry.transport.server_backend if entry is not None else None
            backing = obj.backing
            if (not isinstance(backend, APTServerService) or backing is None or backing is not backend.lock
                    or self.process_identity is None or obj.owner_pid != self.process_identity.pid):
                return {'ok': False, 'reason': 'foreign_service_mutex', 'detail': 'not this service owned mutex alias'}
            before = backing.as_record()
            closed = self.handles.close(handle)
            return {'ok': True, 'result': 0, 'handle': handle, 'object': closed,
                    'closed_kind': 'ServiceMutexRef', 'backing_before': before, 'backing_after': backing.as_record()}
        if isinstance(obj, ClientSession) and self.service_handles != 'none':
            entry = self.service_registry.get(obj.port_name)
            backend = entry.transport.server_backend if entry is not None else None
            if (entry is None or obj.port is not entry.transport or obj.server_session.port is not entry.transport
                    or not isinstance(backend, (APTServerService, NdmUserBackend, FsUserBackend))
                    or backend.server_sessions.get(obj.server_session.session_id) is not obj.server_session
                    or self.process_identity is None or obj.owner_pid != self.process_identity.pid):
                return {'ok': False, 'reason': 'foreign_service_session', 'detail': 'only this registered service client may close'}
            before = entry.as_record()
            closed = self.handles.close(handle)
            entry.close_client(obj)
            return {'ok': True, 'result': 0, 'handle': handle, 'object': closed,
                    'closed_kind': 'ServiceClientSession', 'service_before': before, 'service_after': entry.as_record()}
        if isinstance(obj, notification_3ds.SemaphoreRef) and self.srv_protocol == 'app-notifications':
            service = self.srv_service()
            registry = service.notification_registry if service is not None else None
            backing = obj.backing
            if registry is None or backing is None or not any(r.semaphore is backing for r in registry.records.values()):
                return {'ok': False, 'reason': 'foreign_notification_backing', 'detail': 'not this service owned semaphore'}
            before = backing.as_record()
            closed = self.handles.close(handle)
            return {'ok': True, 'result': 0, 'handle': handle, 'object': closed,
                    'closed_kind': 'SemaphoreRef', 'backing_before': before, 'backing_after': backing.as_record()}
        if isinstance(obj, event_3ds.EventRef) and self.event_registry is not None:
            if obj.backing is None or obj.backing.registry is not self.event_registry:
                return {'ok': False, 'reason': 'foreign_event_backing'}
            before = self.event_registry.as_record()
            closed = self.handles.close(handle)
            return {'ok': True, 'result': 0, 'handle': handle, 'object': closed,
                    'closed_kind': 'ApplicationEventRef', 'registry_before': before,
                    'registry_after': self.event_registry.as_record()}
        if isinstance(obj, mutex_3ds.MutexRef) and self.mutex_registry is not None:
            backing = obj.backing
            if (backing is None or backing.registry is not self.mutex_registry
                    or backing.holding_owner is not None or backing.recursion != 0 or backing.waiters):
                return {'ok': False, 'reason': 'unsupported_mutex_state', 'detail': 'only owned unlocked mutex refs may close'}
            before = self.mutex_registry.as_record()
            closed = self.handles.close(handle)
            self.mutex_closes += 1
            return {'ok': True, 'result': 0, 'handle': handle, 'object': closed,
                    'closed_kind': 'Mutex', 'registry_before': before,
                    'registry_after': self.mutex_registry.as_record()}
        if isinstance(obj, ThreadRef) and (self.handle_ops != 'none' or self.threading != 'none'):
            if not self.owns_thread(obj.backing):
                return {'ok': False, 'reason': 'foreign_thread_backing', 'handle': handle,
                        'detail': 'only refs to this kernel current thread may close'}
            before = self.thread_ref_graph()
            closed = self.handles.close(handle)
            self.thread_ref_closes += 1
            return {'ok': True, 'result': 0, 'handle': handle, 'object': closed,
                    'closed_kind': 'ThreadRef', 'object_graph_before': before,
                    'object_graph_after': self.thread_ref_graph(),
                    'current_thread_survives': self.thread_state is not None}
        if not isinstance(obj, ResourceLimitQuery) or self.resource_limits != 'application-commit':
            return {'ok': False, 'reason': 'wrong_handle_kind', 'handle': handle,
                    'object_type': obj.type, 'object_handle': obj.handle,
                    'detail': 'only opted-in ResourceLimitQuery/owned ThreadRef closes supported'}
        backing_before = obj.backing
        commit_before = backing_before.commit_value() if backing_before.seeded else None
        closed = self.handles.close(handle)
        commit_after = backing_before.commit_value() if backing_before.seeded else None
        return {'ok': True, 'result': 0, 'handle': handle, 'object': closed,
                'backing': backing_before,
                'backing_survives': True,
                'commit_unchanged': (commit_before == commit_after),
                'commit_value_before': commit_before, 'commit_value_after': commit_after}

    def dispatch(self, svc_num: int | None, pc: int, insn_count: int,
                 inputs: dict | None = None) -> dict | None:
        """Return a service-result dict, or ``None`` if this kernel does not
        handle the service (the caller must then fail closed).

        ``inputs`` carries the guest register inputs the service needs, read by
        the caller from the VM at the svc: ``{'address': R2}`` for SVC 0x02 and
        ``{'process': R1, 'type': R2}`` for SVC 0x2B. A handled-but-refused
        request returns ``{'failclosed': {...}}``; the caller stops the run and
        records the scene (no guessed Result code).
        """
        if self.mode == 'none' or self.handles is None:
            return None
        if svc_num == 0x13 and self.sync_objects != 'none':
            res = self.create_mutex_unlocked(None if inputs is None else inputs.get('initial_locked'), pc, insn_count)
            if 'limit' in res:
                return {'service': 'CreateMutex', **res}
            if not res['ok']:
                return {'service': 'CreateMutex', 'failclosed': res}
            return {'service': 'CreateMutex', **res}
        if svc_num == 0x27 and self.handle_ops != 'none':
            res = self.duplicate_current_thread(None if inputs is None else inputs.get('source'), pc, insn_count)
            if 'limit' in res:
                return res
            if not res['ok']:
                return {'service': 'DuplicateHandle', 'failclosed': res}
            return {**res, 'service': 'DuplicateHandle'}
        if svc_num == 0x28 and self.clock_state is not None:
            sample = self.clock_state.sample()  # no guest inputs, Result or handle
            if not sample['ok']:
                return {'service': 'GetSystemTick', 'failclosed': sample}
            return {'service': 'GetSystemTick', **sample}
        if svc_num == SVC_CREATE_ADDRESS_ARBITER:
            # Host provenance of the new arbiter binds this object's born-empty
            # wait registry to the ACTUAL creating kernel, handle table and
            # process identity (weak refs for the objects, never serialized).
            arbiter_owner = {'kernel': weakref.ref(self),
                             'handles': weakref.ref(self.handles),
                             'process': self.process_identity}
            try:
                obj = self.handles.allocate('AddressArbiter', pc, insn_count,
                                            arbiter_owner=arbiter_owner)
            except KernelLimitExceeded as e:
                return {'limit': True, 'detail': str(e)}
            return {'service': 'CreateAddressArbiter', 'object': obj,
                    'result': 0, 'handle': obj.handle}
        if svc_num == SVC_QUERY_MEMORY and self.mode in self.MEMORY_QUERY_MODES:
            addr = None if inputs is None else inputs.get('address')
            if addr is None:
                return {'service': 'QueryMemory',
                        'failclosed': {'reason': 'missing_input',
                                       'detail': ('the caller did not supply the guest R2 '
                                                  'query address; SVC 0x02 takes its input '
                                                  'address in R2 and the host will not guess it')}}
            if self.memory_map is None:
                return {'service': 'QueryMemory',
                        'failclosed': {'reason': 'no_memory_map',
                                       'detail': ('no VMA model is attached to this guest '
                                                  'kernel; refusing to invent an address space')}}
            res = self.memory_map.resolve(addr)
            if not res['ok']:
                return {'service': 'QueryMemory', 'failclosed': res}
            self.query_count += 1
            return {'service': 'QueryMemory', 'result': 0, 'query_addr': addr,
                    'base': res['base'], 'size': res['size'], 'perm': res['perm'],
                    'state': res['state'], 'page_flags': 0, 'vma': res['vma']}
        if svc_num == SVC_GET_PROCESS_INFO and self.mode in self.PROCESS_INFO_MODES:
            ps = self.process_state
            if ps is None:  # guarded by __init__, defensive here
                return {'service': 'GetProcessInfo',
                        'failclosed': {'reason': 'no_process_state',
                                       'detail': ('no exheader-derived process state is '
                                                  'attached; refusing to guess a kernel '
                                                  'version or a linear base')}}
            process_handle = None if inputs is None else inputs.get('process')
            info_type = None if inputs is None else inputs.get('type')
            res = ps.get_process_info(process_handle, info_type)
            if not res['ok']:
                return {'service': 'GetProcessInfo', 'failclosed': res}
            self.process_info_count += 1
            return {'service': 'GetProcessInfo', 'result': res['result'],
                    'low': res['low'], 'high': res['high'],
                    'process_handle': res['process_handle'],
                    'info_type': res['info_type'],
                    'process_state': ps}
        if svc_num == SVC_CONNECT_TO_PORT and self.mode in self.SRV_MODES:
            # SVC 0x2D ConnectToPort: guest R1 = VAddr of the NUL-terminated
            # port name, and the kernel returns R0=Result, R1=session handle.
            # dispatch() is pure, so the name bytes were read and validated by
            # the runner from guest memory and arrive here as metadata; this
            # method never touches the VM.
            if inputs is None or inputs.get('port_name') is None:
                return {'service': 'ConnectToPort', 'failclosed': {
                    'reason': 'missing_port_name',
                    'detail': ('the caller did not supply a validated guest port '
                               'name; SVC 0x2D takes the name VAddr in R1 and this '
                               'kernel will not read it from anywhere else')}}
            name = inputs['port_name']
            meta = inputs.get('name_validation') or {}
            port = self.named_ports.get(name)
            if port is None:
                return {'service': 'ConnectToPort', 'failclosed': {
                    'reason': 'unknown_named_port',
                    'port_name': name,
                    'name_validation': meta,
                    'registered_ports': sorted(self.named_ports),
                    'detail': ('no named port with this name is registered in this '
                               'guest kernel; no session is created and no Result '
                               'code is guessed (the reference emulator\'s '
                               'ResultNotFound 0xD88007FA is not a retail-verified '
                               'encoding)')}}
            conn = port.connect(self.owner_record(), pc, insn_count,
                                self.process_identity.pid
                                if self.process_identity is not None else None)
            if not conn['ok']:
                return {'service': 'ConnectToPort', 'failclosed': {
                    'reason': conn['reason'], 'port_name': name,
                    'detail': conn['detail'], 'name_validation': meta,
                    'port': port.as_record()}}
            try:
                obj = self.handles.allocate('ClientSession', pc, insn_count,
                                            session=conn['client'])
            except KernelLimitExceeded as e:
                # The session pair and the capacity slot were already created;
                # undo them so the refused connect leaves no open orphan.
                port.rollback(conn)
                return {'limit': True, 'detail': str(e)}
            self.connect_count += 1
            return {'service': 'ConnectToPort', 'result': 0, 'handle': obj.handle,
                    'port_name': name, 'session': obj, 'port': port,
                    'name_validation': meta}
        if svc_num == SVC_GET_THREAD_ID and self.thread_queries == 'current-id':
            # SVC 0x37 GetThreadId: guest R1 = thread handle, outputs R0=Result
            # and R1=u32 thread id. Pseudo-current always resolves; only the
            # handle opt-in adds open same-backing ThreadRef aliases.
            res = self.get_thread_id(None if inputs is None else inputs.get('thread'))
            if not res['ok']:
                return {'service': 'GetThreadId', 'failclosed': res}
            self.thread_id_queries += 1
            return {'service': 'GetThreadId', 'result': res['result'],
                    'thread_id': res['thread_id'],
                    'thread_handle': res['thread_handle'],
                    'thread_state': res['thread_state'],
                    'resolution': res.get('resolution', 'pseudo current ThreadState')}
        if svc_num == SVC_GET_RESOURCE_LIMIT and self.resource_limits == 'application-commit':
            # SVC 0x38 GetResourceLimit: guest R1 = process handle, outputs
            # R0=Result, R1=new query handle. Only the pseudo-current process
            # handle is answered; each call mints a new query handle to the
            # SAME shared backing (the charges are never reset).
            process_handle = None if inputs is None else inputs.get('process')
            res = self.get_resource_limit(process_handle, pc, insn_count)
            if not res['ok']:
                return {'service': 'GetResourceLimit', 'failclosed': res}
            self.resource_limit_queries += 1
            return {**res, 'service': 'GetResourceLimit'}
        if svc_num == SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES and self.resource_limits == 'application-commit':
            # SVC 0x3A GetResourceLimitCurrentValues: guest R0 = values dst,
            # R1 = resource handle, R2 = names pointer, R3 = count. This round
            # answers count 1 with the single name id 1 (Commit); the kernel
            # writes the seeded s64 into the caller's values array.
            handle = None if inputs is None else inputs.get('handle')
            names = [] if inputs is None else list(inputs.get('names') or [])
            count = None if inputs is None else inputs.get('count')
            values_dst = None if inputs is None else inputs.get('values')
            res = self.get_resource_limit_current_values(handle, names, count,
                                                         values_dst, pc, insn_count)
            if not res['ok']:
                return {'service': 'GetResourceLimitCurrentValues', 'failclosed': res}
            self.resource_limit_value_queries += 1
            return {**res, 'service': 'GetResourceLimitCurrentValues'}
        if svc_num == SVC_CLOSE_HANDLE and (self.resource_limits == 'application-commit' or self.handle_ops != 'none' or self.sync_objects != 'none' or self.sync_events != 'none' or self.srv_protocol == 'app-notifications' or self.threading != 'none'):
            # SVC 0x23 CloseHandle: guest R0 = handle, output R0=Result. Only a
            # ResourceLimitQuery handle of this process is closed; the backing
            # and its charges survive. A wrong-kind, unknown, pseudo or
            # already-closed handle fails closed.
            handle = None if inputs is None else inputs.get('handle')
            res = self.close_handle(handle, pc, insn_count)
            if not res['ok']:
                return {'service': 'CloseHandle', 'failclosed': res}
            if isinstance(res['object'], ResourceLimitQuery):
                self.resource_limit_closes += 1
            return {**res, 'service': 'CloseHandle'}
        if svc_num == SVC_CONTROL_MEMORY and self.memory_control != 'none':
            # SVC 0x01 ControlMemory: guest R0 = the operation word (op,
            # with region bits in the upper word -- NOT an output pointer),
            # R1 = addr0, R2 = addr1, R3 = size, R4 = permissions; outputs
            # R0=Result, R1=allocated address. This round answers the single
            # plain-COMMIT shape only; every other operation or combination
            # fails closed with no invented Result.
            op = None if inputs is None else inputs.get('op')
            addr0 = None if inputs is None else inputs.get('addr0')
            addr1 = None if inputs is None else inputs.get('addr1')
            size = None if inputs is None else inputs.get('size')
            perms = None if inputs is None else inputs.get('perms')
            res = self.control_memory(op, addr0, addr1, size, perms,
                                      pc, insn_count)
            if not res['ok']:
                return {'service': 'ControlMemory', 'failclosed': res}
            # A verified plan is not an allocation; the engine transaction
            # increments the successful-commit count only after charging.
            return {**res, 'service': 'ControlMemory'}
        # Everything else -- SVC 0x22, SVC 0x02 in a non-query mode, SVC 0x2B
        # without the process-info modes, SVC 0x2D outside the srv mode, SVC 0x37
        # without thread_queries='current-id', SVC 0x38/0x3A/0x23 without
        # resource_limits='application-commit', SVC 0x01 without
        # memory_control='application-commit', and
        # SVC 0x32 SendSyncRequest in EVERY mode (the srv: service object has no
        # command implemented) -- must stop, not be invented.
        return None


# 3DS SVC numbers independently verified against libctru (svc.s) and the real
# .code. Only 0x21 is dispatched by ``minimal-arbiter``; ``minimal-memory-query``
# adds 0x02; ``minimal-process-info`` adds 0x2B for this process' pseudo-handle
# with type 20 only; ``minimal-srv-connect`` adds 0x2D ConnectToPort for the one
# registered ``srv:`` port. Every other number/request is a fail-closed
# boundary. 0x22 is the address-arbitration wait and is NOT handled; neither is
# any memory-management service (ControlMemory, etc.).
#
# SVC 0x32 SendSyncRequest is answered through the SEPARATE entry point
# ``Kernel3DS.answer_send_sync_request()`` and only for the one command the
# opted-in ``srv_protocol`` implements (command 1, RegisterClient); without the
# opt-in it stays an unhandled fail-closed stop.
#
# SVC 0x37 GetThreadId is dispatched ONLY when the independent
# ``thread_queries='current-id'`` policy is opted in (it requires the kernel-tls
# thread context, i.e. an existing ThreadState); it answers only the pseudo-
# current-thread handle. Every other profile keeps the accepted SVC-0x37 stop.
SVC_QUERY_MEMORY = 0x02
SVC_CREATE_ADDRESS_ARBITER = 0x21
SVC_WAIT_FOR_ADDRESS_ARBITER = 0x22  # documented as intentionally unhandled
SVC_GET_PROCESS_INFO = 0x2B
SVC_CONNECT_TO_PORT = 0x2D
SVC_SEND_SYNC_REQUEST = 0x32  # answered ONLY by answer_send_sync_request(),
# and only for srv: command 1 when srv_protocol is opted in; otherwise unhandled
SVC_GET_THREAD_ID = 0x37  # answered ONLY when thread_queries='current-id', and
# ONLY for CUR_THREAD_HANDLE (0xFFFF8000) of this kernel's one ThreadState
SVC_CONTROL_MEMORY = 0x01  # answered ONLY when memory_control=
# 'application-commit', and ONLY for the single plain-COMMIT shape (op 3,
# no LINEAR/region bits, addr1 0, RW perms, page-aligned range inside the
# application heap); every other operation fails closed. azahar svc.cpp:2242
# SVC_Table row {0x01, ... "ControlMemory"}; the name is ControlMemory, not
# CreateTimer.
SVC_CLOSE_HANDLE = 0x23  # answered ONLY when resource_limits='application-commit',
# and ONLY for a ResourceLimitQuery handle of this process; a wrong-kind,
# unknown, pseudo or already-closed handle fails closed
SVC_GET_RESOURCE_LIMIT = 0x38  # answered ONLY when resource_limits=
# 'application-commit' and the guest R1 is the pseudo-current process handle
SVC_GET_RESOURCE_LIMIT_CURRENT_VALUES = 0x3A  # answered ONLY when
# resource_limits='application-commit', for a live ResourceLimitQuery handle,
# count 1 and the single name id 1 (Commit); every other id/count fails closed
