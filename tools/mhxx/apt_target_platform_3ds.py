"""APT:A command 0x101 GetTargetPlatform model with a replaceable target provider.

Source of the transaction (pinned reference, NOT this repo's code):

* ``apt_a.cpp:102`` registers ``{0x0101, &APT_A::GetTargetPlatform}``.
* ``apt.cpp:1502-1510``: the handler takes **no** parameters
  (``MakeBuilder(2, 0); rb.Push(ResultSuccess); rb.PushEnum(
  applet_manager.GetTargetPlatform());``) and the reply therefore has TWO normal
  words and zero translate words even though the request declares a 4-byte span.
* ``applet_manager.h:110-113``: ``enum class TargetPlatform : u8 { Old3ds = 0,
  New3ds = 1 }`` -- the numeric values are 0 and 1, not a guess.
* ``applet_manager.cpp:1288-1294``: ``Settings::values.is_new_3ds.GetValue() &&
  !new_3ds_mode_blocked ? New3ds : Old3ds``. ``apt.h:1022-1033`` documents that
  retail decides this through ``PTMSYSM::CheckNew3DS`` and an NS state /
  ``PrepareToStartApplication`` flag (bit 8). Those are REFERENCE comments: this
  module performs **no** PTM/NS/hardware query and models no ``is_new_3ds``,
  ``new_3ds_mode_blocked`` or PTM-initialized field.

What a *declared* profile can and cannot say
--------------------------------------------
An effective target is the value the handler would push -- it is **not** the
physical console model. ``New3ds`` can be blocked and then the effective target
is ``Old3ds`` on new hardware, so a declared ``old3ds`` target never proves the
run is on an old console; conversely nothing in the 80MiB Application backing or
the exheader proves a physical model either. This module therefore never
derives a target from memory size, exheader, system profile or any other
host-observable fact, and never seeds an emulator default as an observation.

Replaceable provider
--------------------
The effective target comes from ONE read-only provider object owned by the real
shared ``APT:A`` backend (:class:`kernel_3ds.APTServerService`), injected at
construction or replaced on the backend before the run. The kernel and the
runner only ever call this public interface -- they never test a concrete
provider class and never special-case a temporary policy:

    availability()                     -> {'ok', 'reason'}
    query()                            -> {'ok', 'known', 'value', 'provenance'}
    expected_post(query, before)       -> independent expectation (no query call)
    apply(query)                       -> the ONE provider-side effect (count)
    snapshot()                         -> opaque restorable provider state
    restore(snapshot)                  -> {'ok', 'changed'}
    record()                           -> bounded primitive record

:class:`FailClosedTargetPlatformProvider` is the default and knows no value, so
``prepare`` refuses. :class:`DeclaredOld3dsEffectiveTargetProvider` is the only
provider this round ships for the ``old3ds-effective-target`` profile: its value
is an explicit HOST DECLARATION plus the pinned enum source, nothing else.

Only the actual typed, owned, registered ``APT:A`` client session with the exact
``0x01010000`` header (0 normal / 0 translate words, 4-byte span, all four
request bytes guest-known), a running current ARM main thread and the strong
live root graph is accepted. Every other command, header, span, ownership,
knownness or provider state fails closed with no reply, no Result and no state
change; the accepted ``apt_command_unimplemented`` / ``srv_ipc_failclosed``
boundary of every other profile is untouched.
"""
from __future__ import annotations

import struct

import apt_lock_3ds
import apt_screen_capture_3ds
import srv_ipc

POLICIES = ('none', 'old3ds-effective-target')

COMMIT = '01623d2fb707317410225c0eced82e3e0c84edc1'
SOURCES = (
    f'Azahar {COMMIT} src/core/hle/service/apt/apt_a.cpp:102 (command 0x0101)',
    (f'Azahar {COMMIT} src/core/hle/service/apt/apt.cpp:1502-1510 '
    '(GetTargetPlatform: no parameters, MakeBuilder(2,0), Push(ResultSuccess), '
    'PushEnum(applet_manager.GetTargetPlatform()))'),
    (f'Azahar {COMMIT} src/core/hle/service/apt/applet_manager.h:110-113 '
    '(enum class TargetPlatform : u8 { Old3ds = 0, New3ds = 1 })'),
    (f'Azahar {COMMIT} src/core/hle/service/apt/applet_manager.cpp:1288-1294 '
    '(is_new_3ds && !new_3ds_mode_blocked ? New3ds : Old3ds)'),
    (f'Azahar {COMMIT} src/core/hle/service/apt/apt.h:1022-1033 '
    '(REFERENCE comment: retail uses PTMSYSM::CheckNew3DS and NS state / '
    'PrepareToStartApplication bit 8; NOT implemented here)'),
    (f'Azahar {COMMIT} src/core/hle/ipc_helpers.h:186-209 and ipc.h:38-63 '
    '(MakeBuilder normal/translate counts, reply header bitfield)'),
)

