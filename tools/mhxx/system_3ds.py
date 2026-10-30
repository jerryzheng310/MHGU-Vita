"""Read-only CONFIG_MEMORY model for the explicit ``old3ds-exheader`` profile.

This module carries the ONE read-only kernel-configuration page the real 3DS
ARM11 kernel maps at ``0x1FF80000`` (``CONFIG_MEMORY``) and the small field
subset of it whose values this host can PROVE from two authorities:

  * the title's REAL exheader (the ARM11 system-local-caps block at file
    offset 0x200, whose ``flags0`` byte at 0x20E carries the Old3DS
    ``system_mode`` in bits [4:7]), and
  * the reference kernel's memory-region table and the code that writes the
    four region fields of that page.

Only the four u32 fields ``APPMEMTYPE`` (+0x30), ``APPMEMALLOC`` (+0x40),
``SYSMEMALLOC`` (+0x44) and ``BASEMEMALLOC`` (+0x48) -- 16 bytes in total --
are initialized and marked known. Every other byte of the 0x1000-byte page
stays UNKNOWN: the engine's zero fill of the backing store is not a legal
kernel value (firmware version words, unit info, clock fields, ... were never
captured and are not guessed), and a guest read of an unknown byte must stop
the run instead of leaking an engine zero. This is deliberately NOT the
reference emulator's "memset the whole page, then set the region fields"
model: that model cannot express the unknown/rest-of-page distinction.

The page is mapped by the runner exactly one read-only 0x1000 page at
``0x1FF80000`` (never the neighbouring ``0x1FF81000`` shared-time page, never
the linear heap, never the full FCRAM), and registered in the guest VMA model
with the reference kernel's own ``MemoryState::Shared`` (value 6) and
``VMAPermission::Read``.

Sources (read-only, cited per field):
  * azahar ``src/core/memory.h:234-235`` -- ``CONFIG_MEMORY_VADDR =
    0x1FF80000``, ``CONFIG_MEMORY_SIZE = 0x00001000``; ``:243-244``
    ``TLS_AREA_VADDR = 0x1FF82000`` (the config page must not overlap it).
  * azahar ``src/core/hle/kernel/memory.cpp:30-41`` -- ``memory_region_sizes``
    table (rows 0 and 2-5 under "Old 3DS layouts"; row 1 unused per the
    source's own comment), ``:62-65`` -- ``MemoryInit`` writes
    ``app_mem_type = static_cast<u8>(memory_mode)`` and the three ``*_mem_alloc``
    fields from ``memory_regions[i]->size``; ``:168-172`` -- ``MapSharedPages``
    maps the page with ``MemoryState::Shared`` and reprots it ``Read``.
  * azahar ``src/core/hle/kernel/vm_manager.h:39-52`` -- ``enum class
    MemoryState``: ``Shared = 6`` (the authoritative value set, not a guess).
  * azahar ``src/core/hle/kernel/config_mem.h:35-39`` -- field offsets
    ``app_mem_type // 30``, ``app_mem_alloc // 40``, ``sys_mem_alloc // 44``,
    ``base_mem_alloc // 48``.
  * azahar ``src/core/file_sys/ncch_container.h:169-199`` --
    ``struct ExHeader_ARM11_SystemLocalCaps`` (program_id u64 @0, core_version
    u32 @8, n3ds_cpu_flags u8 @12, n3ds_mode u8 @13, flags0 u8 @14 with
    ``system_mode`` = bits [4:4], priority u8 @15, core1_schedule_flags u16
    @16) -- the struct sits at exheader file offset 0x200, verified against
    the on-disk program_id and the reference tool's parse.
  * 3dbrew ``Configuration_Memory`` -- "This memory page is mapped as shared
    device (thus uncached) and read-only for ARM11 processes."; the Unicorn
    map here is plain Read: no uncached/device/MMU attribute is claimed.

The Old/New choice is the explicit host profile (the ``--system-profile
old3ds-exheader`` CLI opt-in). It is NOT derived from the title's lowest
kernel-capability version (kv22E here) and NOT from the n3ds fields of the
caps block (those only select New3DS sub-layouts). The exheader's
``system_mode`` is the title's declared layout index and must be a row of the
Old 3DS table for this profile; anything else fails closed (no default 3, no
random firmware value). Nothing here is a real-hardware capture.
"""
from __future__ import annotations

