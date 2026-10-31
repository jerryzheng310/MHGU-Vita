"""ACL-enabled GetServiceHandle success subset and explicit MOVE ownership.

No section0 PID shortcut, wildcard, SM numeric sender handle, APT commands or
firmware/app-state initialization. Sources F_services.c:15-54,170-195;
L_srv.c:63-77; apt_a.cpp:10-14 and apt.h:31-32 (max2).

The service-handles profiles are an explicit, monotonically growing SUPERSET
chain and nothing else is enabled by any of them:

* ``apt-a``                              -> APT:A (2 sessions) only;
* ``apt-a-and-ndm-u``                    -> APT:A + typed ``ndm:u`` (6 sessions);
* ``apt-a-and-ndm-u-and-fs-user``        -> the same two endpoints PLUS the typed
  ``fs:USER`` endpoint (30 sessions, :mod:`fs_service_3ds`).

``none``, ``apt-a`` and ``apt-a-and-ndm-u`` keep byte-identical behaviour; the
new profile never removes an endpoint, never changes an old endpoint's session
limit and never adds a grant-all permission.  ``ndm_enabled``/``fs_user_enabled``
are the CENTRAL predicates every old ``== NDM_PROFILE`` guard must use so a
superset is admitted without a repo-wide string replacement.
"""
from __future__ import annotations

from typing import TYPE_CHECKING

import fs_service_3ds
import ndm_service_3ds
import srv_ipc

if TYPE_CHECKING:
    from kernel_3ds import ClientSession, NamedPort

FS_USER_PROFILE = 'apt-a-and-ndm-u-and-fs-user'
POLICIES = ('none', 'apt-a', 'apt-a-and-ndm-u', FS_USER_PROFILE)
#: Profiles that register the APT:A endpoint; every superset keeps it byte-identical.
APT_PROFILES = ('apt-a', 'apt-a-and-ndm-u', FS_USER_PROFILE)
#: Profiles that carry the typed ``ndm:u`` endpoint (the original one and any
#: superset).  ``NDM_PROFILE`` stays the exact old name; guards must use
#: :func:`ndm_enabled`, never ``== NDM_PROFILE``.
NDM_PROFILES = ('apt-a-and-ndm-u', FS_USER_PROFILE)
NDM_PROFILE = 'apt-a-and-ndm-u'
APT_NAME = b'APT:A\0\0\0'
NDM_NAME = ndm_service_3ds.STORED_NAME
FS_USER_NAME = fs_service_3ds.STORED_NAME


def apt_enabled(policy: str) -> bool:
    """True for every explicit profile that registers the APT:A endpoint."""
    return policy in APT_PROFILES


def ndm_enabled(policy: str) -> bool:
    """True for every profile that registers the typed ``ndm:u`` endpoint."""
    return policy in NDM_PROFILES


def fs_user_enabled(policy: str) -> bool:
    """True only for the profile that adds the typed ``fs:USER`` endpoint."""
    return policy == FS_USER_PROFILE
#: Per-service registration metadata for the entry record.  'registry_name' is
#: the key of ``Kernel3DS.service_registry``; the APT row is the accepted text.
APT_DESCRIPTOR = {
    'service_name': 'APT:A', 'stored_name': APT_NAME,
    'registration_phase': 'kernel startup before guest CPU; explicit host environment policy',
    'registration_kind': 'SM service, not svcConnectToPort named port',
    'source': 'AZ_apt_a.cpp:10-14 APT:A; AZ_apt.h:31-32 MaxAPTSessions=2',
    'limits': ('no original PM/SM/APT CPU; only explicit backend subset, no general '
               'Applet/font/init/notification or other services'),
}
NDM_DESCRIPTOR = {
    'service_name': ndm_service_3ds.SERVICE_NAME, 'stored_name': ndm_service_3ds.STORED_NAME,
    'registration_phase': ('kernel startup before guest CPU; explicit host/source policy '
                           '--service-handles apt-a-and-ndm-u'),
    'registration_kind': ('SM service registry entry, NOT a public svcConnectToPort named '
                          'port; installed once in ndm_u.cpp:253-256 style'),
    'source': ('azahar ndm_u.cpp:222 ServiceFramework("ndm:u", 6); service.cpp:135-139 '
               'InstallAsService; libctru ndm.c:16-26 srvGetServiceHandle only'),
    'limits': ('lifecycle only: no NDM business command, no daemon state, no APT/other '
               'service, no hardware availability claim'),
}
FS_USER_DESCRIPTOR = {
    'service_name': fs_service_3ds.SERVICE_NAME,
    'stored_name': fs_service_3ds.STORED_NAME,
    'server_owner_role': 'registered fs:USER host backend',
    'registration_phase': ('kernel startup before guest CPU; explicit host/source policy '
                           '--service-handles apt-a-and-ndm-u-and-fs-user'),
    'registration_kind': ('SM service registry entry, NOT a public svcConnectToPort named '
                          'port; installed once in azahar fs_user.cpp:1799-1800 style'),
    'source': ('azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
               'src/core/hle/service/fs/fs_user.cpp:1799-1800 '
               'ServiceFramework("fs:USER", 30); service.cpp:135-139 InstallAsService'),
    'limits': ('lifecycle only (max 30 real sessions): no FS business command, no '
               'Initialize, no archive/RomFS mount, no file I/O, no host path'),
}
REQUEST_HEADER = 0x50100
REPLY_HEADER = 0x50042
MOVE_DESCRIPTOR = 0x10