COMMAND_ID = 0x101
#: translate=0 | normal=0 | command=0x0101 -- the two captured header bytes at
#: TLS+0x80 of the original request (`00000101`).
REQUEST_HEADER = 0x01010000
#: MakeBuilder(2, 0) reply header: translate 0, normal 2, command 0x0101.
REPLY_HEADER = 0x01010080
RESULT_SUCCESS = 0
TARGET_OLD3DS = 0
TARGET_NEW3DS = 1
#: The request really declares only its 4-byte header span ...
DECLARED_SPAN = 4
#: ... but the reply is 12 bytes (header + Result + target); only the first four
#: request bytes have to be guest-known, the eight reply bytes are overwritten.
REPLY_BYTES = 12
COMMAND_BUFFER_OFFSET = 0x80
KIND = 'apt_target_platform_query'
SUPPORTED_TARGETS = (TARGET_OLD3DS,)

#: The reply word 1 lives at TLS+0x84 (service Result) and word 2 at TLS+0x88
#: (effective target); the real caller loads them at the captured return PC.
RESULT_OFFSET = 4
TARGET_OFFSET = 8

DECLARED_PROVENANCE = (
    'explicit host declaration (--apt-target-platform old3ds-effective-target); '
    'the value is the EFFECTIVE applet-manager target, not a physical console '
    'model and not a hardware observation; the pinned source only fixes the enum '
    '(Old3ds = 0) and the retail New3ds condition, which this round does not '
    'query (no PTM/NS/3DS probe, no is_new_3ds or mode-blocked field)')
NO_HARDWARE_PROVENANCE = (
    'no boot/hardware inference: the 80MiB Application backing, the exheader '
    'system profile and the emulator defaults prove no physical model')


def make_reply_header() -> int:
    """``MakeBuilder(2, 0)`` for command 0x0101, computed from the bitfield."""
    return (COMMAND_ID << 16) | (2 << 6) | 0


def _check_header_constants() -> None:
    """The published constants really are the documented bitfields."""
    if (make_reply_header() != REPLY_HEADER or REPLY_HEADER >> 16 != COMMAND_ID
            or (REPLY_HEADER >> 6) & 0x3F != 2 or REPLY_HEADER & 0x3F != 0):
        raise ValueError('APT GetTargetPlatform reply header constants are inconsistent')


_check_header_constants()


class TargetPlatformProvider:
    """Read-only effective-target provider: the ONE future platform seam.

    A real backend (e.g. a later PTM/NS-backed query) replaces this object on the
    backend before the run. The transaction calls only these methods, so it never
    has to know which concrete provider is installed.
    """

    name = 'abstract'

    def availability(self) -> dict:
        """Read-only readiness; ``{'ok': bool, 'reason': str|None}``."""
        raise NotImplementedError

    def query(self) -> dict:
        """The ACTUAL read-only query; must not change any platform state."""
        raise NotImplementedError

    def expected_post(self, query: dict, before: dict) -> dict:
        """Independent expectation; must NOT call :meth:`query` (no self-compare)."""
        raise NotImplementedError

    def apply(self, query: dict) -> dict:
        """The ONE provider-side effect (its own query count), applied at commit."""
        raise NotImplementedError

    def snapshot(self) -> dict:
        """Opaque restorable provider state for the transaction's undo."""
        raise NotImplementedError

    def restore(self, snapshot: dict) -> dict:
        """Restore exactly :meth:`snapshot` state; ``{'ok', 'changed'}``."""
        raise NotImplementedError

    def record(self) -> dict:
        """Bounded primitive record of the provider's own state."""
        raise NotImplementedError

    def value(self):
        """The declared/queried value or ``None`` when unknown (never 0 by default)."""
        raise NotImplementedError


