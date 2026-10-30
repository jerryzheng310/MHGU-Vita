"""Application ResourceLimit backing + the App Commit ledger (opt-in).

This module is the pure, VM-free model behind the ``--resource-limits
application-commit`` opt-in. It carries exactly two things and nothing more:

  * the per-category ``ResourceLimit`` backing object -- the ONE object the
    reference kernel owns per category (``ResourceLimitList::resource_limits``,
    azahar ``src/core/hle/kernel/resource_limit.cpp:167-253``), which survives
    every query-handle close and is never a handle-table entry; and
  * the ``AppCommitLedger`` -- the structured initial charge of the
    Application category's ``Commit`` value, derived from the ACTUAL page
    ranges this run's runner mapped into the engine, NOT from a hand-written
    address-space table and NOT from the 80 MiB ``APPMEMALLOC`` capacity.

Everything here is a reference-kernel (Azahar) compatibility model, not a
retail capture: the initial Commit figure is what the reference kernel's
``Process::Run`` mapping path would have reserved, re-derived from this run's
own successful mappings. No byte is a Nintendo-observed value.

Charging rule (the reference kernel, read-only and cited per source):
  * ``Process::Run`` maps the Code, ROData and Data segments AND the main
    thread's stack through ``HeapAllocate`` (azahar
    ``src/core/hle/kernel/process.cpp:224-248``), and ``HeapAllocate``
    unconditionally ends with ``resource_limit->Reserve(Commit, size)``
    (process.cpp:345-347). The segment sizes are the exheader's page-rounded
    counts (``loader/ncch.cpp:144-165``: text = text_pages*0x1000, rodata =
    rodata_pages*0x1000, data = data_pages*0x1000 + align_up(bss_size,0x1000),
    stack = the declared stack size).
  * ``Process::AllocateThreadLocalStorage`` (process.cpp:483-497) allocates a
    page from the BASE region with ``LinearAllocate`` and records
    ``memory_used += page`` but contains NO ``Reserve(Commit, ...)`` -- so TLS
    is NOT charged to the Application Commit.
  * the CONFIG_MEMORY / shared-time pages are mapped by
    ``KernelSystem::MapSharedPages`` (memory.cpp:167-180) directly from the
    config/shared handlers with ``MemoryState::Shared`` and never touch the
    ResourceLimit -- so they are NOT charged either.

The ledger therefore charges the five mapped page ranges the runner actually
registered for text, rodata, data, BSS and stack, and explicitly excludes the
config page and the TLS page with their source. It verifies page alignment,
coverage, no overlap and no duplicate seed, and that the total does not exceed
the Application capacity (the ``APPMEMALLOC`` region size of the selected Old
3DS layout row). It is seeded once from the real mappings; a ledger that was
never seeded cannot answer a Commit query (fail closed), and the current
Commit is never taken from the capacity or defaulted to zero.
"""
from __future__ import annotations

# Page size, identical to kernel_3ds.PAGE_SIZE and code_boot.PAGE. Defined here
# so this module stays import-cycle-free (kernel_3ds imports this one).
PAGE = 0x1000

# azahar `src/core/hle/kernel/resource_limit.h:16-21`
# `enum class ResourceLimitCategory : u8`.
RESOURCE_LIMIT_CATEGORY_NAMES = {
    0: 'Application',
    1: 'SysApplet',
    2: 'LibApplet',
    3: 'Other',
}

# azahar `src/core/hle/kernel/resource_limit.h:24-26`
# `enum class ResourceLimitType : u32`. Only ``Commit`` (id 1) is answered by
# this round; every other id is unsupported (no default zero array is served).
RESOURCE_LIMIT_TYPE_NAMES = {
    0: 'Priority',
    1: 'Commit',
    2: 'Thread',
    3: 'Event',
    4: 'Mutex',
    5: 'Semaphore',
    6: 'Timer',
    7: 'SharedMemory',
    8: 'AddressArbiter',
    9: 'CpuTime',
    10: 'Max',
}
RESOURCE_LIMIT_TYPE_COMMIT = 1
RESOURCE_LIMIT_TYPE_COUNT = 10  # `Max` -- the array length (resource_limit.h:79)
# The only category this feature answers: the exheader byte must name it.
RESOURCE_LIMIT_CATEGORY_APPLICATION = 0