import struct

# -- page geometry (azahar src/core/memory.h:234-235) ------------------------
CONFIG_MEMORY_VADDR = 0x1FF80000
CONFIG_MEMORY_SIZE = 0x1000
CONFIG_MEMORY_VADDR_END = CONFIG_MEMORY_VADDR + CONFIG_MEMORY_SIZE
CONFIG_MEMORY_SOURCE = (
    'azahar src/core/memory.h:234-235 `CONFIG_MEMORY_VADDR = 0x1FF80000`, '
    '`CONFIG_MEMORY_SIZE = 0x00001000` ("Read-only page containing kernel and '
    'system configuration values"); 3dbrew Configuration_Memory: mapped as '
    'shared device (uncached) and read-only for ARM11 processes -- the host '
    'Unicorn map is plain Read, and NO uncached/device/MMU attribute is '
    'claimed by the engine')

# The page this host deliberately does NOT map: the neighbouring
# shared-time page at 0x1FF81000 (azahar src/core/memory.h:240-242) and the
# whole FCRAM are absent from this profile by construction.
TLS_AREA_VADDR = 0x1FF82000
TLS_AREA_SOURCE = ('azahar src/core/memory.h:243-244 `TLS_AREA_VADDR = '
                   '0x1FF82000` (TLS_AREA_VADDR_END = 0x1FF83000): the config '
                   'page [0x1FF80000,0x1FF81000) is disjoint from it, and the '
                   'runner verifies no mapped range of this run overlaps it')

# -- exheader ARM11 system-local-caps block (file offset 0x200) --------------
LOCAL_CAPS_OFFSET = 0x200
LOCAL_CAPS_SIZE = 0x78  # the struct spans 0x200..0x278 in the 0x400 exheader
LOCAL_CAPS_SOURCE = (
    'exheader file offset 0x200 = `struct ExHeader_ARM11_SystemLocalCaps` '
    '(azahar src/core/file_sys/ncch_container.h:169-199): program_id u64 '
    '@+0x00 (0x200), core_version u32 @+0x08 (0x208), n3ds_cpu_flags u8 '
    '@+0x0C (0x20C), n3ds_mode u8 @+0x0D (0x20D), flags0 u8 @+0x0E (0x20E) '
    'with system_mode = bits[4:7] (BitField<4,4>), priority u8 @+0x0F (0x20F), '
    'core1_schedule_flags u16 @+0x10 (0x210); the 0x200 placement is verified '
    'against the on-disk program_id 0x0004000000197100 and the reference '
    'tool\'s parse of the same bytes')

# -- the Old 3DS memory-region table (memory.cpp:30-41) ----------------------
# Row = MemoryMode value. Row 1 is absent: the source comments it "This
# appears to be unused", so it is not a legal layout and fails closed.
OLD_3DS_MEMORY_REGION_SIZES = {
    0: (0x04000000, 0x02C00000, 0x01400000),
    2: (0x06000000, 0x00C00000, 0x01400000),
    3: (0x05000000, 0x01C00000, 0x01400000),
    4: (0x04800000, 0x02400000, 0x01400000),
    5: (0x02000000, 0x04C00000, 0x01400000),
}
OLD_3DS_MODE_NAMES = {0: 'Prod', 2: 'Dev1', 3: 'Dev2', 4: 'Dev3', 5: 'Dev4'}
OLD_3DS_MEMORY_REGION_SIZES_SOURCE = (
    'azahar src/core/hle/kernel/memory.cpp:30-41 `memory_region_sizes[8][3]`, '
    'rows 0 and 2-5 under "Old 3DS layouts" (row 1 unused per the source\'s '
    'own comment; rows 6-7 are the New 3DS layouts and are NOT selectable '
    'under this profile). APPMEMALLOC is the WHOLE APPLICATION region '
    'capacity of that layout, written by MemoryInit (memory.cpp:62-65) as '
    '`config_mem.app_mem_alloc = memory_regions[0]->size` -- it is not a '
    'current free/allocatable remainder, and nothing is subtracted from it')