class FailClosedTargetPlatformProvider(TargetPlatformProvider):
    """Default provider: NO value is known, so every query is refused."""

    name = 'fail-closed-unknown'

    def availability(self) -> dict:
        return {'ok': True, 'reason': None}

    def query(self) -> dict:
        return {'ok': True, 'known': False, 'value': None,
                'provenance': ('no effective TargetPlatform source is connected: '
                               'the default provider refuses instead of assuming a '
                               'console model'),
                'source': 'none'}

    def expected_post(self, query: dict, before: dict) -> dict:
        return {'ok': False, 'reason': 'unknown_target_has_no_expectation'}

    def apply(self, query: dict) -> dict:
        return {'ok': False, 'reason': 'unknown_target_has_no_effect'}

    def snapshot(self) -> dict:
        return {'provider': self.name, 'value': None, 'queries': 0}

    def restore(self, snapshot: dict) -> dict:
        """A snapshot of ANOTHER provider is refused, never silently "restored"."""
        if not isinstance(snapshot, dict) or snapshot.get('provider') != self.name:
            return {'ok': False, 'changed': False, 'reason': 'snapshot_provider_mismatch'}
        if snapshot.get('value') is not None or type(snapshot.get('queries')) is not int:
            return {'ok': False, 'changed': False, 'reason': 'snapshot_not_this_unknown_state'}
        return {'ok': True, 'changed': False, 'reason': None}

    def record(self) -> dict:
        return {'provider': self.name, 'queried_value': None, 'known': False,
                'queries': 0, 'provenance': None,
                'limit': 'refuses every 0x101 request; nothing is assumed'}

    def value(self):
        return None


class DeclaredOld3dsEffectiveTargetProvider(TargetPlatformProvider):
    """Explicit DECLARED effective target ``Old3ds = 0`` (never a hardware claim).

    The provider owns exactly one value plus its own read-only query count. It
    never seeds ``is_new_3ds``, a mode-blocked flag, a PTM initialized flag or
    any other unmodelled platform field.
    """

    name = 'declared-old3ds-effective-target'

    def __init__(self, declared_effective_target: int = TARGET_OLD3DS) -> None:
        if type(declared_effective_target) is not int:
            raise TypeError('the declared effective target must be an int')
        if declared_effective_target not in SUPPORTED_TARGETS:
            raise ValueError('this round declares only the Old3ds effective target 0')
        self.declared_effective_target = declared_effective_target
        self.queries: int = 0

    def value(self):
        return self.declared_effective_target

    def availability(self) -> dict:
        if type(self.queries) is not int or self.queries < 0:
            return {'ok': False, 'reason': 'declared_provider_state_not_typed'}
        return {'ok': True, 'reason': None}

    def query(self) -> dict:
        """Read-only query: no counter, no platform field, no hardware access."""
        return {'ok': True, 'known': True, 'value': self.declared_effective_target,
                'value_source': 'declared_effective_target',
                'provenance': DECLARED_PROVENANCE, 'source': SOURCES[2],
                'physical_model_claim': None,
                'hardware_observation': False}

    def expected_post(self, query: dict, before: dict) -> dict:
        """Independent expectation built from values, never from a second query."""
        if not isinstance(query, dict) or query.get('known') is not True:
            return {'ok': False, 'reason': 'query_not_known'}
        if type(query.get('value')) is not int:
            return {'ok': False, 'reason': 'query_value_not_typed'}
        prior = before.get('queries') if isinstance(before, dict) else None
        if type(prior) is not int:
            return {'ok': False, 'reason': 'provider_prior_count_unknown'}
        return {'ok': True, 'value': query['value'], 'queries': prior + 1,
                'value_is_declared_not_observed': True,
                'expected_from': 'query value + pre-boundary provider count'}

    def apply(self, query: dict) -> dict:
        if not isinstance(query, dict) or query.get('known') is not True:
            return {'ok': False, 'reason': 'query_not_known'}
        self.queries += 1
        return {'ok': True, 'queries': self.queries}

    def snapshot(self) -> dict:
        return {'provider': self.name, 'value': self.declared_effective_target,
                'queries': self.queries}

    def restore(self, snapshot: dict) -> dict:
        """Restore the WHOLE snapshot (declared value AND count) atomically.

        The snapshot is validated completely BEFORE any field is touched: a
        snapshot from another provider, a value that is not the typed integer
        ``Old3ds`` effective target, or a count that is not a typed non-negative
        int leaves this provider exactly as it was. Restoring only the count
        would let a corrupted declared value survive a rollback.
        """
        if not isinstance(snapshot, dict) or snapshot.get('provider') != self.name:
            return {'ok': False, 'changed': False, 'reason': 'snapshot_provider_mismatch'}
        value = snapshot.get('value')
        queries = snapshot.get('queries')
        if type(value) is not int or value not in SUPPORTED_TARGETS:
            return {'ok': False, 'changed': False,
                    'reason': 'snapshot_value_not_typed_old3ds'}
        if type(queries) is not int or queries < 0:
            return {'ok': False, 'changed': False,
                    'reason': 'snapshot_queries_not_typed_count'}
        changed = (self.declared_effective_target != value) or (self.queries != queries)
        self.declared_effective_target = value
        self.queries = queries
        return {'ok': True, 'changed': changed, 'reason': None,
                'restored_value': hex(value), 'restored_queries': queries}

    def record(self) -> dict:
        return {'provider': self.name,
                'declared_effective_target': hex(self.declared_effective_target),
                'declared_effective_target_typed_int': type(self.declared_effective_target) is int,
                'known': True, 'value_is_effective_target_not_model': True,
                'queries': self.queries,
                'provenance': DECLARED_PROVENANCE,
                'not_hardware': NO_HARDWARE_PROVENANCE,
                'source': SOURCES[2],
                'unmodelled_fields': ['is_new_3ds', 'new_3ds_mode_blocked',
                                      'PTM_initialized', 'NS_state',
                                      'PrepareToStartApplication'],
                'limit': ('a declared effective target is a host compatibility '
                          'declaration: New3ds can be blocked and then the effective '
                          'target is Old3ds on new hardware, so this value proves '
                          'neither the physical model nor a hardware probe')}