# The exheader byte that names this process's resource limit category. It is the
# last byte of the 0x20-byte ``StorageInfo`` of the ARM11 system-local caps
# block (exheader file offset 0x200), i.e. reserved[0..0xE] at 0x360..0x36E and
# the category byte at 0x36F. azahar `loader/ncch.cpp:177-181` reads
# ``arm11_system_local_caps.resource_limit_category`` (offset 0x36F in the
# 0x400-byte exheader) and calls ``ResourceLimit().GetForCategory(category)``.
RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET = 0x36F


class ResourceLimitError(Exception):
    """The exheader category byte or a ledger seed is not a usable value."""


def parse_resource_limit_category(blob: bytes) -> dict:
    """Parse the process's resource limit category from a real exheader.

    Fail-closed: the blob must be a full 0x400-byte exheader and the category
    byte must name one of the four reference-kernel categories. A missing
    (zero-length) or out-of-range byte is an error, never a default-to-
    Application guess. The raw byte and its file offset are returned for the
    report.
    """
    if len(blob) != 0x400:
        raise ResourceLimitError(
            f'exheader must be 0x400 bytes to carry the ARM11 caps block, '
            f'got {len(blob)}')
    raw = blob[RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET]
    name = RESOURCE_LIMIT_CATEGORY_NAMES.get(raw)
    if name is None:
        raise ResourceLimitError(
            f'exheader resource limit category byte {raw:#04x} at offset '
            f'{RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET:#x} names no '
            'reference-kernel category (0..3); refusing to default to '
            'Application')
    return {
        'raw': raw,
        'name': name,
        'offset': RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET,
        'offset_hex': f'0x{RESOURCE_LIMIT_CATEGORY_EXHEADER_OFFSET:X}',
        'source': ('exheader offset 0x36F, the category byte of the ARM11 '
                   'system-local caps StorageInfo; azahar loader/ncch.cpp:177-181 '
                   'reads it into ResourceLimit().GetForCategory()'),
    }