OLD_3DS_FCRAM_SIZE = 0x08000000
OLD_3DS_FCRAM_SOURCE = (
    'memory.cpp MemoryInit ASSERTs the three placed regions cover the whole '
    'FCRAM (`base == FCRAM_SIZE` on an Old 3DS); every Old row of the table '
    'sums to 0x08000000 (128 MiB), which this module re-checks at parse time')

# -- the four known fields of the page (config_mem.h:35-39) ------------------
# (name, page offset, the value source)
CONFIG_FIELD_OFFSETS = {
    'APPMEMTYPE': 0x30,
    'APPMEMALLOC': 0x40,
    'SYSMEMALLOC': 0x44,
    'BASEMEMALLOC': 0x48,
}
CONFIG_FIELD_SOURCES = {
    'APPMEMTYPE': ('azahar config_mem.h:35 `u32_le app_mem_type; // 30`; '
                   'value `static_cast<u8>(memory_mode)` (memory.cpp:62) = the '
                   'exheader system_mode parsed above'),
    'APPMEMALLOC': ('azahar config_mem.h:37 `u32_le app_mem_alloc; // 40`; '
                    'value `memory_regions[0]->size` from the row selected '
                    'above (memory.cpp:30-41, :62-65)'),
    'SYSMEMALLOC': ('azahar config_mem.h:38 `u32_le sys_mem_alloc; // 44`; '
                    'value `memory_regions[1]->size` (memory.cpp:30-41, :62-65)'),
    'BASEMEMALLOC': ('azahar config_mem.h:39 `u32_le base_mem_alloc; // 48`; '
                     'value `memory_regions[2]->size` (memory.cpp:30-41, :62-65)'),
}


class SystemProfileError(Exception):
    """The exheader does not yield a legal old3ds-exheader profile."""


def parse_arm11_system_local_caps(blob: bytes) -> dict:
    """Parse the ARM11 system-local-caps block of a 0x400-byte exheader.

    Fail-closed: a blob that is not exactly 0x400 bytes is rejected before any
    field is read. The n3ds fields are reported for the record but play NO
    role in selecting this profile (they only choose New3DS sub-layouts in
    the reference kernel).
    """
    if len(blob) != 0x400:
        raise SystemProfileError(
            f'exheader must be 0x400 bytes to carry the ARM11 caps block, '
            f'got {len(blob)}')
    program_id = struct.unpack_from('<Q', blob, LOCAL_CAPS_OFFSET + 0x00)[0]
    core_version = struct.unpack_from('<I', blob, LOCAL_CAPS_OFFSET + 0x08)[0]
    n3ds_cpu_flags = blob[LOCAL_CAPS_OFFSET + 0x0C]
    n3ds_mode = blob[LOCAL_CAPS_OFFSET + 0x0D]
    flags0 = blob[LOCAL_CAPS_OFFSET + 0x0E]
    priority = blob[LOCAL_CAPS_OFFSET + 0x0F]
    core1_schedule_flags = struct.unpack_from('<H', blob, LOCAL_CAPS_OFFSET + 0x10)[0]
    return {
        'block_offset': LOCAL_CAPS_OFFSET,
        'block_raw_hex': blob[LOCAL_CAPS_OFFSET:
                              LOCAL_CAPS_OFFSET + LOCAL_CAPS_SIZE].hex(),
        'program_id': program_id,
        'core_version': core_version,
        'n3ds_cpu_flags': n3ds_cpu_flags,
        'n3ds_mode': n3ds_mode,
        'flags0': flags0,
        'flags0_raw_hex': f'0x{flags0:02x}',
        'system_mode': (flags0 >> 4) & 0xF,
        'priority': priority,
        'core1_schedule_flags': core1_schedule_flags,
        'source': LOCAL_CAPS_SOURCE,
        'n3ds_fields_not_used_for_selection': (
            'n3ds_cpu_flags/n3ds_mode are the New3DS-only selectors of the '
            'reference kernel; they are reported from the real bytes but the '
            'Old/New choice of this profile is the explicit host setting, '
            'never inferred from them or from the exheader kernel version'),
    }