def names_equal(stored: bytes, request: bytes, length: int) -> bool:
    """Termination is stored[length], NOT request[length]; no wildcard."""
    return (len(stored) == len(request) == 8 and 1 <= length <= 8
            and stored[:length] == request[:length] and (length == 8 or stored[length] == 0))


def parse_request(snapshot: srv_ipc.RequestSnapshot | None):
    def no(reason, source_reason):
        return {'ok': False, 'reason': reason, 'source_reason': source_reason,
                'reply_sent': False, 'no_error_reply_fabricated': True}
    if (snapshot is None or not snapshot.header.known or snapshot.header.value != REQUEST_HEADER
            or snapshot.header.address != snapshot.command_buffer or snapshot.header.section != 'header'
            or snapshot.header.index != 0 or snapshot.span_limit < 20
            or len(snapshot.normal_words) != 4 or snapshot.translate_words):
        return no('invalid_get_service_request', 'exact50100, four normal/no translate, span20 required')
    words = snapshot.normal_words
    values = []
    for i, word in enumerate(words):
        value = word.value
        if (not word.known or type(value) is not int or not 0 <= value <= 0xFFFFFFFF
                or word.section != 'normal' or word.index != i
                or word.address != snapshot.command_buffer + 4 + i * 4):
            return no('unknown_get_service_parameters', 'all20 request bytes must be guest-known; no stale-register inputs')
        assert value is not None
        values.append(value)
    raw = b''.join(value.to_bytes(4, 'little') for value in values[:2])
    length, flags = values[2], values[3]
    if not 1 <= length <= 8:
        return no('invalid_service_name_length', 'F_services.c:15-18 ResultD9006405 (diagnostic only)')
    if b'\0' in raw[:length]:
        return no('embedded_nul_in_service_name', 'F_services.c:19-20 ResultD9006407 (diagnostic only)')
    return {'ok': True, 'raw_name_hex': raw.hex(), 'name_length': length, 'flags': flags,
            'name_hex': raw[:length].hex(), 'name_display': raw[:length].decode('ascii', errors='backslashreplace'),
            'ignored_tail_hex': raw[length:].hex(), 'tail_semantics': 'bytes after declared length ignored; origin unknown',
            'matching_rule': 'first n exact bytes and stored[n]==0 unless n8; request[n] need not NUL'}


class ServiceClientPort:
    def __init__(self, transport: NamedPort):
        self.transport = transport

    def as_record(self):
        return {'type': 'ServiceClientPort', 'service': self.transport.name,
                'owner_role': 'SM service registrar/sender', 'numeric_sender_pid': None,
                'guest_named_port': False}


class ServiceServerPort:
    def __init__(self, transport: NamedPort, owner_role: str | None = None):
        self.transport = transport
        self.backend = transport.server_backend
        self.owner_role = owner_role
        assert self.backend is not None

    def as_record(self):
        # The descriptor may name its own owner role; without one the accepted
        # APT:A wording is kept byte-identical (old profiles are unchanged).
        return {'type': 'ServiceServerPort', 'service': self.transport.name,
                'owner_role': self.owner_role or 'registered APT:A host backend',
                'backend_type': self.backend.type if self.backend is not None else None,
                'max_sessions': self.transport.max_sessions}


class OutgoingMove:
    def __init__(self, client: ClientSession):
        self.client: ClientSession | None = client
        self.session_id = client.session_id
        self.consumed = False
        self.app_handle: int | None = None

    def consume(self, app_handle: int):
        if self.consumed or self.client is None or self.client.closed or self.client.handle != app_handle:
            raise ValueError('MOVE source unavailable/already consumed; no duplicate ownership')
        self.client = None
        self.consumed = True
        self.app_handle = app_handle

    def as_record(self):
        return {'type': 'OutgoingMove', 'descriptor': MOVE_DESCRIPTOR, 'mode': 'move, not shared',
                'client_session_id': self.session_id, 'source_consumed_exactly_once': self.consumed,
                'sender_retains_client_reference': self.client is not None,
                'numeric_sender_pid': None, 'numeric_sender_guest_handle': None,
                'app_handle': self.app_handle, 'app_guest_handle_references': int(self.consumed),
                'snapshot_role': 'ownership at transfer commit; live close state is in service transport'}