def provider_for_policy(policy: str) -> TargetPlatformProvider:
    """The provider a policy selects; ``none`` gets the fail-closed object."""
    if policy == 'old3ds-effective-target':
        return DeclaredOld3dsEffectiveTargetProvider()
    if policy in (None, 'none'):
        return FailClosedTargetPlatformProvider()
    raise ValueError(f'unknown apt-target-platform policy {policy!r} (known: '
                     + ', '.join(POLICIES) + ')')


class TargetPlatformPlan:
    """One validated command-0x101 request bound to the ACTUAL live objects.

    Holds real objects, geometry tuples and frozen primitive values; it is never
    serialized. The deferred stopped-engine transaction commits it only after the
    live roots, the trap scene and the independent provider expectation verify.
    """

    def __init__(self, kernel, backend, session, snapshot, uc, address, provider,
                 query, bindings, expected_reply_before) -> None:
        self.kernel = kernel
        self.backend = backend
        self.provider = provider
        self.query = query
        self.session = session
        self.server_session = getattr(session, 'server_session', None)
        self.transport = bindings.get('transport')
        self.manager = bindings.get('manager')
        self.thread = bindings.get('thread')
        self.handles = bindings.get('handles')
        self.process = bindings.get('process')
        self.snapshot = snapshot
        self.address = address
        self.slot_base = self.thread.slot_base if self.thread is not None else None
        self.slot_index = self.thread.slot_index if self.thread is not None else None
        self.slot_size = self.thread.slot_size if self.thread is not None else None
        self.slot_end = self.thread.slot_end() if self.thread is not None else None
        self.masks = bindings.get('thread_values', (None, None, None))[1:]
        self.request_bytes = struct.pack('<I', REQUEST_HEADER)
        self.declared_span = DECLARED_SPAN
        self.target = query['value']
        self.expected_reply_before = expected_reply_before
        self.payload = struct.pack('<3I', REPLY_HEADER, RESULT_SUCCESS, self.target)
        self.bindings = bindings
        # Frozen at the read-only request stage; the deferred transaction binds them.
        self.trap_pc = None
        self.trap_raw = None
        self.trap_next_raw = None
        self.architecture = None
        self.frozen_lr = None
        self.frozen_sp = None
        self.committed = False
        self.uc = uc

    def reply_record(self) -> dict:
        return {'address': hex(self.address), 'byte_length': len(self.payload),
                'payload_hex': self.payload.hex(), 'declared_span': self.declared_span,
                'wire_words': [hex(word) for word in struct.unpack('<3I', self.payload)],
                'header': hex(REPLY_HEADER), 'normal_params_words': 2,
                'translate_params_words': 0,
                'service_result': RESULT_SUCCESS,
                'service_result_name': 'ResultSuccess',
                'effective_target': hex(self.target),
                'effective_target_offset': hex(RESULT_OFFSET + 4),
                'reply_bytes_exceed_request_span': len(self.payload) > self.declared_span,
                'source': ('Azahar apt.cpp:1502-1510 MakeBuilder(2,0) with '
                           'Push(ResultSuccess) + PushEnum(GetTargetPlatform())'),
                'written_to_guest_memory': True}