class AppCommitLedger:
    """The structured initial ``Commit`` charge of one resource limit.

    Built from a list of charge entries -- each the base/size of a page range
    this run actually mapped -- plus the category capacity. ``seed()`` runs the
    verification (alignment, coverage, no overlap, no duplicate seed, total
    within capacity) and produces the current Commit value. Before ``seed()``
    the ledger is ``seeded == False`` and ``commit_value`` is ``None``: a
    query of an unseeded ledger fails closed instead of answering zero.
    """

    def __init__(self, category: int, capacity: int, capacity_source: str):
        if capacity <= 0:
            raise ResourceLimitError(
                f'Application capacity {capacity:#x} must be a positive byte count')
        self.category = category
        self.category_name = RESOURCE_LIMIT_CATEGORY_NAMES.get(category, str(category))
        self.capacity = capacity
        self.capacity_source = capacity_source
        self.entries: list[dict] = []
        self.seeded = False
        self._commit: int | None = None

    def seed(self, charges: list[dict]) -> int:
        """Verify and install the structured charge entries; return the total.

        Each entry is ``{'name', 'base', 'size', 'charged', ...}``. Charged
        entries must be page-aligned, non-empty, pairwise disjoint, disjoint
        from the excluded entries, and unique (no duplicate seed). The sum of
        the charged sizes is the current Commit and must not exceed the
        category capacity. The total must be non-zero (a zero charge would be
        an unaccounted, empty ledger).
        """
        if self.seeded:
            raise ResourceLimitError('the App Commit ledger was already seeded')
        if not charges:
            raise ResourceLimitError('no charge entries supplied; refusing to seed an empty ledger')
        charged = [c for c in charges if c.get('charged')]
        excluded = [c for c in charges if not c.get('charged')]
        if not charged:
            raise ResourceLimitError('no charged entries among the supplied ranges; the ledger would be empty')
        seen: set[tuple[int, int]] = set()
        for c in charged:
            base, size = c['base'], c['size']
            if size <= 0:
                raise ResourceLimitError(f"charged entry {c['name']!r} has non-positive size {size:#x}")
            if base % PAGE or size % PAGE:
                raise ResourceLimitError(
                    f"charged entry {c['name']!r} [{base:#x},{base + size:#x}) is not "
                    f'page aligned ({PAGE:#x})')
            key = (base, size)
            if key in seen:
                raise ResourceLimitError(
                    f"duplicate seed: charged entry {c['name']!r} [{base:#x},{base + size:#x}) "
                    'appears more than once')
            seen.add(key)
        # Overlap detection runs in a separate pass so a fully-identical
        # duplicate is reported as a duplicate (above), not as an overlap.
        for c in charged:
            base, size = c['base'], c['size']
            for o in charged:
                if o is c:
                    continue
                ob, os_ = o['base'], o['size']
                if base < ob + os_ and ob < base + size:
                    raise ResourceLimitError(
                        f"charged entries {c['name']!r} [{base:#x},{base + size:#x}) and "
                        f"{o['name']!r} [{ob:#x},{ob + os_:#x}) overlap")
            for o in excluded:
                ob, os_ = o['base'], o['size']
                if ob <= 0 and os_ <= 0:
                    continue
                if base < ob + os_ and ob < base + size:
                    raise ResourceLimitError(
                        f"charged entry {c['name']!r} [{base:#x},{base + size:#x}) overlaps "
                        f"excluded range {o['name']!r} [{ob:#x},{ob + os_:#x})")
        total = sum(c['size'] for c in charged)
        if total == 0:
            raise ResourceLimitError('the charged total is zero; the ledger would be an unaccounted empty Commit')
        if total > self.capacity:
            raise ResourceLimitError(
                f'charged total {total:#x} exceeds the {self.category_name} capacity '
                f'{self.capacity:#x}; refusing to over-commit the ledger')
        self.entries = list(charges)
        self.seeded = True
        self._commit = total
        return total

    def charge(self, name: str, base: int, size: int, perm,
               source: str) -> int:
        """Charge one more ACTUAL successful mapping into a seeded ledger.

        The runtime counterpart of :meth:`seed` for a mapping made AFTER the
        initial seed (this round: a SVC 0x01 heap COMMIT). The new range must
        be page-aligned, non-empty, unique, and disjoint from every existing
        entry (charged or excluded -- an entry is a range this run actually
        mapped, so overlap is double charging). The new commit total must not
        exceed the category capacity: the reference emulator's
        ``ResourceLimit::Reserve`` only LOGS on overflow and still returns
        success (resource_limit.cpp), a defect this host deliberately does
        NOT copy -- an over-capacity charge raises and the caller rolls back
        its mapping. Returns the new commit total.
        """
        if not self.seeded:
            raise ResourceLimitError(
                'the App Commit ledger was never seeded; a runtime charge '
                'would have no baseline to extend')
        commit = self._commit
        if commit is None:  # narrowed from the seeded check above
            raise ResourceLimitError(
                'internal: seeded ledger without a commit total')
        if size <= 0:
            raise ResourceLimitError(
                f'charge {name!r} has non-positive size {size:#x}')
        if base % PAGE or size % PAGE:
            raise ResourceLimitError(
                f'charge {name!r} [{base:#x},{base + size:#x}) is not '
                f'{PAGE:#x}-aligned')
        for c in self.entries:
            if (c['base'], c['size']) == (base, size):
                raise ResourceLimitError(
                    f'duplicate charge: range [{base:#x},{base + size:#x}) '
                    f'is already in the ledger as {c["name"]!r}')
            if base < c['base'] + c['size'] and c['base'] < base + size:
                raise ResourceLimitError(
                    f'charge {name!r} [{base:#x},{base + size:#x}) overlaps '
                    f'existing ledger entry {c["name"]!r} '
                    f'[{c["base"]:#x},{c["base"] + c["size"]:#x}): the '
                    'range is already accounted for')
        new_commit = commit + size
        if new_commit > self.capacity:
            raise ResourceLimitError(
                f'charge of {size:#x} would commit {new_commit:#x}, '
                f'exceeding the {self.category_name} capacity '
                f'{self.capacity:#x}; refusing (the reference kernel\'s '
                'Reserve only logs on overflow and still succeeds -- that '
                'defect is deliberately not copied)')
        self.entries.append({
            'name': name,
            'base': base,
            'size': size,
            'charged': True,
            'perm': _prot_name(perm),
            'source': source,
        })
        self._commit = new_commit
        return new_commit

    @property
    def commit_value(self) -> int | None:
        return self._commit

    @property
    def charged_total(self) -> int:
        return sum(c['size'] for c in self.entries if c.get('charged'))

    def as_record(self) -> dict:
        return {
            'category': self.category,
            'category_name': self.category_name,
            'capacity': self.capacity,
            'capacity_hex': f'0x{self.capacity:08x}',
            'capacity_source': self.capacity_source,
            'seeded': self.seeded,
            'commit_value': self._commit,
            'commit_value_hex': f'0x{self._commit:08x}' if self._commit is not None else None,
            'commit_value_bytes': self._commit,
            'headroom': (self.capacity - self._commit) if self._commit is not None else None,
            'charged_total': self.charged_total if self.seeded else None,
            'entries': [
                {
                    'name': c['name'],
                    'base': c['base'],
                    'base_hex': f'0x{c["base"]:08x}',
                    'size': c['size'],
                    'size_hex': f'0x{c["size"]:08x}',
                    'end_hex': f'0x{c["base"] + c["size"]:08x}',
                    'charged': bool(c.get('charged')),
                    'perm': c.get('perm'),
                    'exclusion_reason': c.get('exclusion_reason'),
                }
                for c in self.entries
            ],
            'within_capacity': (self._commit is not None and self._commit <= self.capacity),
            'note': ('the current Commit is the sum of the page ranges this run '
                     'actually mapped for the process image and stack, derived '
                     'from the real mappings, NOT from the capacity and NOT a '
                     'captured hardware figure'),
        }