class ServiceEntry:
    def __init__(self, transport: NamedPort, descriptor: dict | None = None):
        self.descriptor = dict(APT_DESCRIPTOR if descriptor is None else descriptor)
        self.stored_name: bytes = self.descriptor['stored_name']
        self.transport = transport  # same typed session-pair plumbing, NOT public named_ports
        self.client_port = ServiceClientPort(transport)
        self.server_port = ServiceServerPort(
            transport, self.descriptor.get('server_owner_role'))
        self.moves: list[dict] = []
        self.closed_clients: list[dict] = []

    def close_client(self, client: ClientSession):
        client.close()
        self.transport.sessions = [pair for pair in self.transport.sessions if pair[0] is not client]
        self.closed_clients.append({'client_session_id': client.session_id,
                                    'server_session_id': client.server_session.session_id,
                                    'both_closed': client.closed and client.server_session.closed})
        self.closed_clients = self.closed_clients[-16:]

    def as_record(self):
        return {'service_name': self.descriptor['service_name'],
                'stored_name_hex': self.stored_name.hex(),
                'registration_phase': self.descriptor['registration_phase'],
                'registration_kind': self.descriptor['registration_kind'],
                'source': self.descriptor['source'],
                'client_port': self.client_port.as_record(), 'server_port': self.server_port.as_record(),
                'transport': self.transport.as_record(), 'moves': self.moves,
                'live_app_client_references': self.transport.open_sessions,
                'closed_client_history': self.closed_clients,
                'limits': self.descriptor['limits']}


class GetServicePlan:
    def __init__(self, entry: ServiceEntry, request: dict, address: int, pid: int, acl_slot: int,
                 snapshot: srv_ipc.RequestSnapshot):
        self.entry, self.request, self.address = entry, request, address
        self.snapshot = snapshot
        self.pid, self.acl_slot = pid, acl_slot
        self.committed = False


def prepare(kernel, session, snapshot: srv_ipc.RequestSnapshot | None):
    request = parse_request(snapshot)
    if not request['ok']:
        return request
    assert snapshot is not None
    def no(reason, source_reason):
        return {'ok': False, 'reason': reason, 'source_reason': source_reason, 'request': request,
                'reply_sent': False, 'no_error_reply_fabricated': True}
    if kernel.service_handles not in APT_PROFILES or kernel.process_identity is None or kernel.handles is None:
        return no('service_handles_profile_disabled', 'no new service granted')
    pid = kernel.process_identity.pid
    service = kernel.srv_service()
    if (session.closed or session.server_session.closed or session.port is not kernel.named_ports.get('srv:')
            or session.server_session.port is not session.port or session.server_session.client_session is not session
            or session.owner_pid != pid or session.server_session.owner_pid != pid
            or kernel.handles.lookup(session.handle) is not session or session.server_session.bound_pid != pid):
        return no('service_session_not_current_registered_client', 'must be typed current-owned srv session bound by RegisterClient')
    registry = service.notification_registry if service is not None else None
    record = registry.records.get(pid) if registry is not None else None
    if record is None:
        return no('unregistered_service_process', 'ordinary PID has no section0 privilege shortcut')
    raw = bytes.fromhex(request['raw_name_hex'])
    slots = bytes.fromhex(record.acl['registered_raw_hex'])
    slot = next((i // 8 for i in range(0, len(slots), 8) if names_equal(slots[i:i + 8], raw, request['name_length'])), None)
    if slot is None:
        return no('service_acl_denied', 'F_services.c:179-180 D8E06406 before lookup (no reply)')
    if request['flags'] != 0:
        return no('unsupported_get_service_flags', 'only blocking flags0 success subset; no nonblocking/replay implementation')
    matches = [e for e in kernel.service_registry.values()
               if names_equal(e.stored_name, raw, request['name_length'])]
    if not matches:
        return no('unsupported_service_backend', 'ACL authorized but backend not modeled; no claim about real firmware service availability')
    if len(matches) > 1:
        return no('ambiguous_service_registration',
                  'more than one registry entry matches this name; no alias may be resolved')
    entry = matches[0]
    if entry.transport.name != entry.descriptor['service_name']:
        return no('service_backend_name_mismatch',
                  'registry key, port name and descriptor disagree; refusing a forged alias')
    backend = entry.transport.server_backend
    if backend is None or getattr(backend, 'service_name', None) != entry.transport.name:
        return no('service_backend_name_mismatch',
                  'the served object does not carry this service name; no session created')
    if entry.transport.active_sessions >= entry.transport.max_sessions:
        return no('service_capacity_would_block', 'F_services.c:189-192 flags0 WOULDBLOCK/replay reference; not implemented, no reply')
    if (kernel.handles.open_count >= kernel.handles.capacity or not 0 < kernel.handles._next_handle <= 0xFFFFFFFF
            or kernel.handles._next_handle in (0xFFFF8000, 0xFFFF8001)):
        return no('service_handle_namespace_full', 'no pair, reference or reply created')
    ts = kernel.thread_state
    if ts is None or snapshot.command_buffer != ts.slot_base + 0x80 or snapshot.command_buffer + 16 > ts.slot_end():
        return no('invalid_service_reply_slot', 'must use current allocated TLS slot, 16B reply')
    return {'ok': True, 'plan': GetServicePlan(entry, request, snapshot.command_buffer, pid, slot, snapshot),
            'authorization': {'pid': pid, 'acl_slot': slot, 'acl_offset': 0x250 + 8 * slot,
                              'acl_raw_hex': slots[slot * 8:slot * 8 + 8].hex(),
                              'process_record_reused': True, 'section0_shortcut': False}}