def request_words(snapshot) -> tuple[int] | None:
    """The single actual request word of a complete command-0x101 packet."""
    if (snapshot is None or not snapshot.header.known or type(snapshot.header.value) is not int
            or snapshot.header.value != REQUEST_HEADER
            or snapshot.header.section != 'header' or snapshot.header.index != 0
            or snapshot.header.address != snapshot.command_buffer
            or snapshot.normal_words or snapshot.translate_words):
        return None
    return (snapshot.header.value,)


def _provenance(ts, address, size):
    offset = address - ts.slot_base
    return (bytes(ts.initialized[offset:offset + size]),
            bytes(ts.kernel_written[offset:offset + size]))


def _uc_rw(regions, address, size):
    """Cover the whole range with real RW mappings; executable/mixed is refused."""
    end, cursor = address + size, address
    for lo, hi, perm in sorted(regions):
        if lo <= cursor <= hi:
            if perm != 3:
                return False
            cursor = min(end, hi + 1)
            if cursor == end:
                return True
    return False


def _vma_rw(mm, address, size):
    cursor, end = address, address + size
    while cursor < end:
        vma = mm.resolve(cursor)
        if (not vma['ok'] or vma['is_free_gap'] or vma['perm'] != 3
                or vma['state'] == 0 or vma['end'] <= cursor):
            return False
        cursor = min(end, vma['end'])
    return True


def prepare(kernel, session, snapshot, uc=None) -> dict:
    """Validate shape/provenance/owner/provider; fail closed with no write."""
    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'reply_sent': False, **extra}

    backend = apt_lock_3ds.owned_backend(kernel, session)
    if backend is None:
        return no('foreign_apt_session')
    policy = getattr(backend, 'target_platform_policy', 'none')
    if policy not in POLICIES or policy == 'none':
        return no('apt_target_platform_policy_disabled')
    provider = getattr(backend, 'target_platform_provider', None)
    if not isinstance(provider, TargetPlatformProvider):
        return no('apt_target_platform_provider_missing')
    available = provider.availability()
    if not isinstance(available, dict) or available.get('ok') is not True:
        return no('apt_target_platform_provider_unavailable',
                  provider_name=getattr(provider, 'name', None))
    if backend.application is None or kernel.apt_init != 'application-first':
        # The pinned handler reads NO applet slot (it only pushes the applet
        # manager's effective target), so the application slot's registered/
        # pending state is NOT a precondition here; what IS required is the real
        # application-first APT backend this profile models. The slot contents are
        # then verified unchanged by the transaction boundary.
        return no('unsupported_application_state')
    ts = kernel.thread_state
    if ts is None:
        return no('no_tls_thread_state')
    if snapshot is None:
        return no('apt_target_platform_request_shape_invalid',
                  detail='no IPC request snapshot')
    if snapshot.span_limit < REPLY_BYTES:
        return no('apt_target_platform_request_shape_invalid',
                  detail='the TLS command buffer span is shorter than the 12B reply')
    words = request_words(snapshot)
    if words is None:
        return no('apt_target_platform_request_shape_invalid',
                  header=(hex(snapshot.header.value)
                          if snapshot.header.known and type(snapshot.header.value) is int
                          else None),
                  normal_words=len(snapshot.normal_words),
                  translate_words=len(snapshot.translate_words))
    (header,) = words
    address = snapshot.command_buffer
    if (address != ts.slot_base + COMMAND_BUFFER_OFFSET
            or address + REPLY_BYTES > ts.slot_end()
            or kernel.tls_owner(address, REPLY_BYTES) is not ts):
        return no('apt_target_platform_command_buffer_not_current_tls')
    unknown = [address + i for i in range(DECLARED_SPAN)
               if not ts.initialized[address + i - ts.slot_base]]
    if unknown:
        return no('apt_target_platform_request_not_fully_guest_known',
                  unknown_bytes=[hex(a) for a in unknown],
                  known_rule=('guest TLS initialized mask per byte over the declared '
                              '4-byte request span only; kernel-written reply bytes '
                              'and engine zeros are not guest request input'))
    manager = kernel.thread_manager
    handles = kernel.handles
    mm = kernel.memory_map
    # The command reads only the 12-byte reply range above: no TLS+0x180 static
    # table (that belongs to the 0xE GlanceParameter subset) is required here.
    if (handles is None or manager is None or not kernel.owns_thread(ts)
            or manager.current_id != ts.thread_id
            or manager.status.get(ts.thread_id) != 'Running'):
        return no('invalid_current_thread_tls')
    for tid, thread in manager.threads.items():
        if (not isinstance(thread, kernel_3ds_thread_type())
                or thread.thread_id != tid or thread.slot_size != 0x200
                or type(thread.slot_index) is not int or not 0 <= thread.slot_index < 8
                or thread.slot_base != thread.page_start + thread.slot_index * 0x200
                or not kernel.owns_thread(thread)):
            return no('nonexclusive_tls_slots')
    threads = tuple(manager.threads.values())
    if any(a is not b and a.slot_base < b.slot_end() and b.slot_base < a.slot_end()
           for a in threads for b in threads):
        return no('nonexclusive_tls_slots')
    if mm is None or not mm.finalized:
        return no('missing_guest_vma')
    try:
        query = provider.query()
    except Exception as error:  # noqa: BLE001 - a provider fault is a refusal
        return no('apt_target_platform_provider_failed',
                  error=type(error).__name__)
    if not isinstance(query, dict) or query.get('ok') is not True:
        return no('apt_target_platform_provider_unavailable')
    if query.get('known') is not True or type(query.get('value')) is not int:
        return no('apt_target_platform_unknown',
                  provider_name=getattr(provider, 'name', None),
                  detail=('the selected provider knows no effective TargetPlatform; '
                          'no value is assumed and no Result is fabricated'))
    if query['value'] not in SUPPORTED_TARGETS:
        return no('apt_target_platform_target_not_supported',
                  value=hex(query['value']),
                  supported=[hex(value) for value in SUPPORTED_TARGETS],
                  detail=('only the declared Old3ds effective target (0) is modelled '
                          'this round; New3ds(1) is in the source enum but is not '
                          'implemented here'))
    try:
        engine = uc
        # The generic Uc stub omits the ARM engine's real cpr_read method.
        if (engine is not None
                and engine.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base):
            return no('current_tpidruro_mismatch')
        regions = tuple(engine.mem_regions()) if engine is not None else ()
        if engine is not None and not (_uc_rw(regions, address, REPLY_BYTES)
                                      and _vma_rw(mm, address, REPLY_BYTES)):
            return no('tls_reply_not_rw')
        if engine is not None:
            raw = bytes(engine.mem_read(address, DECLARED_SPAN))
            if raw != struct.pack('<I', header):
                return no('stale_request_snapshot')
            before_bytes = bytes(engine.mem_read(address, REPLY_BYTES))
        else:
            before_bytes = bytes(REPLY_BYTES)
    except Exception:  # noqa: BLE001 - an unreadable scene is a refusal
        return no('current_memory_unreadable')
    bindings = apt_screen_capture_3ds.roots(kernel, session, uc=uc)
    plan = TargetPlatformPlan(kernel, backend, session, snapshot, uc, address,
                              provider, query, bindings, before_bytes)
    return {'ok': True, 'plan': plan, 'header': header, 'query': query,
            'provider_name': getattr(provider, 'name', None), 'reply_sent': False}