class SystemMemoryState:
    """The one read-only CONFIG_MEMORY page with its 16 proven-known bytes.

    The backing page is 0x1000 bytes (the runner writes it into the mapped
    page as the kernel initialization); the KNOWN MASK is what licenses guest
    reads. Exactly the four region fields are known; all other 4080 bytes are
    unknown and any guest access that touches one stops the run
    (``config_memory_unknown_read``) instead of serving an engine zero.
    """

    def __init__(self, profile: str, mode: int, sizes: tuple[int, int, int],
                 caps: dict):
        self.profile = profile
        self.mode = mode
        self.mode_name = OLD_3DS_MODE_NAMES[mode]
        self.sizes = sizes
        self.caps = caps
        self.page = bytearray(CONFIG_MEMORY_SIZE)
        self.known = bytearray(CONFIG_MEMORY_SIZE)
        values = {
            'APPMEMTYPE': mode,
            'APPMEMALLOC': sizes[0],
            'SYSMEMALLOC': sizes[1],
            'BASEMEMALLOC': sizes[2],
        }
        self.fields: list[dict] = []
        for name in ('APPMEMTYPE', 'APPMEMALLOC', 'SYSMEMALLOC', 'BASEMEMALLOC'):
            off = CONFIG_FIELD_OFFSETS[name]
            val = values[name]
            raw = val.to_bytes(4, 'little')
            self.page[off:off + 4] = raw
            self.known[off:off + 4] = b'\x01' * 4
            self.fields.append({
                'name': name,
                'offset': off,
                'offset_hex': f'0x{off:02X}',
                'vaddr': hex(CONFIG_MEMORY_VADDR + off),
                'value': val,
                'value_hex': f'0x{val:08x}',
                'raw_bytes_hex': raw.hex(),
                'size': 4,
                'value_kind': ('u32 (small u8 value, little-endian word)'
                                if name == 'APPMEMTYPE' else 'u32 bytes'),
                'source': CONFIG_FIELD_SOURCES[name],
            })

    # -- geometry ------------------------------------------------------------
    def covers(self, addr: int, size: int) -> str:
        """Where does [addr, addr+size) sit against the config page?"""
        if size <= 0:
            return 'outside'
        end = addr + size
        if addr >= CONFIG_MEMORY_VADDR_END or addr + size <= CONFIG_MEMORY_VADDR:
            return 'outside'
        if addr >= CONFIG_MEMORY_VADDR and end <= CONFIG_MEMORY_VADDR_END:
            return 'inside'
        return 'crosses_page_boundary'

    def guard_read(self, addr: int, size: int) -> tuple[bool, list[int]]:
        """May the CPU read [addr, addr+size)? Returns (ok, unknown_addrs).

        Any access that leaves the page, or touches a byte the kernel
        initialization never marked known, is refused: the engine's zero fill
        is not initialized content and no SDK default is guessed.
        """
        where = self.covers(addr, size)
        if where == 'outside':
            raise AssertionError('internal: guard_read called for a non-overlapping access')
        if where == 'crosses_page_boundary':
            # The access leaves the page: report the offending endpoints as
            # absolute addresses (the in-page unknown bytes are irrelevant --
            # the extent itself is not licensed).
            return (False, [a for a in (addr, addr + size)
                            if not (CONFIG_MEMORY_VADDR <= a < CONFIG_MEMORY_VADDR_END)])
        unknown = [CONFIG_MEMORY_VADDR + i
                   for i in range(addr - CONFIG_MEMORY_VADDR,
                                  addr - CONFIG_MEMORY_VADDR + size)
                   if not self.known[i]]
        return (not unknown, unknown)

    def read_watches(self) -> list[dict]:
        """One narrow read watch per known field (the runner's capture rule)."""
        return [{'base': CONFIG_MEMORY_VADDR + f['offset'],
                 'size': f['size'],
                 'field': f['name'],
                 'expected_value': f['value'],
                 'captures': []}
                for f in self.fields]

    # -- reporting -----------------------------------------------------------
    def known_bytes(self) -> int:
        return sum(self.known)

    def unknown_bytes(self) -> int:
        return CONFIG_MEMORY_SIZE - self.known_bytes()

    def as_record(self) -> dict:
        return {
            'profile': self.profile,
            'page': {
                'vaddr': hex(CONFIG_MEMORY_VADDR),
                'size': hex(CONFIG_MEMORY_SIZE),
                'end': hex(CONFIG_MEMORY_VADDR_END),
                'perm': 'Read',
                'state': 6,
                'state_name': 'Shared',
                'state_source': ('azahar src/core/hle/kernel/vm_manager.h:39-52 '
                                 '`enum class MemoryState` Shared = 6; '
                                 'memory.cpp:168-172 MapSharedPages maps CONFIG '
                                 'with MemoryState::Shared and reprots it Read'),
                'map_source': CONFIG_MEMORY_SOURCE,
                'not_mapped': ('the neighbouring 0x1FF81000 shared-time page, '
                               'the linear heap and the rest of FCRAM are NOT '
                               'mapped by this profile: exactly one 0x1000 '
                               'read-only page'),
            },
            'caps_parse': self.caps,
            'old_mode': self.mode,
            'mode_name': self.mode_name,
            'mode_source': ('exheader offset 0x20E flags0 bits[4:7] = system_mode '
                             f'({self.caps["flags0_raw_hex"]} -> {self.mode}); '
                             'a row of the Old 3DS table, fail-closed for any '
                             'other mode'),
            'fcram_sum_check': {
                'app_plus_sys_plus_base': (f'0x{self.sizes[0]:08x} + '
                                           f'0x{self.sizes[1]:08x} + '
                                           f'0x{self.sizes[2]:08x}'),
                'sum': self.sizes[0] + self.sizes[1] + self.sizes[2],
                'sum_equals_old_fcram_128mib':
                    self.sizes[0] + self.sizes[1] + self.sizes[2]
                    == OLD_3DS_FCRAM_SIZE,
                'source': OLD_3DS_FCRAM_SOURCE,
            },
            'region_size_table_source': OLD_3DS_MEMORY_REGION_SIZES_SOURCE,
            'fields': self.fields,
            'bytes_known': self.known_bytes(),
            'bytes_unknown': self.unknown_bytes(),
            'known_offsets': ([f'{f["offset_hex"]}..0x{f["offset"] + f["size"] - 1:02X}'
                                for f in self.fields]),
            'known_mask_note': (
                'the four region fields (16 bytes) are the ONLY initialized '
                'bytes; the remaining 4080 bytes of the page are unknown, and '
                'a guest read of any of them stops the run instead of serving '
                'an engine zero (firmware version words, unit info, clock '
                'fields, ... are never captured and never defaulted)'),
        }