class ResourceLimit:
    """The per-category backing object the reference kernel owns once.

    It is NOT a handle-table entry and never is: query handles (the SVC 0x38
    result) are separate objects that reference this one, and closing a query
    drops only that reference. The ``Commit`` limit is the category capacity
    (the whole APPLICATION region size, per azahar
    ``resource_limit.cpp:173,177``), and the current ``Commit`` value is
    seeded from the :class:`AppCommitLedger`. Query and close operations do
    not modify the charges.
    """

    def __init__(self, category: int, capacity: int, capacity_source: str,
                 name: str = 'Applications'):
        self.ledger = AppCommitLedger(category, capacity, capacity_source)
        self.category = category
        self.category_name = RESOURCE_LIMIT_CATEGORY_NAMES.get(category, str(category))
        self.name = name
        self.capacity = capacity
        # The exheader category parse record (raw byte, file offset, source) that
        # named this category; set by the runner when it builds the backing.
        self.category_exheader: dict | None = None
        # The reference kernel's per-type limit table (resource_limit.cpp:170-182).
        # Only Commit is answered this round; the rest are recorded but
        # unsupported by the query service (no default zero array is served).
        self.limit_values: dict[int, int] = {
            RESOURCE_LIMIT_TYPE_COMMIT: capacity,
        }
        self.current_values: dict[int, int] = {}

    def seed(self, charges: list[dict]) -> int:
        total = self.ledger.seed(charges)
        self.current_values[RESOURCE_LIMIT_TYPE_COMMIT] = total
        return total

    def charge(self, name: str, base: int, size: int, perm,
               source: str) -> int:
        """Charge one more actual mapping; the current Commit value and the
        ledger move together (a query of Commit afterwards returns the new
        total)."""
        total = self.ledger.charge(name, base, size, perm, source)
        self.current_values[RESOURCE_LIMIT_TYPE_COMMIT] = total
        return total

    @property
    def seeded(self) -> bool:
        return self.ledger.seeded

    def get_current_value(self, type_id: int) -> int:
        if type_id not in self.current_values:
            raise ResourceLimitError(
                f'resource limit type {type_id} has no seeded current value; '
                'refusing to answer an unseeded/unsupported type with a default')
        return self.current_values[type_id]

    def get_limit_value(self, type_id: int) -> int:
        if type_id not in self.limit_values:
            raise ResourceLimitError(
                f'resource limit type {type_id} has no limit in this model; '
                'refusing to invent one')
        return self.limit_values[type_id]

    def commit_value(self) -> int:
        return self.get_current_value(RESOURCE_LIMIT_TYPE_COMMIT)

    def as_record(self) -> dict:
        return {
            'object': 'ResourceLimit (per-category backing, NOT a handle-table entry)',
            'category': self.category,
            'category_name': self.category_name,
            'name': self.name,
            'capacity': self.capacity,
            'capacity_hex': f'0x{self.capacity:08x}',
            'limit_values': {RESOURCE_LIMIT_TYPE_NAMES.get(k, k): v
                              for k, v in self.limit_values.items()},
            'current_values': {RESOURCE_LIMIT_TYPE_NAMES.get(k, k): v
                                for k, v in self.current_values.items()},
            'ledger': self.ledger.as_record(),
            'survives_query_close': True,
        }