def kernel_3ds_thread_type():
    """The live ``ThreadState`` class (late binding: avoids an import cycle)."""
    import kernel_3ds
    return kernel_3ds.ThreadState


def reply_words(plan) -> tuple:
    return struct.unpack('<3I', plan.payload)


__all__ = [
    'COMMAND_ID', 'DECLARED_PROVENANCE', 'DECLARED_SPAN', 'KIND',
    'NO_HARDWARE_PROVENANCE', 'POLICIES', 'REPLY_BYTES', 'REPLY_HEADER',
    'REQUEST_HEADER', 'RESULT_OFFSET', 'RESULT_SUCCESS', 'SOURCES',
    'SUPPORTED_TARGETS', 'TARGET_NEW3DS', 'TARGET_OFFSET', 'TARGET_OLD3DS',
    'DeclaredOld3dsEffectiveTargetProvider', 'FailClosedTargetPlatformProvider',
    'TargetPlatformPlan', 'TargetPlatformProvider', 'make_reply_header',
    'prepare', 'provider_for_policy', 'reply_words', 'request_words',
]



def _check_srv_ipc_headers() -> None:
    """Cross-check the literals against the accepted Header union builder."""
    if (srv_ipc.make_ipc_header(COMMAND_ID, 0, 0) != REQUEST_HEADER
            or srv_ipc.make_ipc_header(COMMAND_ID, 2, 0) != REPLY_HEADER):
        raise ValueError('APT GetTargetPlatform headers disagree with srv_ipc')


_check_srv_ipc_headers()