def select_profile(blob: bytes, profile_name: str) -> SystemMemoryState:
    """Build the SystemMemoryState for ``profile_name`` from a real exheader.

    ``old3ds-exheader`` parses the title's declared system_mode from the
    caps block and selects the matching row of the Old 3DS table. Modes that
    are not Old 3DS rows (the unused row 1, the New 3DS rows 6/7, or an
    undefined value) fail closed: no default 3, no random firmware.
    """
    if profile_name not in ('old3ds-exheader',):
        raise SystemProfileError(f'unknown system profile {profile_name!r}')
    caps = parse_arm11_system_local_caps(blob)
    mode = caps['system_mode']
    if mode not in OLD_3DS_MEMORY_REGION_SIZES:
        raise SystemProfileError(
            f'exheader system_mode {mode} (flags0 {caps["flags0_raw_hex"]} at '
            '0x20E) is not an Old 3DS layout row of the reference kernel\'s '
            'memory_region_sizes table (rows 0,2-5; row 1 unused, rows 6-7 '
            'are New 3DS): the old3ds-exheader profile fails closed instead '
            'of substituting a default or a New 3DS layout')
    sizes = OLD_3DS_MEMORY_REGION_SIZES[mode]
    if sum(sizes) != OLD_3DS_FCRAM_SIZE:
        raise SystemProfileError(
            f'internal: Old 3DS row {mode} does not sum to FCRAM '
            f'{OLD_3DS_FCRAM_SIZE:#x}: the table is corrupted, refusing to '
            'run with it')
    return SystemMemoryState(profile_name, mode, sizes, caps)