def build_charges_from_mapped(mapped: list[dict]) -> list[dict]:
    """Turn the runner's ACTUAL successful mappings into structured charges.

    The charged entries are the five page ranges the runner registered for the
    process image and stack (text, rodata, data, BSS, stack); the excluded
    entries are the config page and the TLS page, which the reference kernel
    maps without reserving Application Commit. The input is the ``mapped``
    list the runner built from its real engine mappings -- nothing is taken
    from a hand-written table or from the capacity.
    """
    charges: list[dict] = []
    for m in mapped:
        kind = m.get('kind')
        base, size = m.get('base', 0), m.get('size', 0)
        if kind in ('text', 'rodata', 'data', 'bss', 'stack'):
            charges.append({
                'name': kind,
                'base': base,
                'size': size,
                'charged': True,
                'perm': _prot_name(m.get('prot')),
                'source': (f"runner-mapped {kind!r} range "
                            f'[{base:#x},{base + size:#x}) from this run\'s real '
                            'engine mappings'),
            })
        elif kind == 'config_page':
            charges.append({
                'name': 'config_page',
                'base': base,
                'size': size,
                'charged': False,
                'perm': _prot_name(m.get('prot')),
                'exclusion_reason': (
                    'the CONFIG_MEMORY page is mapped read-only Shared by the '
                    'reference kernel\'s MapSharedPages (memory.cpp:167-180) '
                    'directly from the config handler; it never touches the '
                    'ResourceLimit, so it is not charged to Application Commit'),
            })
        elif kind == 'tls_page':
            charges.append({
                'name': 'tls_page',
                'base': base,
                'size': size,
                'charged': False,
                'perm': _prot_name(m.get('prot')),
                'exclusion_reason': (
                    'the TLS page is allocated from the BASE region by '
                    'Process::AllocateThreadLocalStorage (process.cpp:483-497) '
                    'via LinearAllocate, which records memory_used but performs '
                    'no Reserve(Commit, ...) -- so TLS is not charged to '
                    'Application Commit'),
            })
    return charges


def _prot_name(prot: int | None) -> str | None:
    if prot is None:
        return None
    # Map a Unicorn protection bitmask to a readable r/w/x string.
    names = []
    if prot & 1:  # UC_PROT_READ
        names.append('r')
    if prot & 2:  # UC_PROT_WRITE
        names.append('w')
    if prot & 4:  # UC_PROT_EXEC
        names.append('x')
    return ''.join(names) if names else 'none'
