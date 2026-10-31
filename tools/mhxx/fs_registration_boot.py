"""Deferred stopped-engine transaction: ``fs:USER`` InitializeWithSdkVersion (0x861).

This module implements ONE narrow command of the typed ``fs:USER`` service:
azahar ``fs_user.cpp:1092-1104`` ``InitializeWithSdkVersion`` (pinned commit
``01623d2fb707317410225c0eced82e3e0c84edc1``), and nothing else.  It is the
client-registration counterpart of :mod:`fs_service_boot` (which owns the SM
GetServiceHandle/close lifecycle):

1. ``request`` runs INSIDE the real SVC 0x32 hook and is READ-ONLY.  It
   re-validates the exact 16-byte request, re-derives the typed plan from the
   live kernel graph, proves the live trap / TLS command buffer / guest-written
   mask / owned client session, freezes the strong roots and stops the engine.
   No resolver call, no program id write, no reply byte happens here.
2. ``apply_transition`` runs OUTSIDE ``emu_start``: it re-checks the frozen
   roots, resolves the trusted caller PID / program id from the LIVE kernel
   ProcessIdentity/ProcessState (never from the guest payload), computes an
   INDEPENDENT expected post boundary, performs the ONE persisted change
   (``FsUserSessionRef.program_id`` ``None -> u64``), writes and reads back the
   8-byte reply ``[0x08610040, 0]``, marks the kernel-written TLS bytes, sets
   ``R0 = 0`` / ``PC = svc + 4`` and charges each completion counter exactly
   once.  Nothing else changes: the SDK-version word is recorded and NOT
   persisted, ``initialized``/``archives``/``romfs_mounted``/``sdk_version``/
   ``file_io`` stay ``None``, the server session stays unbound (0xFFFFFFFF) and
   no archive/RomFS/file handle is created.
3. Any failure after the pre boundary is rolled back exactly once and the
   verdict is ``transaction_committed=False`` only when the restore is CONFIRMED
   by fresh reads, otherwise ``None``.  These categories are TOOL ERRORS
   (``main()`` exit 2), never an accepted platform stop and never a fabricated
   Success Result.

NOT implemented (deliberately): the native observer/witness of the real
firmware caller at pc 0x12D898, the original-image code path, command 0x801,
any other SDK version/descriptor, extra words, archives/RomFS/file I/O, and the
``sdk_version`` model field (the pinned handler only logs it).
"""
from __future__ import annotations

import contextlib
import copy
import math

import apt_mutex_reacquire_record as record_bound
import exclusive_boot
import fs_service_3ds
import kernel_3ds
import ndm_service_boot
import thread_boot
from unicorn import arm_const as arm
from unicorn.unicorn import UcContext, UcError
from weakref import WeakKeyDictionary

KIND = 'fs_user_initialize_with_sdk_version'
SVC32_RAW = bytes.fromhex('320000ef')
RECORD_CAPACITY = 8
MAX_RECORD_BYTES = record_bound.MAX_RECORD_BYTES
OBSERVER_HEADROOM_BYTES = record_bound.OBSERVER_HEADROOM_BYTES
record_bytes = record_bound.record_bytes
bounded_error = record_bound.bounded_error
canonical_sha256 = record_bound.canonical_sha256
COMMAND_ID = fs_service_3ds.INITIALIZE_WITH_SDK_VERSION
REQUEST_BYTES = fs_service_3ds.INIT_SDK_DECLARED_SPAN
REPLY_BYTES = fs_service_3ds.INIT_SDK_REPLY_BYTES
BINDING_CAPACITY = 8

#: The REAL caller wrapper at pc 0x12D878..0x12D8A8 of the immutable,
#: decompressed code image (read-only decode of
#: ``references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin``,
#: VMA = file offset + 0x100000):
#:   push {r4,lr} ; mrc p15,0,r4,c13,c0,3 ; ldr r2,[pc,#0x24] (=0x08610042) ;
#:   str r2,[r4,#0x80]! ; str r1,[r4,#4] ; mov r1,#0x20 ; str r1,[r4,#8] ;
#:   ldr r0,[r0] ; svc #0x32 ; and r1,r0,#0x80000000 ; cmp r1,#0 ;
#:   ldrge r0,[r4,#4] ; pop {r4,pc}
#: The literal at 0x12D8AC is ``0x08610042`` (the same whole header this model
#: accepts).  A synthetic guest is allowed to execute a COPY of these pinned
#: opcodes; the witness compares the executing words at the relocated PCs, so no
#: APT/NDM wrapper is ever substituted.
WRAPPER_ADDRESS = 0x12D878
WRAPPER_WORDS = (0xE92D4010, 0xEE1D4F70, 0xE59F2024, 0xE5A42080, 0xE5841004,
                 0xE3A01020, 0xE5841008, 0xE5900000, 0xEF000032, 0xE2001102,
                 0xE3510000, 0xA5940004, 0xE8BD8010)
WRAPPER_LITERAL = 0x08610042
WRAPPER_SVC_OFFSET = 8                       # 0x12D898 - 0x12D878
WRAPPER_RAW = b''.join(word.to_bytes(4, 'little') for word in WRAPPER_WORDS)
AND_RAW = WRAPPER_RAW[9 * 4:10 * 4]
CMP_RAW = WRAPPER_RAW[10 * 4:11 * 4]
LDRGE_RAW = WRAPPER_RAW[11 * 4:12 * 4]
POP_RAW = WRAPPER_RAW[12 * 4:13 * 4]
WRAPPER_SOURCE = ('references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin '
                  'pc 0x12D878-0x12D8AC (read-only decode; and/cmp/ldrge, NOT '
                  'APT/NDM ands/bmi templates)')


class NativeWrapperSpec:
    """ONE allowlisted pinned source wrapper: opcodes + pc-relative literal.

    The runner NEVER accepts a guest/plugin-chosen opcode block: a deferred
    operation names its kind, and the registry below maps that kind to the exact
    words/offset read from the immutable decompressed code image.  The
    ``and/cmp/ldrge/pop`` tail is at ``tail_index`` of ``words`` (so the SVC is
    at ``tail_index - 1``), which is the ONLY difference between the two pinned
    wrappers this model knows.
    """

    __slots__ = ('kind', 'words', 'raw', 'literal', 'tail_index', 'source',
                 'watch_role', 'stop_reason', 'commit_note', 'records_attr',
                 'tls_offset')

    def __init__(self, *, kind, words, literal, tail_index, source, watch_role,
                 stop_reason, commit_note, records_attr, tls_offset=0x84):
        self.kind = kind
        self.words = tuple(int(word) & 0xFFFFFFFF for word in words)
        self.raw = b''.join(word.to_bytes(4, 'little') for word in self.words)
        self.literal = int(literal) & 0xFFFFFFFF
        self.tail_index = int(tail_index)
        self.source = source
        self.watch_role = watch_role
        self.stop_reason = stop_reason
        self.commit_note = commit_note
        #: The runner's bounded record family this operation publishes into.  The
        #: witness only counts a binding as live while its OWN family still holds
        #: the record, so a 0x862 record can never close a 0x861 binding (or the
        #: reverse) - the two families are independent histories on one runner.
        self.records_attr = records_attr
        self.tls_offset = tls_offset

    @property
    def svc_offset(self) -> int:
        """Words from the wrapper start to the SVC (trap) instruction."""
        return self.tail_index - 1

    @property
    def ops(self) -> dict:
        tail = self.words[self.tail_index:self.tail_index + 4]
        return {'and': tail[0].to_bytes(4, 'little'),
                'cmp': tail[1].to_bytes(4, 'little'),
                'ldrge': tail[2].to_bytes(4, 'little'),
                'pop': tail[3].to_bytes(4, 'little'),
                'and_raw': tail[0], 'cmp_raw': tail[1],
                'ldrge_raw': tail[2], 'pop_raw': tail[3]}

    def as_record(self) -> dict:
        return {'kind': self.kind, 'frozen_wrapper_words': [hex(word) for word in self.words],
                'frozen_literal': hex(self.literal), 'svc_offset_words': self.svc_offset,
                'source': self.source}


#: The accepted 0x861 SDK caller wrapper at pc 0x12D878..0x12D8AC (13 words +
#: the ``0x08610042`` literal).  UNCHANGED from the accepted capture.
SDK_WRAPPER_SPEC = NativeWrapperSpec(
    kind='fs_user_initialize_with_sdk_version', words=WRAPPER_WORDS,
    literal=WRAPPER_LITERAL, tail_index=9, source=WRAPPER_SOURCE,
    watch_role='fs_user_registration_result_word',
    records_attr='fs_user_registration_records',
    stop_reason='fs_user_registration_postcommit_observation_failed',
    commit_note=('the ONE per-session program_id write and the 8B reply are '
                 'committed; the native witness could not be started, so the run '
                 'stops instead of claiming it'))

#: The pinned fs:USER ``SetPriority`` wrapper at pc 0x12C5F0..0x12C61F (11 words
#: + the ``0x08620040`` literal at 0x12C61C): push {r4,lr} ; mrc ; ldr r2,[pc,
#: #0x1c] ; str r2,[r4,#0x80]! ; str r1,[r4,#4] ; ldr r0,[r0] ; svc #0x32 ; and
#: r1,r0,#0x80000000 ; cmp r1,#0 ; ldrge r0,[r4,#4] ; pop {r4,pc}.
PRIORITY_WRAPPER_SPEC = NativeWrapperSpec(
    kind='fs_user_set_priority',
    words=(0xE92D4010, 0xEE1D4F70, 0xE59F201C, 0xE5A42080, 0xE5841004,
           0xE5900000, 0xEF000032, 0xE2001102, 0xE3510000, 0xA5940004,
           0xE8BD8010),
    literal=0x08620040, tail_index=7, watch_role='fs_user_priority_result_word',
    records_attr='fs_user_priority_records',
    source=('references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin '
            'pc 0x12C5F0-0x12C61F (read-only decode; the SetPriority wrapper, NOT '
            'the 0x861 SDK wrapper at 0x12D878 and NOT an APT/NDM template)'),
    stop_reason='fs_user_priority_postcommit_observation_failed',
    commit_note=('the ONE shared FS-service priority write (unknown -> 0) and the '
                 '8B reply are committed; the native witness could not be started, '
                 'so the run stops instead of claiming it'))

#: The allowlist: the ONLY opcode blocks a deferred operation may name.
NATIVE_SPECS = {spec.kind: spec for spec in (SDK_WRAPPER_SPEC, PRIORITY_WRAPPER_SPEC)}


def native_spec(kind):
    """The allowlisted pinned wrapper of one operation kind (None if unknown)."""
    return NATIVE_SPECS.get(kind)


def _pinned_wrapper_bytes(uc, trap_pc, spec=None) -> dict:
    """The worker region of the synthetic caller must be the pinned wrapper."""
    spec = spec if spec is not None else SDK_WRAPPER_SPEC
    start = trap_pc - spec.svc_offset * 4
    raw = bytes(uc.mem_read(start, len(spec.raw)))
    literal = int.from_bytes(bytes(uc.mem_read(start + len(spec.raw), 4)), 'little')
    return {'start': hex(start), 'raw_hex': raw.hex(), 'literal': hex(literal),
            'matches_pinned_wrapper': (raw == spec.raw and literal == spec.literal),
            'svc_offset_words': spec.svc_offset, 'source': spec.source}


def _sha(data) -> str:
    return canonical_sha256(bytes(data).hex())


def _cpu(uc) -> dict:
    record = thread_boot.snapshot(uc)
    record['spsr'] = uc.reg_read(arm.UC_ARM_REG_SPSR)
    return record


def _ref_of(backend, server_session):
    refs = getattr(backend, 'handoff_refs', None) or {}
    return refs.get(getattr(server_session, 'session_id', None))


#: Every general-purpose register of the ``thread_boot.snapshot`` CPU record, so a
#: real restore can put back ALL of them instead of R0/PC/SPSR only.
GPR_REGISTERS = tuple((f'r{index}', getattr(arm, f'UC_ARM_REG_R{index}'))
                      for index in range(13)) + (
    ('sp', arm.UC_ARM_REG_SP), ('lr', arm.UC_ARM_REG_LR), ('pc', arm.UC_ARM_REG_PC))
D_REGISTERS = tuple((f'd{index}', getattr(arm, f'UC_ARM_REG_D{index}'))
                    for index in range(16))
#: The observable per-session ref fields restored/frozen for EVERY typed ref.
REF_FIELDS = ('program_id', 'initialized', 'archives', 'sdk_version', 'bound_pid')
#: The EXACT reason this transaction passes to ``exclusive_boot.context_loaded``
#: when it conservatively revokes the exclusive-monitor trust, so the expected
#: recovery monitor is an independent constant, never a copy of the actual read.
MONITOR_REVOKE_REASON = ('fs:USER registration recovery attempted; backend exclusive '
                         'clear unverified - monitor trust revoked conservatively')
#: Live containers of the graph the transaction is allowed to touch.  Each one is
#: restored by IDENTITY first and then by CONTENT, so a replaced container and a
#: mutated member are both real, verified failures.
CONTAINER_ATTRIBUTES = (
    ('handles', 'objects'), ('backend', 'server_sessions'), ('backend', 'handoff_refs'),
    ('backend', 'handed_server_sessions'), ('backend', 'connected_clients'),
    ('manager', 'threads'), ('manager', 'waits'), ('manager', 'backing_waiters'),
    ('manager', 'contexts'), ('manager', 'status'), ('manager', 'priorities'),
    ('manager', 'nominal_priorities'), ('manager', 'creation_context_archives'),
    ('manager', 'creation_context_archives_by_child'), ('manager', 'entries_observed'),
    ('manager', 'mrc_sample_counts'), ('manager', 'mrc_suppressed'),
    ('manager', 'tls_write_observations'), ('kernel', 'service_registry'),
    ('kernel', 'named_ports'), ('transport', 'sessions'),
    ('entry', 'moves'), ('entry', 'closed_clients'),
)


def _live_pair(kernel, plan) -> tuple:
    """The REAL pair/ref by HANDLE LOOKUP (never the plan's own objects)."""
    handles = kernel.handles
    session = plan.get('session')
    handle = getattr(session, 'handle', plan.get('session_handle'))
    live = (handles.lookup(handle)
            if handles is not None and type(handle) is int else None)
    if live is None:
        raise RuntimeError('the frozen fs:USER client handle does not resolve')
    peer = getattr(live, 'server_session', None)
    if peer is None:
        raise RuntimeError('the live fs:USER client session has no server peer')
    entry = kernel.service_registry.get(fs_service_3ds.SERVICE_NAME)
    backend = getattr(getattr(entry, 'transport', None), 'server_backend', None)
    return live, peer, entry, backend, (_ref_of(backend, peer)
                                        if backend is not None else None)


def _pending_projection(pending) -> tuple | None:
    """JSON-safe projection of the opaque exclusive-pending record."""
    if not isinstance(pending, dict):
        return None
    return tuple(sorted((str(key), str(value)) for key, value in pending.items()))


def _monitor_values(manager) -> dict:
    """The REAL exclusive-monitor state of the live thread manager, as data.

    This is part of the boundary and of the strong roots for the SUCCESS and the
    read-only paths: a provider that flips ``trusted`` (especially False -> True),
    ``exclusive_pending`` or ``exclusive_generation`` is a real delta there.  Only
    a RECOVERY is allowed the documented conservative delta (one known revocation),
    which is compared against an independently built expected monitor.
    """
    exclusive = getattr(manager, 'exclusive', None) if manager is not None else None
    if not isinstance(exclusive, dict):
        return {'generation': None, 'trusted': None, 'pending': None,
                'thread_id': None, 'reason': None,
                'backend_monitor_clear_verified': None, 'container_id': None}
    return {'generation': getattr(manager, 'exclusive_generation', None),
            'trusted': exclusive.get('trusted'),
            'pending': _pending_projection(getattr(manager, 'exclusive_pending', None)),
            'thread_id': exclusive.get('thread_id'),
            'reason': exclusive.get('reason'),
            'backend_monitor_clear_verified': exclusive.get(
                'backend_monitor_clear_verified'),
            'container_id': id(exclusive)}


def _expected_recovery_monitor(pre_monitor: dict, thread_id, container_id) -> dict:
    """The monitor a KNOWN single revocation must produce from the pre monitor.

    Derived from the pre values + the pinned ``exclusive_boot.context_loaded``
    semantics (generation + 1, trusted False, pending None, the primary thread id,
    backend clear False, our own controlled reason).  The container IDENTITY is an
    explicit conservative delta: the API legally rebinds ``manager.exclusive`` to a
    NEW dict, so its id is taken from the live object right after the call - never
    a value from that dict.
    """
    return {'generation': (pre_monitor or {}).get('generation', 0) + 1,
            'trusted': False, 'pending': None, 'thread_id': thread_id,
            'reason': MONITOR_REVOKE_REASON,
            'backend_monitor_clear_verified': False,
            'container_id': container_id}


def _tls_slots(uc, primary) -> dict:
    """The RAW bytes of every TLS slot of the live page (all 8 slot regions)."""
    page = primary.slot_base - primary.slot_index * primary.slot_size
    slots = {}
    for index in range(kernel_3ds.TLS_PAGE_SIZE // primary.slot_size):
        base = page + index * primary.slot_size
        try:
            slots[str(base)] = bytes(uc.mem_read(base, primary.slot_size)).hex()
        except Exception:  # noqa: BLE001 - an unmapped slot is recorded as unknown
            slots[str(base)] = None
    return slots


def _roots(kernel, runner, uc, plan) -> dict:
    """Freeze every strong root from the LIVE graph (lookup by identity)."""
    session, peer, entry, backend, ref = _live_pair(kernel, plan)
    manager = kernel.thread_manager
    primary = kernel.thread_state
    handles = kernel.handles
    if backend is None or manager is None or primary is None or handles is None:
        raise RuntimeError('the live kernel graph is missing a strong root')
    registration = getattr(backend, 'registration_backend', None)
    transport = getattr(entry, 'transport', None)
    state = kernel.process_state
    identity = kernel.process_identity
    peers = ndm_service_boot._peer_objects(manager)
    fs_objects, fs_values = ndm_service_boot._fs_private_roots(backend)
    objects = {
        'kernel': kernel, 'runner': runner, 'uc': uc, 'manager': manager,
        'primary': primary, 'manager_primary': getattr(manager, 'primary', None),
        'handles': handles, 'objects_map': getattr(handles, 'objects', None),
        'identity': identity, 'state': state,
        'entry': entry, 'transport': transport, 'backend': backend,
        'srv_service': kernel.srv_service(),
        'registry': kernel.service_registry,
        'sessions_map': getattr(backend, 'server_sessions', None),
        'sessions_list': getattr(transport, 'sessions', None),
        'moves_list': getattr(entry, 'moves', None),
        'closed_list': getattr(entry, 'closed_clients', None),
        'kernel_writes': getattr(primary, 'kernel_writes', None),
        'srv_port': kernel.named_ports.get('srv:'),
        'exclusive_container': getattr(manager, 'exclusive', None),
        'contexts': getattr(manager, 'contexts', None),
        'backing_waiters': getattr(manager, 'backing_waiters', None),
        'waits_map': getattr(manager, 'waits', None),
        'threads_map': getattr(manager, 'threads', None),
        'registration': registration,
        'resolver': getattr(registration, 'resolver', None),
        'priority_controller': getattr(backend, 'priority_controller', None),
        'ref': ref, 'session': session, 'server_session': peer,
        'client': getattr(peer, 'client_session', None),
        'peers': peers,
    }
    objects.update(fs_objects)
    values = {
        'profile': kernel.service_handles,
        'program_id': None if state is None else state.program_id,
        'pid': None if identity is None else identity.pid,
        'primary_is_thread_state': primary is kernel.thread_state,
        'primary_in_manager': (manager is not None and manager.owns(primary)
                               if hasattr(manager, 'owns') else None),
        'manager_primary_is_primary': getattr(manager, 'primary', None) is primary,
        'current_running': getattr(manager, 'current_id', None),
        'primary_status': (getattr(manager, 'status', {}) or {}).get(
            getattr(primary, 'thread_id', None)),
        'geometry': (getattr(primary, 'slot_base', None),
                     getattr(primary, 'slot_size', None),
                     getattr(primary, 'slot_index', None)),
        'tls_base_programmed': (primary is not None
                                and uc.cpr_read(15, 0, 13, 0, 3, 0, False)
                                == primary.slot_base),
        'named_ports_keys': tuple(sorted(kernel.named_ports)),
        'registry_entry_is_live_entry': (
            kernel.service_registry.get(fs_service_3ds.SERVICE_NAME) is entry),
        'address': plan['address'],
        'session_handle': getattr(session, 'handle', None),
        'session_is_the_live_handle_object': session is plan.get('session'),
        'server_session_is_the_live_peer': peer is plan.get('server_session'),
        'ref_is_the_typed_ref_of_the_live_pair': (ref is not None
                                                  and ref is plan.get('ref')),
        'request_sha': _sha(plan['request_bytes']),
        'masks_sha': (None if primary is None else
                      _sha(bytes(primary.initialized)
                           + b'|' + bytes(primary.kernel_written))),
        'priority': getattr(backend, 'fs_user_priority', None),
        'priority_writes': getattr(backend, 'priority_writes', None),
        'program_id_before': None if ref is None else ref.program_id,
        'session_bound_pid': getattr(peer, 'bound_pid', None),
        'session_pid_bindings': getattr(peer, 'pid_bindings', None),
        'initialized': (None if ref is None else ref.initialized),
        'archives': (None if ref is None else ref.archives),
        'sdk_version': (None if ref is None else ref.sdk_version),
        'trap': (plan['trap_pc'], plan['trap_mode'], plan['trap_size'],
                 bytes(plan['trap_raw']).hex()),
        'next_raw_sha': _sha(plan['next_raw']),
        'srv_handle': getattr(session, 'handle', None),
        'current': (None if manager is None else
                    (manager.current_id, manager.status.get(manager.current_id))),
        'peer_projection': ndm_service_boot._peer_projection(peers),
        'exclusive': _monitor_values(manager),
    }
    values.update(fs_values)
    return {'objects': objects, 'values': values}


def _mismatches(frozen, live, ignore=()) -> list[str]:
    if not isinstance(frozen, dict) or not isinstance(live, dict):
        return ['roots_unreadable']
    out = []
    for key, expected in frozen['objects'].items():
        if key == 'peers':
            continue
        if live['objects'].get(key) is not expected:
            out.append('object:' + key)
    for key, expected in frozen['values'].items():
        if key in ignore:
            continue
        if live['values'].get(key) != expected:
            out.append('value:' + key)
    if (frozen['values'].get('peer_projection')
            != live['values'].get('peer_projection')):
        out.append('peers')
    return out


def _boundary(kernel, uc, plan) -> dict:
    """Every value/byte the transaction can touch, as data only.

    This includes the FULL raw TLS page (all eight slots, so an unselected slot or
    a neighbouring slot write is a byte-level delta), the whole TLS command
    buffer, every typed session ref of the shared backend, the kernel process
    identity/state and the identity of the injected FS members.  Nothing here is
    a live reference: the result is canonical-JSON digestible.
    """
    session, peer, entry, backend, ref = _live_pair(kernel, plan)
    port = getattr(entry, 'transport', None)
    handles = kernel.handles
    service = kernel.srv_service()
    primary = kernel.thread_state
    if backend is None or port is None or handles is None:
        raise RuntimeError('the live fs:USER backend/transport/handles are missing')
    state = kernel.process_state
    identity = kernel.process_identity
    if primary is None or state is None or identity is None:
        raise RuntimeError('the live kernel graph has no primary thread/process')
    refs = {}
    for session_id, item in sorted((getattr(backend, 'handoff_refs', None) or {}).items()):
        refs[str(session_id)] = {field: getattr(item, field, None)
                                 for field in REF_FIELDS}
    if ref is None:
        raise RuntimeError('the live pair has no typed session ref')
    return {
        'cpu': _cpu(uc),
        'handles': {'created': handles.created, 'closed': handles.closed,
                    'open': handles.open_count, 'next_handle': handles._next_handle},
        'transport': {'active': port.active_sessions, 'open': port.open_sessions,
                      'total': port.total_connections, 'refused': port.refused_connections,
                      'rollbacks': port.rollbacks},
        'backend': {'requests_received': backend.requests_received,
                    'replies_sent': backend.replies_sent,
                    'refused_requests': backend.refused_requests,
                    'rpc_received': backend.rpc_received,
                    'handler_calls': backend.handler_calls,
                    'handler_errors': backend.handler_errors,
                    'session_high_water': backend.session_high_water,
                    'program_id_bindings': backend.program_id_bindings},
        'srv': (None if service is None else
                {'requests': service.requests_received, 'replies': service.replies_sent,
                 'refused': service.refused_requests}),
        'kernel_sync': {'answered': kernel.sync_requests_answered,
                        'refused': kernel.sync_requests_refused},
        'session': {'session_id': session.session_id, 'handle': session.handle,
                    'requests_seen': session.requests_seen,
                    'replies_sent': session.replies_sent,
                    'client_closed': bool(session.closed),
                    'owner_pid': session.owner_pid},
        'server': {'session_id': peer.session_id,
                   'requests_serviced': peer.requests_serviced,
                   'closed': bool(peer.closed),
                   'bound_pid': peer.bound_pid},
        'ref': {'program_id': ref.program_id, 'initialized': ref.initialized,
                'archives': ref.archives, 'sdk_version': ref.sdk_version,
                'bound_pid': ref.bound_pid},
        'refs': refs,
        'process': {'pid': identity.pid, 'program_id': state.program_id},
        'members': {'handler': id(backend.fs_user_handler),
                    'filesystem': id(backend.filesystem_session_backend),
                    'registration': id(getattr(backend, 'registration_backend', None)),
                    'registration_type': getattr(
                        backend.registration_backend, 'type', None),
                    'resolver': id(getattr(backend.registration_backend, 'resolver', None)),
                    'priority_controller': id(getattr(backend, 'priority_controller', None)),
                    'priority_controller_type': getattr(
                        getattr(backend, 'priority_controller', None), 'type', None)},
        # The ONE shared FS-SERVICE-object priority (azahar fs_user.h:770) is part
        # of EVERY fs:USER transaction boundary - including the 0x861 registration
        # and the SM get/close lifecycle - so a registration resolver (or any
        # other seam) that silently changed it is a real delta and not invisible.
        'priority': {'value': getattr(backend, 'fs_user_priority', None),
                     'writes': getattr(backend, 'priority_writes', None)},
        'exclusive': _monitor_values(kernel.thread_manager),
        'tls': {'slot_base': primary.slot_base, 'slot_size': primary.slot_size,
                'slots': _tls_slots(uc, primary),
                'cmd_buffer_hex': bytes(uc.mem_read(
                    plan['address'], kernel_3ds.IPC_COMMAND_BUFFER_SPAN)).hex(),
                'kernel_writes': tuple(str(item) for item in primary.kernel_writes)},
    }


def _reply_payload() -> bytes:
    payload = b''.join((word & 0xFFFFFFFF).to_bytes(4, 'little')
                       for word in fs_service_3ds.INIT_SDK_REPLY_WIRE_WORDS)
    if len(payload) != REPLY_BYTES:
        raise RuntimeError('the pinned reply is not 8 bytes')
    return payload


def _expected(pre: dict, plan, resolved: dict) -> dict:
    """The INDEPENDENT expected post boundary (pure arithmetic on the pre read).

    The program id is the FROZEN kernel value (``plan.expected_program_id``, read
    from the live ``ProcessState`` when the typed plan was built), never the value
    the provider just returned and never a copy of the actual post read.  The TLS
    bytes are rebuilt byte-for-byte from the pre slot plus the fixed 8-byte reply.
    """
    expected = copy.deepcopy(pre)
    program_id = plan['plan'].expected_program_id
    payload = _reply_payload()
    expected['cpu']['gpr']['r0'] = 0
    expected['cpu']['gpr']['pc'] = plan['next_pc']
    expected['ref']['program_id'] = program_id
    expected['refs'][str(plan['server_session'].session_id)]['program_id'] = program_id
    expected['backend']['replies_sent'] = pre['backend']['replies_sent'] + 1
    expected['backend']['rpc_received'] = pre['backend']['rpc_received'] + 1
    expected['backend']['program_id_bindings'] = (
        pre['backend']['program_id_bindings'] + 1)
    expected['kernel_sync']['answered'] = pre['kernel_sync']['answered'] + 1
    expected['session']['replies_sent'] = pre['session']['replies_sent'] + 1
    expected['server']['requests_serviced'] = pre['server']['requests_serviced'] + 1
    base = pre['tls']['slot_base']
    raw = pre['tls']['slots'].get(str(base))
    if raw is None:
        raise RuntimeError('the primary TLS slot was not readable at the pre boundary')
    slot = bytearray(bytes.fromhex(raw))
    offset = plan['address'] - base
    if not 0 <= offset <= len(slot) - REPLY_BYTES:
        raise RuntimeError('the reply address is outside the primary TLS slot')
    slot[offset:offset + REPLY_BYTES] = payload
    expected['tls']['slots'][str(base)] = bytes(slot).hex()
    cmd = bytearray(bytes.fromhex(pre['tls']['cmd_buffer_hex']))
    command_offset = plan['address'] - base - kernel_3ds.IPC_COMMAND_BUFFER_OFFSET
    if not 0 <= command_offset <= len(cmd) - REPLY_BYTES:
        raise RuntimeError('the reply address is outside the TLS command buffer')
    cmd[command_offset:command_offset + REPLY_BYTES] = payload
    expected['tls']['cmd_buffer_hex'] = bytes(cmd).hex()
    return expected


def _part_matches(key, post, expected) -> bool:
    """Byte-exact comparison of one boundary part.

    The ONLY part that is not compared as data is the appended kernel-write
    HISTORY entry of ``tls``; it is validated structurally by
    :func:`_kernel_write_exact` (address/size of the ONE 8-byte reply write), while
    every TLS byte, the command buffer and every other part stay byte-exact.
    """
    if key != 'tls':
        return post.get(key) == expected.get(key)
    live = dict(post.get('tls') or {})
    wanted = dict(expected.get('tls') or {})
    live.pop('kernel_writes', None)
    wanted.pop('kernel_writes', None)
    return live == wanted


def _kernel_write_exact(pre: dict, post: dict, plan) -> bool:
    """Exactly ONE 8-byte kernel-write entry was appended for this reply.

    The appended entry (the real address/size this transaction wrote) is checked
    structurally; the ``kernel_written`` MASK itself is already compared exactly by
    the byte-level expected boundary, so an extra marked byte is a real delta.
    """
    before = pre['tls']['kernel_writes']
    after = post['tls']['kernel_writes']
    if len(after) != len(before) + 1:
        return False
    entry = plan['primary'].kernel_writes[-1]
    return (isinstance(entry, dict)
            and entry.get('address') == hex(plan['address'])
            and entry.get('size') == REPLY_BYTES
            and entry.get('newly_marked_bytes') in (0, REPLY_BYTES))


def _undo_slots(kernel, uc, plan, provider=None, inactive=()) -> dict:
    """Capture every owner a deferred FS transaction could mutate.

    ``provider`` is the ONE ACTIVE seam of this operation (default: the 0x861
    registration backend); ``inactive`` is every OTHER FS provider whose standard
    public state and opaque state must be protected even though it is not the
    active one - the deferred transaction snapshots, restores (exactly once) and
    re-reads them too, so switching the active provider can never let an existing
    provider's state be changed unnoticed.
    """
    session, peer, entry, backend, ref = _live_pair(kernel, plan)
    manager = kernel.thread_manager
    primary = kernel.thread_state
    handles = kernel.handles
    transport = getattr(entry, 'transport', None)
    if backend is None or manager is None or primary is None or handles is None:
        raise RuntimeError('the live kernel graph is missing a recovery root')
    registration = getattr(backend, 'registration_backend', None)
    if registration is None:
        # An UNKNOWN provider cannot be snapshotted, so no recovery state exists
        # for it: raise inside the caller's protected try instead of inventing a
        # default None/0/fake standard record for it.
        raise RuntimeError('the live fs:USER backend carries no registration provider, '
                           'so no provider recovery state can be captured')
    active = provider if provider is not None else registration
    resolver = getattr(active, 'resolver', None)
    owners = {'kernel': kernel, 'handles': handles, 'manager': manager,
              'backend': backend, 'transport': transport, 'entry': entry}
    containers = []
    for owner_key, attr in CONTAINER_ATTRIBUTES:
        owner = owners.get(owner_key)
        value = getattr(owner, attr, None) if owner is not None else None
        if isinstance(value, dict):
            containers.append((owner, attr, value, dict(value)))
        elif isinstance(value, list):
            containers.append((owner, attr, value, list(value)))
    refs = sorted((getattr(backend, 'handoff_refs', None) or {}).values(),
                  key=lambda item: item.session_id)
    undo = {
        'attrs': [(backend, 'requests_received', backend.requests_received),
                  (backend, 'replies_sent', backend.replies_sent),
                  (backend, 'refused_requests', backend.refused_requests),
                  (backend, 'rpc_received', backend.rpc_received),
                  (backend, 'handler_calls', backend.handler_calls),
                  (backend, 'handler_errors', backend.handler_errors),
                  (backend, 'session_high_water', backend.session_high_water),
                  (backend, 'program_id_bindings', backend.program_id_bindings),
                  (backend, 'disconnect_count', backend.disconnect_count),
                  (kernel, 'sync_requests_answered', kernel.sync_requests_answered),
                  (kernel, 'sync_requests_refused', kernel.sync_requests_refused),
                  (session, 'replies_sent', session.replies_sent),
                  (session, 'requests_seen', session.requests_seen),
                  (peer, 'requests_serviced', peer.requests_serviced),
                  (kernel.process_state, 'program_id',
                   getattr(kernel.process_state, 'program_id', None)),
                  (backend, 'fs_user_priority', backend.fs_user_priority),
                  (backend, 'priority_writes', backend.priority_writes),
                  (handles, 'created', handles.created),
                  (handles, 'closed', handles.closed),
                  (handles, '_next_handle', handles._next_handle)],
        'refs': [(item, field, getattr(item, field, None))
                 for item in refs for field in REF_FIELDS],
        'members': [(backend, 'fs_user_handler', backend.fs_user_handler),
                    (backend, 'filesystem_session_backend',
                     backend.filesystem_session_backend),
                    (backend, 'registration_backend',
                     getattr(backend, 'registration_backend', None)),
                    (backend, 'priority_controller',
                     getattr(backend, 'priority_controller', None))],
        'inactive': [],
        'containers': containers,
        'monitor_attrs': [(manager, 'exclusive_generation',
                           getattr(manager, 'exclusive_generation', None)),
                          (manager, 'exclusive_pending',
                           getattr(manager, 'exclusive_pending', None))],
        'monitor_container': ((manager, manager.exclusive, dict(manager.exclusive))
                              if isinstance(getattr(manager, 'exclusive', None), dict)
                              else None),
        'masks': [(primary.initialized, bytes(primary.initialized)),
                  (primary.kernel_written, bytes(primary.kernel_written))],
        'kernel_writes': (primary.kernel_writes, list(primary.kernel_writes)),
        'tls': (uc, [(base, raw) for base, raw in _tls_slots(uc, primary).items()
                     if raw is not None]),
        'provider': (active, None),
        'resolver': (resolver, None),
        'provider_record': (active, _public_record(active)),
        'resolver_record': (resolver, _public_record(resolver)),
        'provider_owns_resolver': bool(
            getattr(active, 'owns_resolver_snapshot', True)),
        'errors': [],
    }
    for other in inactive:
        if other is None or other is active:
            continue
        obtainable = True
        try:
            snapshot = other.snapshot()
        except Exception as error:  # noqa: BLE001 - an unobtainable snapshot is reported
            snapshot = None
            obtainable = False
            undo['errors'].append('inactive_snapshot:' + bounded_error(error))
        undo['inactive'].append((other, snapshot, _public_record(other), obtainable))
    try:
        undo['provider'] = (active, active.snapshot())
    except Exception as error:  # noqa: BLE001 - an unobtainable snapshot is reported
        undo['errors'].append('provider_snapshot:' + bounded_error(error))
    if not undo['provider_owns_resolver'] and resolver is not None:
        try:
            undo['resolver'] = (resolver, resolver.snapshot())
        except Exception as error:  # noqa: BLE001
            undo['errors'].append('resolver_snapshot:' + bounded_error(error))
    return undo


def _public_record(provider) -> dict:
    """The provider's PUBLIC standard record (never its opaque snapshot)."""
    try:
        record = provider.as_record() if provider is not None else None
    except Exception as error:  # noqa: BLE001 - an unreadable record is reported
        return {'type': 'unreadable_record', 'error': bounded_error(error)}
    return record if isinstance(record, dict) else {'type': 'unreadable_record'}


def _restore_undo(undo: dict) -> dict:
    """ONE restore call per owner; each outcome is re-read, never assumed."""
    report: dict = {'attrs': True, 'containers': True, 'masks': True, 'tls': True,
                    'monitor': True,
                    'provider': None, 'provider_record': None, 'resolver': None,
                    'resolver_record': None, 'provider_restore_calls': 0,
                    'resolver_restore_calls': 0, 'inactive': True,
                    'inactive_restore_calls': 0, 'errors': []}
    try:
        for group in ('attrs', 'refs', 'members'):
            for owner, attr, value in undo[group]:
                setattr(owner, attr, value)
        report['attrs'] = all(getattr(owner, attr, None) is value
                              for group in ('members',)
                              for owner, attr, value in undo[group])
    except Exception as error:  # noqa: BLE001 - a field restore failure is reported
        report['attrs'] = False
        report['errors'].append('attr_restore:' + bounded_error(error))
    try:
        for owner, attr, container, saved in undo['containers']:
            if getattr(owner, attr, None) is not container:
                setattr(owner, attr, container)
            if isinstance(container, dict):
                container.clear()
                container.update(saved)
            else:
                container[:] = saved
        report['containers'] = all(
            getattr(owner, attr, None) is container and container == saved
            for owner, attr, container, saved in undo['containers'])
    except Exception as error:  # noqa: BLE001
        report['containers'] = False
        report['errors'].append('container_restore:' + bounded_error(error))
    try:
        for target, saved in undo['masks']:
            target[:] = saved
        target_writes, saved_writes = undo['kernel_writes']
        target_writes[:] = saved_writes
        report['masks'] = (all(bytes(target) == saved
                               for target, saved in undo['masks'])
                           and len(target_writes) == len(saved_writes))
    except Exception as error:  # noqa: BLE001
        report['masks'] = False
        report['errors'].append('mask_restore:' + bounded_error(error))
    try:
        for owner, attr, value in undo['monitor_attrs']:
            setattr(owner, attr, value)
        slot = undo['monitor_container']
        if slot is not None:
            owner, container, saved = slot
            if owner.exclusive is not container:
                owner.exclusive = container
            container.clear()
            container.update(saved)
        monitor_ok = all(getattr(owner, attr, None) == value
                         for owner, attr, value in undo['monitor_attrs'])
        if slot is not None:
            monitor_ok = (monitor_ok and slot[0].exclusive is slot[1]
                          and slot[1] == slot[2])
        report['monitor'] = monitor_ok
    except Exception as error:  # noqa: BLE001 - a monitor restore failure is reported
        report['monitor'] = False
        report['errors'].append('monitor_restore:' + bounded_error(error))
    try:
        uc, slots = undo['tls']
        for base, raw in slots:
            uc.mem_write(int(base), bytes.fromhex(raw))
        report['tls'] = all(bytes(uc.mem_read(int(base), len(bytes.fromhex(raw))))
                            == bytes.fromhex(raw) for base, raw in slots)
    except Exception as error:  # noqa: BLE001
        report['tls'] = False
        report['errors'].append('tls_restore:' + bounded_error(error))
    owner, snapshot = undo['provider']
    if snapshot is not None:
        try:
            report['provider_restore_calls'] = 1
            report['provider'] = owner.restore(snapshot)
        except Exception as error:  # noqa: BLE001 - unverifiable is None, not False
            report['provider'] = None
            report['errors'].append('provider_restore:' + bounded_error(error))
        report['provider_record'] = (_public_record(owner)
                                     == undo['provider_record'][1])
    for owner, snapshot, expected_record, obtainable in undo.get('inactive') or ():
        if not obtainable:
            report['inactive'] = False
            report['errors'].append('inactive_restore:no_snapshot')
            continue
        if snapshot is None:
            # The provider declares NO private state (its snapshot is None): there
            # is nothing to restore, but it must still compare as unchanged.  This
            # is NOT an unattested restore - no restore call is fabricated.
            try:
                if owner.same_state(None, owner.snapshot()) is not True:
                    report['inactive'] = False
            except Exception:  # noqa: BLE001 - unverifiable is not unchanged
                report['inactive'] = False
        else:
            try:
                report['inactive_restore_calls'] += 1
                restored_inactive = owner.restore(snapshot)
            except Exception as error:  # noqa: BLE001 - unverifiable is None, not False
                restored_inactive = None
                report['errors'].append('inactive_restore:' + bounded_error(error))
            if restored_inactive is not True:
                report['inactive'] = False
        if _public_record(owner) != expected_record:
            report['inactive'] = False
            report['errors'].append('inactive_record_changed')
    if not undo['provider_owns_resolver']:
        owner, snapshot = undo['resolver']
        if owner is not None and snapshot is not None:
            try:
                report['resolver_restore_calls'] = 1
                report['resolver'] = owner.restore(snapshot)
            except Exception as error:  # noqa: BLE001
                report['resolver'] = None
                report['errors'].append('resolver_restore:' + bounded_error(error))
            report['resolver_record'] = (_public_record(owner)
                                         == undo['resolver_record'][1])
    return report


def _revoke_monitor_trust(monitor: dict, errors: list, manager, primary,
                          pre_monitor) -> None:
    """Conservatively revoke the exclusive-monitor trust and READ IT BACK.

    Called after EVERY recovery attempt that touched the graph (or loaded a
    recovery context), even when the CPU itself was verified unchanged: the
    model's old "trusted" flag belongs to the pre-mutation graph and must not
    survive a rollback.  The value reported is the one really read from
    ``manager.exclusive`` - never a constant, and no ``context_restore`` call is
    fabricated just to reach this.
    """
    if manager is None or primary is None:
        monitor['trusted'] = None
        monitor['trust_revoked'] = None
        errors.append('monitor_revoke:no live thread manager/primary thread')
        return
    try:
        exclusive_boot.context_loaded(
            manager, primary.thread_id,
            'fs:USER registration recovery attempted; backend exclusive clear '
            'unverified - monitor trust revoked conservatively')
    except Exception as error:  # noqa: BLE001 - the guard cannot be attested
        monitor['trusted'] = None
        monitor['trust_revoked'] = None
        errors.append('monitor_revoke:' + bounded_error(error))
        return
    try:
        monitor['monitor'] = dict(manager.exclusive)
        monitor['trusted'] = manager.exclusive.get('trusted')
    except Exception as error:  # noqa: BLE001 - an unreadable guard is not attested
        monitor['trusted'] = None
        monitor['monitor'] = None
        monitor['trust_revoked'] = None
        errors.append('monitor_read:' + bounded_error(error))
        return
    monitor['trust_revoked'] = monitor['trusted'] is False
    # The independently expected recovery monitor (pre + ONE known revocation) is
    # compared with the REAL live values; the dict identity is the explicit
    # conservative delta, taken from the live object, never from its contents.
    expected = _expected_recovery_monitor(
        pre_monitor, getattr(primary, 'thread_id', None), id(manager.exclusive))
    monitor['expected'] = expected
    try:
        monitor['expected_matches'] = (_monitor_values(manager) == expected)
    except Exception as error:  # noqa: BLE001
        monitor['expected_matches'] = None
        errors.append('monitor_expectation:' + bounded_error(error))
    if monitor['expected_matches'] is not True:
        monitor['trust_revoked'] = False


def _restore_cpu(uc, recovery_context, pre_cpu, manager, primary,
                 graph_recovery_attempted: bool, pre_monitor=None) -> tuple:
    """Restore the FULL CPU/CP15/VFP state from the REAL pre ``UcContext``.

    ``context_restore`` is only the FIRST step: every GPR/SP/LR/PC, CPSR (written
    first so the banked SP/LR land in the pre mode's bank), SPSR, D0-D15,
    FPSCR/FPEXC/FPSID and CP15 (TPIDRURO/TPIDRURW/CPACR) value is then written
    from an explicit frozen ``(name, register, value)`` table - no lambda closes
    over a shared comprehension cell, so a failing ``context_restore`` cannot be
    masked.  A fresh full ``_cpu(uc)`` readback decides the verdict; a register
    that cannot be written is reported honestly (the state then says *partial*, or
    *failed* when the readback still differs - a full restore is never claimed
    unconditionally).  After ANY graph recovery (and any recovery context load)
    the exclusive-monitor trust is revoked and read back from the live model.
    """
    monitor: dict = {
        'graph_recovery_attempted': bool(graph_recovery_attempted),
        'context_restore_attempted': False,
        'trusted': None, 'trust_revoked': None, 'verified_full_state': None,
        'register_restore_errors': [],
        'conservative_delta': ('after a graph recovery the exclusive-monitor trust is '
                               'revoked and read back from the live model; it is NOT '
                               'restored to its pre value, so no native STREX may run'),
    }
    errors = monitor['register_restore_errors']
    restored = False
    state = 'restore_failed'
    try:
        try:
            if _cpu(uc) == pre_cpu:
                restored, state = True, 'verified_unchanged'
                monitor['verified_full_state'] = True
        except Exception as error:  # noqa: BLE001 - an unreadable scene is unconfirmed
            errors.append('read_failed:' + bounded_error(error))
        if not restored:
            try:
                try:
                    uc.context_restore(recovery_context)
                finally:
                    monitor['context_restore_attempted'] = True
            except Exception as error:  # noqa: BLE001 - the explicit table follows
                errors.append('context_restore:' + bounded_error(error))
            writes = [('cpsr', arm.UC_ARM_REG_CPSR, pre_cpu['gpr']['cpsr'])]
            writes.extend((name, register, pre_cpu['gpr'][name])
                          for name, register in GPR_REGISTERS)
            writes.append(('spsr', arm.UC_ARM_REG_SPSR, pre_cpu['spsr']))
            writes.extend((f'd{index}', register, pre_cpu['d0_d15'][index])
                          for index, (_name, register) in enumerate(D_REGISTERS))
            writes.extend((('fpscr', arm.UC_ARM_REG_FPSCR, pre_cpu['fpscr']),
                           ('fpexc', arm.UC_ARM_REG_FPEXC, pre_cpu['fpexc']),
                           ('fpsid', arm.UC_ARM_REG_FPSID, pre_cpu['fpsid'])))
            for name, register, value in writes:
                try:
                    uc.reg_write(register, value)
                except Exception as error:  # noqa: BLE001 - honest partial restore
                    errors.append(f'register_restore:{name}:' + bounded_error(error))
            for name, args, value in (
                    ('tpidruro', (15, 0, 13, 0, 3, 0, False), pre_cpu['tpidruro']),
                    ('tpidrurw', (15, 0, 13, 0, 2, 0, False), pre_cpu['tpidrurw']),
                    ('cpacr', (15, 0, 1, 0, 2, 0, False), pre_cpu['cpacr'])):
                try:
                    uc.cpr_write(*args, value)
                except Exception as error:  # noqa: BLE001
                    errors.append(f'cp15_restore:{name}:' + bounded_error(error))
            try:
                restored = _cpu(uc) == pre_cpu
                monitor['verified_full_state'] = bool(restored)
            except Exception as error:  # noqa: BLE001
                errors.append('read_after_context:' + bounded_error(error))
                restored = False
            state = ('verified_restored' if restored and not errors
                     else 'verified_after_partial_restore' if restored
                     else 'restore_failed')
    finally:
        if monitor['graph_recovery_attempted'] or monitor['context_restore_attempted']:
            _revoke_monitor_trust(monitor, errors, manager, primary, pre_monitor)
    if monitor['trust_revoked'] is not True:
        # No CONFIRMED monitor revocation: the rollback is not confirmed either.
        if restored:
            state = 'restore_unconfirmed_monitor'
        restored = False
    return restored, state, monitor


def _unchanged_since(kernel, runner, uc, plan, undo, pre) -> tuple:
    """A pure refusal is declared ONLY when every applicable observation is True.

    ORDERING IS PART OF THE PROOF: every provider/resolver call (``same_state``,
    the public standard record) happens FIRST, and the LAST observation is a fresh
    complete model boundary + strong-root read - no provider method may be called
    after it.  A provider whose record/snapshot call mutates the model (TLS, an
    unselected slot, another typed ref, the monitor, ...) but returns an identical
    public dict is therefore caught by that final read and goes through the
    protected recovery instead of being declared "unchanged".

    The provider must report ``same_state(snapshot, snapshot()) is True`` for its
    OWN opaque snapshot (public method only - no key inspection, no truthiness
    coercion) and its PUBLIC standard record must be equal before and after those
    reads.  An unknown ``None`` is NOT "unchanged".  Nothing about the provider's
    state is ignored here.
    """
    detail: dict = {}

    def read_model() -> tuple:
        fresh = _boundary(kernel, uc, plan)
        stale = _mismatches(plan['roots'], _roots(kernel, runner, uc, plan))
        return fresh == pre, not stale, stale

    try:
        boundary_ok, roots_ok, stale = read_model()
    except Exception as error:  # noqa: BLE001 - an unreadable scene is not "unchanged"
        return False, {'boundary': 'unreadable', 'error': bounded_error(error)}
    detail['boundary_unchanged'] = boundary_ok
    detail['roots_unchanged'] = roots_ok
    detail['root_mismatches'] = stale[:8]
    owner, snapshot = undo['provider']
    same_state = None
    if snapshot is not None:
        try:
            same_state = owner.same_state(snapshot, owner.snapshot())
        except Exception:  # noqa: BLE001 - an unverifiable state is not "unchanged"
            same_state = None
    detail['provider_state_unchanged'] = (same_state
                                          if isinstance(same_state, bool) else None)
    record_before = undo['provider_record'][1]
    detail['provider_record_unchanged'] = (_public_record(owner) == record_before)
    inactive_ok = True
    inactive_detail: list = []
    for (inactive_owner, inactive_snapshot, inactive_record,
         inactive_obtainable) in undo.get('inactive') or ():
        same = None
        if inactive_obtainable:
            try:
                same = inactive_owner.same_state(inactive_snapshot,
                                                 inactive_owner.snapshot())
            except Exception:  # noqa: BLE001 - unverifiable is not "unchanged"
                same = None
        record_ok = _public_record(inactive_owner) == inactive_record
        inactive_detail.append({'same_state': same if isinstance(same, bool) else None,
                                'record_unchanged': record_ok})
        if same is not True or not record_ok:
            inactive_ok = False
    detail['inactive_providers_unchanged'] = (inactive_ok if inactive_detail else None)
    detail['inactive_providers'] = inactive_detail
    resolver_record_ok = None
    if not undo['provider_owns_resolver']:
        resolver_owner = undo['resolver'][0]
        resolver_record_ok = (
            None if resolver_owner is None
            else _public_record(resolver_owner) == undo['resolver_record'][1])
        detail['resolver_record_unchanged'] = resolver_record_ok
    # Second read of the public records AFTER the mutable provider calls: these are
    # provider calls too, so they must all be finished before the final model read.
    detail['provider_record_unchanged_after_provider_reads'] = (
        _public_record(owner) == record_before)
    if undo.get('inactive'):
        inactive_records_ok = all(
            _public_record(inactive_owner) == inactive_record
            for (inactive_owner, _snap, inactive_record, _ok) in undo['inactive'])
        detail['inactive_providers_unchanged_after_provider_reads'] = (
            inactive_records_ok)
        inactive_ok = inactive_ok and inactive_records_ok
    if not undo['provider_owns_resolver']:
        resolver_owner = undo['resolver'][0]
        detail['resolver_record_unchanged_after_provider_reads'] = (
            None if resolver_owner is None
            else _public_record(resolver_owner) == undo['resolver_record'][1])
    # THE LAST STEP: a fresh complete model read.  No provider method after this.
    try:
        boundary_ok2, roots_ok2, stale2 = read_model()
    except Exception as error:  # noqa: BLE001
        return False, {**detail, 'boundary_after_provider_reads': 'unreadable',
                       'error': bounded_error(error)}
    detail['boundary_unchanged_after_provider_reads'] = boundary_ok2
    detail['roots_unchanged_after_provider_reads'] = roots_ok2
    detail['root_mismatches_after_provider_reads'] = stale2[:8]
    unchanged = (boundary_ok and roots_ok and boundary_ok2 and roots_ok2
                 and detail['provider_state_unchanged'] is True
                 and detail['provider_record_unchanged'] is True
                 and detail['provider_record_unchanged_after_provider_reads'] is True
                 and inactive_ok)
    if not undo['provider_owns_resolver']:
        unchanged = (unchanged
                     and detail['resolver_record_unchanged'] is True
                     and detail['resolver_record_unchanged_after_provider_reads'] is True)
    return bool(unchanged), detail


def _fail(runner, pc, raw, rec, reason, **extra) -> None:
    detail = {'pc': pc, 'raw_hex': raw if isinstance(raw, str) else raw.hex(),
              'reason': reason, 'terminal': True, 'guest_resumed': False,
              'transaction_committed': None, **extra}
    if rec is not None:
        rec['reason'] = reason
        detail['ipc_request'] = rec
    runner.stop('fs_user_registration_hook_refused', detail)


def is_registration_plan(kernel, plan) -> bool:
    return (kernel is not None and type(plan) is _plan_type()
            and plan.backend is kernel.fs_user_backend)


def _plan_type():
    import kernel_3ds
    return kernel_3ds.FsUserRegistrationPlan


def request(runner, uc, pc, raw, mode, size, rec, answer, session) -> None:
    """Read-only hook proof for one 0x861 request; then stop the engine."""
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None or kernel.handles is None:
        _fail(runner, pc, raw, rec, 'fs_user_registration_missing_kernel')
        return
    plan = getattr(answer, 'fs_user_registration', None)
    if plan is None:
        _fail(runner, pc, raw, rec, 'fs_user_registration_missing_plan')
        return
    if type(plan) is not _plan_type() or plan.backend is not kernel.fs_user_backend:
        _fail(runner, pc, raw, rec, 'fs_user_registration_plan_not_typed')
        return
    if (kernel.fs_user_init != fs_service_3ds.FS_INIT_POLICY_SDK_CALLER
            or plan.session is not session
            or plan.server_session is not session.server_session):
        _fail(runner, pc, raw, rec, 'fs_user_registration_plan_mismatch')
        return
    checked = fs_service_3ds.validate_initialize_with_sdk_version(plan.snapshot)
    if (not checked['ok'] or checked['address'] != plan.address
            or checked['words'] != plan.words
            or checked['raw_payload'] != plan.raw_payload):
        _fail(runner, pc, raw, rec,
              checked.get('reason') or 'fs_user_registration_plan_changed')
        return
    rebuilt = kernel.prepare_fs_user_registration(session, plan.snapshot)
    if (not rebuilt['ok'] or rebuilt['plan'].address != plan.address
            or rebuilt['plan'].ref is not plan.ref
            or rebuilt['plan'].context.ref is not plan.ref
            or rebuilt['plan'].expected_pid != plan.expected_pid):
        _fail(runner, pc, raw, rec, 'fs_user_registration_plan_stale')
        return
    ts = kernel.thread_state
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != pc
                or bytes(uc.mem_read(pc, 4)) != raw
                or bytes(raw) != SVC32_RAW):
            _fail(runner, pc, raw, rec, 'fs_user_registration_invalid_live_trap')
            return
        if uc.reg_read(arm.UC_ARM_REG_R0) != session.handle:
            _fail(runner, pc, raw, rec, 'fs_user_registration_session_handle_mismatch')
            return
        if uc.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
            _fail(runner, pc, raw, rec, 'fs_user_registration_current_tls_mismatch')
            return
        request_bytes = bytes(uc.mem_read(plan.address, REQUEST_BYTES))
        next_raw = bytes(uc.mem_read(pc + size, 8))
    except UcError as error:
        _fail(runner, pc, raw, rec, 'fs_user_registration_live_scene_unreadable',
              error=bounded_error(error))
        return
    expected = b''.join(int(word).to_bytes(4, 'little') for word in plan.words)
    if request_bytes != expected:
        _fail(runner, pc, raw, rec, 'fs_user_registration_request_bytes_changed')
        return
    offset = plan.address - ts.slot_base
    if [ts.initialized[offset + index] for index in range(REQUEST_BYTES)] != [1] * REQUEST_BYTES:
        _fail(runner, pc, raw, rec,
              'fs_user_registration_request_not_fully_guest_known')
        return
    pending = {
        'kind': KIND, 'endpoint': None, 'kernel': kernel, 'runner': runner, 'uc': uc,
        'manager': kernel.thread_manager, 'primary': ts, 'handles': kernel.handles,
        'process_identity': kernel.process_identity,
        'srv_service': kernel.srv_service(),
        'entry': plan.entry, 'backend': plan.backend, 'ref': plan.ref,
        'registration': plan.registration,
        'session': session, 'server_session': session.server_session,
        'address': plan.address, 'plan': plan,
        'request_bytes': request_bytes, 'next_raw': next_raw,
        'trap_pc': pc, 'trap_raw': raw, 'trap_mode': mode, 'trap_size': size,
        'next_pc': pc + size, 'rec': rec, 'traced': True,
    }
    rec['registers_before'] = {name: uc.reg_read(rid) for name, rid in (
        ('r0', arm.UC_ARM_REG_R0), ('r1', arm.UC_ARM_REG_R1),
        ('r2', arm.UC_ARM_REG_R2), ('r3', arm.UC_ARM_REG_R3),
        ('r4', arm.UC_ARM_REG_R4), ('r5', arm.UC_ARM_REG_R5),
        ('r6', arm.UC_ARM_REG_R6), ('lr', arm.UC_ARM_REG_LR),
        ('sp', arm.UC_ARM_REG_SP))}
    rec['trap'] = {'pc': pc, 'raw_hex': raw.hex(),
                   'next_raw_hex': next_raw.hex(), 'mode': mode, 'size': size}
    pending['frozen_lr'] = uc.reg_read(arm.UC_ARM_REG_LR)
    pending['frozen_sp'] = uc.reg_read(arm.UC_ARM_REG_SP)
    rec['request'] = {'address': hex(plan.address), 'raw_hex': request_bytes.hex(),
                      'fully_guest_known': True,
                      'words': [hex(word) for word in plan.words],
                      'sdk_version_observed': hex(plan.sdk_version),
                      'descriptor': hex(plan.descriptor),
                      'raw_payload': hex(plan.raw_payload),
                      'raw_payload_is_a_caller_pid_placeholder': True,
                      'declared_span_bytes': REQUEST_BYTES}
    try:
        pending['roots'] = _roots(kernel, runner, uc, pending)
    except Exception as error:  # noqa: BLE001 - unfreezable roots are a refusal
        _fail(runner, pc, raw, rec, 'fs_user_registration_roots_unreadable',
              error=bounded_error(error))
        return
    runner._pending_fs_user_registration = pending
    rec['deferred'] = {'engine_stopped_in_hook': True, 'resolver_called_in_hook': False,
                       'program_id_written_in_hook': False,
                       'guest_bytes_written': False}
    uc.emu_stop()


def _recovery_matches(recovery, pre, monitor) -> bool:
    """Every boundary part equals ``pre`` EXCEPT the documented monitor revocation.

    The exclusive-monitor part is NOT excluded from the boundary: it must equal the
    independently built expected recovery monitor (pre + exactly one known
    revocation).  A missing expectation is not a confirmation.
    """
    if not isinstance(recovery, dict) or not isinstance(pre, dict):
        return False
    expected = copy.deepcopy(pre)
    expected_monitor = (monitor or {}).get('expected')
    if not isinstance(expected_monitor, dict):
        return False
    expected['exclusive'] = copy.deepcopy(expected_monitor)
    return recovery == expected


def apply_transition(runner, uc, pending=None) -> dict:
    """Stopped-engine transaction: exactly one 0x861 registration."""
    pending = pending if pending is not None else getattr(
        runner, '_pending_fs_user_registration', None)
    if not isinstance(pending, dict) or pending.get('uc') is not uc:
        return {'ok': False, 'reason': 'invalid_fs_user_registration_pending_plan',
                'transaction_committed': False, 'terminal': True}
    kernel = pending['kernel']
    plan = dict(pending)

    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND,
                'guest_resumed': False, 'terminal': True, **extra}

    if (kernel is not runner.kernel
            or pending['manager'] is not kernel.thread_manager
            or pending['primary'] is not kernel.thread_state
            or pending['handles'] is not kernel.handles
            or pending.get('ref') is not _ref_of(pending['backend'],
                                                 pending['server_session'])
            or pending.get('registration') is not
            getattr(pending['backend'], 'registration_backend', None)
            or kernel.fs_user_init != fs_service_3ds.FS_INIT_POLICY_SDK_CALLER):
        return fail('stale_fs_user_registration_transaction_plan',
                    transaction_committed=False)
    try:
        live = _roots(kernel, runner, uc, plan)
        stale = _mismatches(pending['roots'], live)
    except Exception as error:  # noqa: BLE001 - unreadable roots cannot be attested
        return fail('fs_user_registration_roots_unreadable', transaction_committed=False,
                    error=bounded_error(error))
    if stale:
        return fail('stale_fs_user_registration_transaction_plan',
                    transaction_committed=False, binding_failures=stale[:8])
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != plan['trap_pc']
                or bytes(uc.mem_read(plan['trap_pc'], 4)) != plan['trap_raw']
                or bytes(uc.mem_read(plan['address'], REQUEST_BYTES))
                != plan['request_bytes']):
            return fail('invalid_fs_user_registration_live_trap',
                        transaction_committed=False)
    except Exception as error:  # noqa: BLE001
        return fail('invalid_fs_user_registration_live_trap',
                    transaction_committed=False, error=bounded_error(error))
    rebuilt = kernel.prepare_fs_user_registration(plan['session'], plan['plan'].snapshot)
    if (not rebuilt['ok'] or rebuilt['plan'].address != plan['address']
            or rebuilt['plan'].ref is not plan['ref']
            or rebuilt['plan'].expected_pid != plan['plan'].expected_pid
            or rebuilt['plan'].expected_program_id != plan['plan'].expected_program_id
            or rebuilt['plan'].expected_program_id != pending['roots']['values'].get(
                'program_id')):
        return fail('stale_fs_user_registration_transaction_plan',
                    transaction_committed=False)
    try:
        pre = _boundary(kernel, uc, plan)
    except Exception as error:  # noqa: BLE001 - an unreadable pre boundary is a refusal
        return fail('fs_user_registration_recovery_capture_failed',
                    transaction_committed=False, restoration_confirmed=False,
                    error=bounded_error(error))
    try:
        recovery_context = uc.context_save()
        if not isinstance(recovery_context, UcContext):
            raise TypeError('invalid recovery context')
    except Exception as error:  # noqa: BLE001 - nothing has been written yet
        return fail('fs_user_registration_recovery_capture_failed',
                    transaction_committed=False, restoration_confirmed=False,
                    error=bounded_error(error))
    try:
        if _cpu(uc) != pre['cpu']:
            raise RuntimeError('live CPU changed during recovery capture')
        undo = _undo_slots(kernel, uc, plan)
    except Exception as error:  # noqa: BLE001 - no reliable recovery state exists
        return fail('fs_user_registration_recovery_capture_failed',
                    transaction_committed=None, restoration_confirmed=False,
                    error=bounded_error(error),
                    detail=('the recovery state itself could not be captured, so no '
                            'transaction is claimed to be not-committed'))
    records = getattr(runner, 'fs_user_registration_records', None)
    if not isinstance(records, list) or len(records) >= RECORD_CAPACITY:
        return fail('fs_user_registration_evidence_capacity', transaction_committed=False)
    records_before = list(records)
    reply_before = None
    stage = 'resolve'
    refusal_pure = False
    try:
        resolved = plan['registration'].resolve(plan['plan'])
        if not isinstance(resolved, dict) or resolved.get('ok') is not True:
            raise _ControlledRefusal(
                (resolved or {}).get('reason', 'fs_user_registration_caller_unresolved'),
                (resolved or {}).get('detail', 'the trusted caller was not resolved'))
        pid, program_id = resolved.get('pid'), resolved.get('program_id')
        frozen = pending['roots']['values'].get('program_id')
        if (type(pid) is not int or pid != plan['plan'].expected_pid
                or type(program_id) is not int
                or not 0 < program_id <= 0xFFFFFFFFFFFFFFFF):
            raise _ControlledRefusal(
                'fs_user_registration_untrusted_resolution',
                'the resolver returned an id that is not the trusted caller PID / a u64 '
                'program id; nothing is written')
        if program_id != plan['plan'].expected_program_id or frozen != program_id:
            raise _ControlledRefusal(
                'fs_user_registration_untrusted_program_id',
                'the resolved program id is not the FROZEN kernel ProcessState.program_id '
                'of the trusted caller; the live source state does not support this '
                'mapping, so nothing is written')
        expected = _expected(pre, plan, resolved)
        stage = 'apply'
        reply_before = bytes(uc.mem_read(plan['address'], REQUEST_BYTES))
        if reply_before != plan['request_bytes']:
            raise RuntimeError('request bytes changed between pre and apply')
        payload = _reply_payload()
        plan['ref'].program_id = program_id
        uc.mem_write(plan['address'], payload)
        if bytes(uc.mem_read(plan['address'], REPLY_BYTES)) != payload:
            raise RuntimeError('8-byte reply readback mismatch')
        plan['primary'].record_kernel_write(
            plan['address'], REPLY_BYTES,
            'fs:USER InitializeWithSdkVersion (0x861) 8B [0x08610040, Result0] reply',
            plan['trap_pc'])
        plan['registration'].record_completion()
        plan['backend'].rpc_received += 1
        plan['backend'].replies_sent += 1
        plan['backend'].program_id_bindings += 1
        plan['session'].replies_sent += 1
        plan['server_session'].requests_serviced += 1
        kernel.sync_requests_answered += 1
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, plan['next_pc'])
        stage = 'post_observe'
        if _cpu(uc) != expected['cpu']:
            raise RuntimeError('0x861 return CPU readback mismatch')
        after_stale = _mismatches(pending['roots'],
                                  _roots(kernel, runner, uc, plan),
                                  ignore=('program_id_before', 'masks_sha',
                                          'fs_ref_fields:'
                                          f'{plan["server_session"].session_id}'))
        if after_stale:
            raise RuntimeError('strong roots replaced during the transaction: '
                               + ','.join(after_stale[:8]))
        if bytes(uc.mem_read(plan['address'] + REPLY_BYTES,
                            REQUEST_BYTES - REPLY_BYTES)) != reply_before[REPLY_BYTES:]:
            raise RuntimeError('the request tail changed; only 8 reply bytes may be written')
        post = _boundary(kernel, uc, plan)
        # Every boundary part is compared byte-for-byte with the INDEPENDENT
        # expected read (raw TLS page + command buffer + refs + process state);
        # the ONE documented history delta (the appended kernel-write entry) is
        # checked structurally instead of being self-compared.
        checks = {'post_is_expected': False,
                  'cpu_exact': post['cpu'] == expected['cpu'],
                  'tls_reply_write_exact': False,
                  'full_tls_page_bytes_verified': False,
                  'differing_parts': []}
        differing = [key for key in pre if not _part_matches(key, post, expected)]
        checks['differing_parts'] = differing
        if not differing and checks['cpu_exact']:
            checks['tls_reply_write_exact'] = _kernel_write_exact(pre, post, plan)
            checks['full_tls_page_bytes_verified'] = True
            checks['post_is_expected'] = checks['tls_reply_write_exact']
        if not checks['post_is_expected']:
            raise RuntimeError('fs:USER registration boundary delta mismatch: '
                               + (','.join(differing) if differing
                                  else 'tls_kernel_write_history_not_exact'))
        record = _record(plan, resolved, pre, post, checks)
        if not _record_bound_ok(record):
            raise RuntimeError('fs:USER registration record exceeds the 64KiB bound '
                               f'(bytes={record_bytes(record)})')
        stage = 'append'
        records.append(record)
        final = _boundary(kernel, uc, plan)
        if final != post or _cpu(uc) != post['cpu']:
            raise RuntimeError('fs:USER registration boundary changed after the append')
        final_roots = _mismatches(pending['roots'], _roots(kernel, runner, uc, plan),
                                  ignore=('program_id_before', 'masks_sha',
                                          'fs_ref_fields:'
                                          f'{plan["server_session"].session_id}'))
        if final_roots:
            raise RuntimeError('strong roots changed after the record append: '
                               + ','.join(final_roots[:8]))
        record['linearization'] = {
            'post_record_boundary_verified': True,
            'post_record_cpu_verified': True,
            'strong_roots_verified': True,
            'record_appended_before_verification': True,
            'final_equals_post': True, 'fresh_read_after_append': True,
            'guest_instructions_after_append': 0,
            'boundary_final_sha256': canonical_sha256(final),
            'boundary_post_sha256': canonical_sha256(post),
            'record_bytes': None,
        }
        if not _record_bound_ok(record, ('linearization', 'record_bytes')):
            raise RuntimeError('fs:USER registration record exceeds the 64KiB bound '
                               'after the final readback')
        try:
            _register_observer(runner, uc, record, plan)
        except Exception as error:  # noqa: BLE001 - POST-COMMIT: never roll back
            return fail('fs_user_registration_postcommit_observation_failed',
                        stage='post_commit_observer', transaction_committed=True,
                        guest_resumed=True, native_witness='incomplete',
                        detail=('the ONE per-session program_id write and the 8B reply '
                                'are committed; the native witness could not be started, '
                                'so the run stops instead of claiming it'),
                        error=bounded_error(error),
                        record_sha256=canonical_sha256(record))
        return {'ok': True, 'kind': KIND, 'recorded': True, 'guest_resumed': False,
                'history': record, 'transaction_committed': True,
                'record_bytes': record['serialized_bytes']}
    except _ControlledRefusal as refusal:
        original = refusal.reason
        detail = refusal.detail
        refusal_pure = stage == 'resolve'
    except Exception as error:  # noqa: BLE001 - one CONTAINED rollback for every stage
        original = bounded_error(error)
        detail = 'the deferred fs:USER registration transaction failed and was rolled back'
    unchanged_detail: dict = {}
    if refusal_pure:
        unchanged, detail_out = _unchanged_since(kernel, runner, uc, plan, undo, pre)
        unchanged_detail = dict(detail_out)
        if unchanged:
            return fail(original, stage=stage, original_error=original, detail=detail,
                        transaction_committed=False, restoration_confirmed=True,
                        restoration='verified_unchanged_no_restore_needed',
                        provider_restore_calls=0, resolver_restore_calls=0,
                        **unchanged_detail)
    rollback = _restore_undo(undo)
    reply_restored = True
    try:
        if reply_before is not None:
            uc.mem_write(plan['address'], reply_before[:REPLY_BYTES])
            reply_restored = (bytes(uc.mem_read(plan['address'], REPLY_BYTES))
                              == reply_before[:REPLY_BYTES])
    except Exception:  # noqa: BLE001
        reply_restored = False
    cpu_restored, cpu_state, monitor = _restore_cpu(
        uc, recovery_context, pre['cpu'], kernel.thread_manager, kernel.thread_state,
        graph_recovery_attempted=True, pre_monitor=pre.get('exclusive'))
    with contextlib.suppress(Exception):
        records[:] = records_before
    try:
        recovery = _boundary(kernel, uc, plan)
        recovery_confirmed = _recovery_matches(recovery, pre, monitor) and cpu_restored
    except Exception:  # noqa: BLE001 - an unreadable recovery is not a confirmation
        recovery, recovery_confirmed = None, False
    provider_restored = (rollback['provider'] is True
                         and rollback['provider_record'] is True)
    if undo['provider_owns_resolver']:
        resolver_restored = True
    else:
        resolver_restored = (undo['resolver'][0] is None
                             or (rollback['resolver'] is True
                                 and rollback['resolver_record'] is True))
    restored = bool(rollback['attrs'] and rollback['containers'] and rollback['masks']
                    and rollback['tls'] and rollback['monitor'] and reply_restored
                    and cpu_restored and recovery_confirmed and provider_restored
                    and resolver_restored)
    return fail('fs_user_registration_transaction_rolled_back' if restored
                else 'fs_user_registration_transaction_rollback_failed',
                stage=stage, original_error=original, detail=detail,
                transaction_committed=False if restored else None,
                restoration_confirmed=restored, counters_restored=rollback['attrs'],
                containers_restored=rollback['containers'],
                masks_restored=rollback['masks'], tls_bytes_restored=rollback['tls'],
                monitor_restored=rollback['monitor'],
                reply_bytes_restored=reply_restored,
                cpu_restored=cpu_restored, cpu_state=cpu_state, monitor=monitor,
                provider_restored=rollback['provider'],
                provider_record_restored=rollback['provider_record'],
                resolver_restored=rollback['resolver'],
                provider_restore_calls=rollback['provider_restore_calls'],
                resolver_restore_calls=rollback['resolver_restore_calls'],
                recovery_confirmed=recovery_confirmed,
                recovery_errors=rollback['errors'][:8],
                capture_errors=undo['errors'][:8],
                refusal_unchanged=unchanged_detail,
                boundary_pre_sha256=canonical_sha256(pre),
                boundary_recovery_sha256=(canonical_sha256(recovery)
                                          if recovery is not None else None))


class _ControlledRefusal(Exception):
    def __init__(self, reason: str, detail: str) -> None:
        super().__init__(reason)
        self.reason = reason
        self.detail = detail


def _record_bound_ok(record, mirror=None) -> bool:
    if mirror is not None:
        record[mirror[0]][mirror[1]] = record_bytes(record)
    record['serialized_bytes'] = record_bytes(record)
    return (record_bytes(record) + OBSERVER_HEADROOM_BYTES) < MAX_RECORD_BYTES


def _seal_record(record) -> bool:
    """Fixed-point re-seal of BOTH size mirrors of one committed record.

    ``serialized_bytes`` and (when present) ``linearization.record_bytes`` are
    always recomputed from the record's FINAL JSON bytes, so post-commit metadata
    can never leave a stale byte count behind.  Because writing a mirror changes
    the serialized length, the assignment is iterated to a fixed point (the digit
    count only changes on a boundary crossing).  True only when the sealed whole
    plus the accepted observer reserve still fits the 64KiB bound.
    """
    mirror = (('linearization', 'record_bytes')
              if isinstance(record.get('linearization'), dict) else None)
    last = None
    ok = False
    for _ in range(8):
        ok = _record_bound_ok(record, mirror)
        value = record['serialized_bytes']
        if value == last:
            return bool(ok and record_bytes(record) == value)
        last = value
    return False


def _plain_json_value(value):
    """Materialise ONLY exact built-in JSON data (no subclass/user copy hook).

    ``type(value) is ...`` (never ``isinstance``) rejects a ``str``/``list``/
    ``dict`` subclass before any ``copy``/``__deepcopy__``/iteration hook can run.
    The returned tree is exclusive plain data, so a later ``copy.deepcopy`` of it
    cannot invoke user code or change size between the prospective and the actual
    commit.  Non-finite floats and non-string object keys are also refused.
    """
    kind = type(value)
    if value is None or kind is bool or kind is int or kind is str:
        return value
    if kind is float:
        if not math.isfinite(value):
            raise TypeError('non-finite JSON number')
        return value
    if kind is list:
        return [_plain_json_value(item) for item in value]
    if kind is dict:
        frozen: dict = {}
        for key, item in value.items():
            if type(key) is not str:
                raise TypeError('non-string JSON object key')
            frozen[key] = _plain_json_value(item)
        return frozen
    raise TypeError(f'non-plain JSON value: {kind.__name__}')


def _apply_frozen_delta(target, source) -> None:
    """Commit a FROZEN plain-data delta IN PLACE, preserving container identities.

    Existing dictionaries and lists are recursed into (never cleared/replaced as
    a whole), so the committed record, its ``observers`` list and every observer
    entry stay the SAME objects the native-witness registry bound; only leaves are
    assigned and new items are appended from the already-frozen plain source.  No
    ``copy.deepcopy`` (and therefore no user ``__deepcopy__``) is ever called here.
    """
    if isinstance(target, dict) and isinstance(source, dict):
        for key in [key for key in target if key not in source]:
            del target[key]
        for key, value in source.items():
            if key not in target:
                target[key] = _plain_json_value(value)
                continue
            current = target[key]
            if ((isinstance(current, dict) and isinstance(value, dict))
                    or (isinstance(current, list) and isinstance(value, list))):
                _apply_frozen_delta(current, value)
            else:
                target[key] = _plain_json_value(value)
        return
    if isinstance(target, list) and isinstance(source, list):
        common = min(len(target), len(source))
        for index in range(common):
            current, value = target[index], source[index]
            if ((isinstance(current, dict) and isinstance(value, dict))
                    or (isinstance(current, list) and isinstance(value, list))):
                _apply_frozen_delta(current, value)
            else:
                target[index] = _plain_json_value(value)
        if len(target) > len(source):
            del target[len(source):]
        else:
            for value in source[len(target):]:
                target.append(_plain_json_value(value))
        return
    raise TypeError('the frozen metadata delta is not a container mutation')


def _postcommit_mutate(record, mutate) -> bool:
    """Freeze ONE evaluated metadata mutation as plain JSON, then commit it.

    The callback is invoked EXACTLY ONCE on an exclusive plain copy, and its
    result is immediately materialised by :func:`_plain_json_value`.  A foreign
    ``str``/``list``/``dict`` subclass (whose ``__deepcopy__`` could grow or raise
    on the SECOND copy) is refused BEFORE any prospective seal or real commit, so
    the committed record is never touched.  On success the frozen structural delta
    is applied in place (preserving the root/nested observer/list identities) and
    both size mirrors are re-sealed at the fixed point.  A budget failure or a
    partial callback leaves bytes, mirrors and nested references untouched.
    """
    try:
        base = _plain_json_value(record)
        if type(base) is not dict:
            return False
        candidate = copy.deepcopy(base)          # plain data: no user copy hook
        mutate(candidate)                        # the ONE callback evaluation
        frozen = _plain_json_value(candidate)    # exclusive plain JSON
    except Exception:  # noqa: BLE001 - rejected before the committed record is touched
        return False
    if not _seal_record(frozen):
        return False
    try:
        dry = copy.deepcopy(base)
        _apply_frozen_delta(dry, frozen)
        if dry != frozen or not _seal_record(dry):
            return False
        if record_bytes(dry) != record_bytes(frozen):
            return False
        _apply_frozen_delta(record, frozen)
    except Exception:  # noqa: BLE001 - a delta that cannot commit is not recorded
        return False
    return _seal_record(record) and record_bytes(record) == record_bytes(frozen)


def _record(plan, resolved: dict, pre: dict, post: dict, checks: dict) -> dict:
    """The standard, bounded record of one committed 0x861 registration."""
    ref = plan['ref']
    reply = b''.join((word & 0xFFFFFFFF).to_bytes(4, 'little')
                     for word in fs_service_3ds.INIT_SDK_REPLY_WIRE_WORDS)
    return {
        'kind': KIND,
        'command': {
            'id': hex(COMMAND_ID), 'header': hex(plan['plan'].header),
            'sdk_version_observed': hex(plan['plan'].sdk_version),
            'sdk_version_persisted': False,
            'descriptor': hex(plan['plan'].descriptor),
            'raw_payload': hex(plan['plan'].raw_payload),
            'raw_payload_is_a_caller_pid_placeholder': True,
            'raw_payload_ignored': True,
            'request_sha256': _sha(plan['request_bytes']),
        },
        'trust': {
            'pid': resolved['pid'],
            'program_id': hex(plan['plan'].expected_program_id),
            'resolved_program_id': hex(resolved['program_id']),
            'program_id_is_u64': plan['plan'].expected_program_id > 0xFFFFFFFF,
            'program_id_matches_the_frozen_kernel_process_state': True,
            'program_id_source_is_independent_of_the_query': True,
            'pid_source': ('kernel ProcessIdentity synthetic pid (the calling process), '
                           'NOT the guest payload and NOT a handle'),
            'program_id_source': ('kernel ProcessState.program_id parsed from the REAL '
                                  'exheader local caps; resolved from the live graph'),
            'request_sha256': _sha(plan['request_bytes']),
        },
        'session': {
            'session_id': plan['session'].session_id,
            'server_session_id': plan['server_session'].session_id,
            'client_handle': plan['session'].handle,
            'program_id_before': None,
            'program_id_after': hex(ref.program_id),
            'program_id_u64_absolute_assignment': True,
            'program_id_truncated_to_u32': False,
            'second_session_untouched': True,
        },
        'server_session': {
            'bound_pid': hex(plan['server_session'].bound_pid),
            'bound_pid_is_unbound_ffffffff': plan['server_session'].bound_pid == 0xFFFFFFFF,
            'pid_bindings': plan['server_session'].pid_bindings,
            'srv_binding_created': False,
        },
        'reply': {
            'address': hex(plan['address']),
            'wire_words': [hex(word) for word in fs_service_3ds.INIT_SDK_REPLY_WIRE_WORDS],
            'payload_hex': reply.hex(), 'byte_length': REPLY_BYTES,
            'written_and_readback_verified': True,
            'request_span_bytes': REQUEST_BYTES,
            'request_tail_unchanged': True,
            'kernel_written_sha256': canonical_sha256(
                bytes(plan['primary'].kernel_written).hex()),
        },
        'fs_state': {
            'initialized': ref.initialized, 'archives': ref.archives,
            'sdk_version': ref.sdk_version, 'romfs_mounted': None,
            'file_io': None, 'filesystem_ready': False,
            'note': ('only ClientSlot.program_id is persisted (fs_user.h:39-55); the '
                     'SDK version word is logged and dropped (fs_user.cpp:1092-1104)'),
        },
        'counters': {
            'backend': {key: [pre['backend'][key], post['backend'][key]]
                        for key in ('rpc_received', 'replies_sent',
                                    'program_id_bindings')},
            'kernel_sync': {key: [pre['kernel_sync'][key], post['kernel_sync'][key]]
                            for key in ('answered', 'refused')},
            'session': {key: [pre['session'][key], post['session'][key]]
                        for key in ('requests_seen', 'replies_sent')},
            'server': {key: [pre['server'][key], post['server'][key]]
                       for key in ('requests_serviced',)},
            'requests_seen_charged_by_the_runner_only': True,
        },
        'boundary': {
            'pre_sha256': canonical_sha256(pre),
            'post_sha256': canonical_sha256(post),
            'post_is_expected': checks['post_is_expected'],
            'cpu_exact': checks['cpu_exact'],
            'full_tls_page_bytes_verified': checks['full_tls_page_bytes_verified'],
            'tls_slots_compared': len(pre['tls']['slots']),
            'tls_page_sha256': canonical_sha256(pre['tls']['slots']),
            'cmd_buffer_sha256': canonical_sha256(pre['tls']['cmd_buffer_hex']),
            'typed_session_refs_compared': len(pre['refs']),
            'process_program_id': [pre['process']['program_id'],
                                   post['process']['program_id']],
            'handles_transport_srv_changed': False,
            'cpu_other_registers_unchanged': True,
            'full_gp_cpsr_spsr_preserved': True,
        },
        'sdk_version_persisted': False,
        'initialized_set': False,
        'filesystem_ready': False,
        'source': fs_service_3ds.INIT_SDK_SOURCE,
        'observation_process': {
            'runner': 'tools/mhxx/evidence_run.py (exclusive attempt dir)',
            'formal_gate': True,
            'previous_round_process_note': (
                'the earlier fs:USER capture round is CaptureSemanticsObserved / '
                'EvidenceProcessIncomplete (see supervisor-evidence-status.md); it is '
                'NOT re-run or re-labelled here'),
        },
    }


_OBSERVERS: WeakKeyDictionary = WeakKeyDictionary()


def _saved_registers(uc, sp) -> dict:
    """The wrapper's own ``push {r4,lr}`` frame, read back from the guest stack."""
    try:
        raw = bytes(uc.mem_read(sp, 8))
    except UcError as error:
        return {'readable': False, 'error': bounded_error(error)}
    return {'readable': True, 'sp': sp,
            'r4': int.from_bytes(raw[0:4], 'little'),
            'lr': int.from_bytes(raw[4:8], 'little')}


def _register_observer(runner, uc, record, plan, spec=None) -> None:
    """Bind the READ-ONLY native witness of the pinned caller wrapper."""
    spec = spec if spec is not None else SDK_WRAPPER_SPEC
    base = plan['trap_pc']
    proof = _pinned_wrapper_bytes(uc, base, spec)
    if not proof['matches_pinned_wrapper']:
        raise RuntimeError('the executing caller routine is not the pinned '
                           + spec.source + ' wrapper (and/cmp/ldrge/pop)')
    bindings = _OBSERVERS.setdefault(runner, [])
    if len(bindings) >= BINDING_CAPACITY:
        raise RuntimeError('fs:USER registration observer capacity exceeded')
    stamp = runner.count
    watch = {'base': plan['primary'].slot_base + 0x80, 'size': 16, 'captures': [],
             'role': spec.watch_role}
    runner.watch_scope.bind(watch, stamp, (base + 12, spec.ops['ldrge']),
                            (base + 4, base + 24), kind='read',
                            key=(spec.watch_role, stamp))
    runner.reply_read_watches.append(watch)
    record.setdefault('observers', []).append(
        {'instructions': [], 'native_execution_witness': 'pending',
         'wrapper_source': spec.source,
         'frozen_wrapper_words': [hex(word) for word in spec.words],
         'frozen_literal': hex(spec.literal)})
    kernel, backend = plan['kernel'], plan['backend']
    session = plan['session']
    bindings.append({
        'record': record, 'plan': plan, 'kernel': kernel, 'uc': uc,
        'manager': plan['manager'], 'primary': plan['primary'],
        'backend': backend, 'ref': plan['ref'],
        # The LIVE registration provider/resolver of this backend.  A 0x862 plan
        # carries no registration field, but the witness must still bind (and
        # re-check) the ONE live provider identity, so the value is read from the
        # backend itself instead of from the operation plan.
        'registration': (plan.get('registration')
                         or getattr(backend, 'registration_backend', None)),
        'resolver': getattr(plan.get('registration')
                            or getattr(backend, 'registration_backend', None),
                            'resolver', None),
        'identity': kernel.process_identity,
        'state': kernel.process_state,
        'tls': plan['primary'].slot_base, 'base': base, 'stage': 0,
        'last_hook_count': None, 'frozen_lr': plan['frozen_lr'],
        'frozen_sp': plan['frozen_sp'],
        'stack': _saved_registers(uc, plan['frozen_sp']),
        'final_cpu': _cpu(uc), 'read_watch': watch, 'wrapper_proof': proof,
        'closed': False, 'first': None,
        # The complete strong-root set this witness re-checks on every hook (the
        # same roots the transaction froze).  Only the production binding sets
        # ``complete_roots``; the hand-built bindings of the fault rows are witness
        # role tests and do not claim root completeness.
        'complete_roots': True,
        'session': session, 'session_handle': session.handle,
        'handles': kernel.handles,
        'fs_handler': backend.fs_user_handler,
        'fs_filesystem': backend.filesystem_session_backend,
        'refs_map': backend.handoff_refs,
        'refs': tuple(sorted(backend.handoff_refs.values(),
                             key=lambda item: item.session_id)),
        'program_id': getattr(kernel.process_state, 'program_id', None),
        'spec': spec,
        'records_attr': spec.records_attr,
        'stop_reason': spec.stop_reason,
        'commit_note': spec.commit_note,
        'typed_session_kind': spec.kind,
        'priority_controller': getattr(backend, 'priority_controller', None),
        'expected_priority': (plan.get('plan').expected_priority
                              if getattr(plan.get('plan'), 'expected_priority', None)
                              is not None
                              else getattr(backend, 'fs_user_priority', None)),
        'contexts': getattr(kernel.thread_manager, 'contexts', None),
        'waits_map': getattr(kernel.thread_manager, 'waits', None),
        'backing_waiters': getattr(kernel.thread_manager, 'backing_waiters', None),
        'threads_map': getattr(kernel.thread_manager, 'threads', None),
    })


def _observer_stop(runner, binding, observer, reason) -> None:
    """Post-commit witness failure: the transaction stays committed (no rollback)."""
    binding['closed'] = True
    observer['incomplete_reason'] = bounded_error_text(reason)
    record = binding['record']
    record['observer_truncated'] = True
    projected = None
    with contextlib.suppress(Exception):
        mirror = ('linearization', 'record_bytes') if isinstance(
            record.get('linearization'), dict) else None
        projected = _record_bytes_projected(record, mirror)
    runner.stop(binding.get('stop_reason')
                or SDK_WRAPPER_SPEC.stop_reason,
                {'terminal': True, 'transaction_committed': True, 'guest_resumed': True,
                 'reason': observer['incomplete_reason'],
                 'prospective_record_bytes': projected,
                 'record_bound_ok': (projected is not None
                                     and projected < MAX_RECORD_BYTES),
                 'record_sha256': canonical_sha256(record),
                 'note': (binding.get('commit_note') or SDK_WRAPPER_SPEC.commit_note)})


def bounded_error_text(value) -> str:
    try:
        return record_bound.bounded_text(str(value))[:400]
    except Exception:  # noqa: BLE001 - a hostile __str__ cannot raise out of a report
        return 'observer_reason_unprintable'


def _record_bytes_projected(record, mirror=None) -> int:
    if mirror is not None:
        record[mirror[0]][mirror[1]] = record_bytes(record)
    record['serialized_bytes'] = record_bytes(record)
    return record_bytes(record)


class _ObserverError(RuntimeError):
    pass


def _check_identity(binding, runner, uc) -> None:
    kernel = runner.kernel
    if kernel is None:
        raise _ObserverError('observer_kernel_missing')
    manager = kernel.thread_manager
    if (binding['kernel'] is not kernel or binding['uc'] is not uc
            or binding['manager'] is not manager
            or binding['primary'] is not getattr(kernel, 'thread_state', None)):
        raise _ObserverError('observer_strong_identity_changed')
    if manager is not None:
        if (manager.current_id != binding['primary'].thread_id
                or manager.status.get(manager.current_id) != 'Running'):
            raise _ObserverError('observer_current_owner_not_the_running_primary')
    if (kernel.fs_user_backend is not binding['backend']
            or binding['backend'].registration_backend is not binding['registration']
            or getattr(binding['registration'], 'resolver', None) is not binding['resolver']
            or kernel.process_identity is not binding['identity']
            or kernel.process_state is not binding['state']):
        raise _ObserverError('observer_private_root_replaced')
    if binding['backend'].handoff_refs.get(
            binding['plan']['server_session'].session_id) is not binding['ref']:
        raise _ObserverError('observer_typed_ref_replaced')
    if (binding['primary'].slot_base != binding['tls']
            or uc.cpr_read(15, 0, 13, 0, 3, 0, False) != binding['tls']):
        raise _ObserverError('observer_tls_geometry_changed')
    if binding.get('complete_roots') is True:
        _check_complete_roots(binding, kernel)


def _check_complete_roots(binding, kernel) -> None:
    """The witness re-checks the SAME complete strong-root set as the transaction.

    Only the production binding declares ``complete_roots``; the hand-built fault
    rows of the observer test are witness-role tests and do not claim it.
    """
    handles = binding['handles']
    manager = kernel.thread_manager
    backend = binding['backend']
    if handles.lookup(binding['session_handle']) is not binding['session']:
        raise _ObserverError('observer_client_handle_does_not_resolve')
    if (backend.fs_user_handler is not binding['fs_handler']
            or backend.filesystem_session_backend is not binding['fs_filesystem']):
        raise _ObserverError('observer_fs_member_replaced')
    if getattr(backend, 'priority_controller', None) is not binding.get(
            'priority_controller'):
        raise _ObserverError('observer_priority_controller_replaced')
    if getattr(backend, 'fs_user_priority', None) != binding.get('expected_priority'):
        raise _ObserverError('observer_fs_service_priority_changed')
    if backend.handoff_refs is not binding['refs_map']:
        raise _ObserverError('observer_typed_ref_map_replaced')
    live_refs = tuple(sorted(backend.handoff_refs.values(),
                             key=lambda item: item.session_id))
    if (len(live_refs) != len(binding['refs'])
            or any(live is not frozen
                   for live, frozen in zip(live_refs, binding['refs']))):
        raise _ObserverError('observer_typed_ref_replaced')
    if getattr(kernel.process_state, 'program_id', None) != binding['program_id']:
        raise _ObserverError('observer_process_program_id_changed')
    if (getattr(manager, 'contexts', None) is not binding['contexts']
            or getattr(manager, 'waits', None) is not binding['waits_map']
            or getattr(manager, 'backing_waiters', None)
            is not binding['backing_waiters']
            or getattr(manager, 'threads', None) is not binding['threads_map']):
        raise _ObserverError('observer_thread_manager_container_replaced')


def observe(runner, uc, pc, size) -> None:
    """Per-code-hook READ-ONLY witness of the pinned 0x861 caller wrapper."""
    bindings = _OBSERVERS.get(runner)
    if not bindings:
        return
    for binding in bindings:
        if binding['closed']:
            continue
        observer = binding['record']['observers'][0]
        if all(item is not binding['record']
               for item in getattr(runner, binding.get('records_attr')
                                   or SDK_WRAPPER_SPEC.records_attr, ())):
            binding['closed'] = True
            continue
        try:
            _check_identity(binding, runner, uc)
            current = runner.count
            if (binding['last_hook_count'] is not None
                    and current <= binding['last_hook_count']):
                raise _ObserverError('code_hook_counter_not_increasing')
            binding['last_hook_count'] = current
            _observe_wrapper(runner, uc, pc, size, binding, observer)
        except _ObserverError as error:
            _observer_stop(runner, binding, observer, str(error))
            return
        except Exception as error:  # noqa: BLE001 - an unreadable witness is incomplete
            _observer_stop(runner, binding, observer,
                           'observer_error:' + bounded_error(error))
            return


def _observe_wrapper(runner, uc, pc, size, binding, observer) -> None:
    base = binding['base']
    stage = binding['stage']
    spec = binding.get('spec') or SDK_WRAPPER_SPEC
    ops = spec.ops
    if stage == 0:
        if pc != base + 4 or size != 4:
            raise _ObserverError('first_hook_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != ops['and']:
            raise _ObserverError('first_hook_bytes_changed')
        live = _cpu(uc)
        if live != binding['final_cpu']:
            raise _ObserverError('first_hook_cpu_differs_from_committed_final')
        stack = _saved_registers(uc, uc.reg_read(arm.UC_ARM_REG_SP))
        if not stack.get('readable'):
            raise _ObserverError('caller_stack_unreadable')
        if stack['lr'] != binding['frozen_lr']:
            raise _ObserverError('caller_stack_lr_is_not_the_frozen_caller_lr')
        # The wrapper's own `str r2,[r4,#0x80]!` rewrites r4 (write-back), so the
        # saved r4 is restored by the closing POP, not equal at this hook.
        if uc.reg_read(arm.UC_ARM_REG_R0) != 0:
            raise _ObserverError('transport_result_is_not_zero')
        binding['first'] = {'pc': pc, 'hook_count': runner.count,
                            'caller_lr': stack['lr'], 'saved_r4': stack['r4']}
        _append(observer, {'role': 'svc_return_transport_result', 'pc': pc,
                           'raw_hex': ops['and'].hex(), 'mode': 'arm',
                           'hook_count': runner.count, 'r0': 0,
                           'architecture_sha256': canonical_sha256(live),
                           'committed_final_cpu_sha256': canonical_sha256(
                               binding['final_cpu']),
                           'tls_base': live['tpidruro'],
                           'caller_lr_from_guest_stack': stack['lr'],
                           'frozen_caller_lr': binding['frozen_lr'],
                           'stack_matches_frozen_caller_lr': True,
                           'independent': True})
        binding['stage'] = 1
        return
    if stage == 1:
        if pc != base + 8 or size != 4:
            raise _ObserverError('second_hook_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != ops['cmp']:
            raise _ObserverError('second_hook_bytes_changed')
        if uc.reg_read(arm.UC_ARM_REG_R1) != 0:
            raise _ObserverError('negative_result_test_value_not_zero')
        _append(observer, {'role': 'negative_result_test', 'pc': pc,
                           'raw_hex': ops['cmp'].hex(), 'mode': 'arm',
                           'hook_count': runner.count, 'r1': 0,
                           'claim': 'decision_proven_by_the_next_hook'})
        binding['stage'] = 2
        return
    if stage == 2:
        if pc != base + 12 or size != 4:
            raise _ObserverError('result_word_load_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != ops['ldrge']:
            raise _ObserverError('result_word_load_bytes_changed')
        cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
        if ((cpsr >> 31) & 1) != ((cpsr >> 28) & 1):
            raise _ObserverError('ldrge_condition_is_not_true')
        expected = int.from_bytes(bytes(uc.mem_read(binding['tls'] + 0x84, 4)),
                                  'little')
        _append(observer, {'role': 'result_word_load', 'pc': pc,
                           'raw_hex': ops['ldrge'].hex(), 'mode': 'arm',
                           'hook_count': runner.count,
                           'tls_offset': 0x84, 'loaded_address': hex(binding['tls'] + 0x84),
                           'expected_loaded_value': expected,
                           'ge_condition_true': True,
                           'readback_deferred_to_next_hook': True})
        binding['stage'] = 3
        return
    if stage == 3:
        if pc != base + 16 or size != 4:
            raise _ObserverError('closing_pop_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != ops['pop']:
            raise _ObserverError('closing_pop_bytes_changed')
        watch = binding['read_watch']
        captures = [capture for capture in watch['captures']
                    if capture.get('pc') == base + 12
                    and capture.get('address') == hex(binding['tls'] + 0x84)
                    and capture.get('size') == 4]
        if len(captures) != 1 or watch.get('writer_verified') is not True:
            raise _ObserverError('native_result_word_read_event_missing')
        capture = captures[0]
        value = capture.get('value')
        if type(value) is not int or value != 0:
            raise _ObserverError('result_word_read_value_not_zero')
        if uc.reg_read(arm.UC_ARM_REG_R0) != value:
            raise _ObserverError('result_word_destination_readback_mismatch')
        observer['dataloads'] = [{'role': watch['role'], 'base': hex(watch['base']),
                                  'size': watch['size'], 'captures': watch['captures'][:4]}]
        observer['dataloads_are_real_mem_reads'] = True
        _append(observer, {'role': 'result_word_readback', 'pc': pc,
                           'raw_hex': ops['pop'].hex(), 'mode': 'arm',
                           'hook_count': runner.count,
                           'read_event_pc': capture.get('pc'),
                           'read_event_address': capture.get('address'),
                           'read_event_size': capture.get('size'),
                           'destination_holds_the_read_value': True,
                           'destination_register_value': value,
                           'pop_execution_claimed': False,
                           'claim': 'the LDRGE read is closed; the POP is not claimed'})
        binding['stage'] = 4
        return
    if stage == 4:
        caller_lr = binding['first']['caller_lr']
        expected_pc = caller_lr & 0xFFFFFFFE
        expected_mode = 'thumb' if caller_lr & 1 else 'arm'
        mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
        if pc != expected_pc:
            raise _ObserverError('caller_follow_pc_mismatch')
        if mode != expected_mode:
            raise _ObserverError('caller_follow_mode_mismatch')
        if uc.reg_read(arm.UC_ARM_REG_R4) != binding['first']['saved_r4']:
            raise _ObserverError('caller_follow_r4_not_restored')
        if size != (2 if mode == 'thumb' else 4):
            raise _ObserverError('caller_follow_size_wrong_for_mode')
        _append(observer, {'role': 'caller_follow_hook', 'pc': pc, 'mode': mode,
                           'size': size,
                           'raw_hex': bytes(uc.mem_read(pc, size)).hex(),
                           'hook_count': runner.count,
                           'expected_pc_from_saved_caller_lr': hex(expected_pc),
                           'r4_restored': True,
                           'pop_effect_proven_by_pc': True,
                           'pop_execution_claimed': False,
                           'saved_caller_lr': hex(caller_lr),
                           'trap_time_lr_overwritten_by_wrapper_bl': hex(
                               binding['frozen_lr']),
                           'note': ('the follow hook is exactly the PC the POP loads '
                                    'from the guest stack; the POP itself is not claimed '
                                    'as an executed instruction')})
        observer['native_execution_witness'] = 'all_roles_and_next_hook_readback_confirmed'
        observer['wrapper_prologue'] = binding['wrapper_proof']
        observer['all_code_bytes_match_pinned_wrapper'] = True
        binding['stage'] = 5
        binding['closed'] = True
        _record_bytes_projected(
            binding['record'],
            ('linearization', 'record_bytes')
            if isinstance(binding['record'].get('linearization'), dict) else None)
        if not _record_bound_ok(binding['record']):
            raise _ObserverError('record_exceeds_the_64KiB_bound')


def finalize(runner) -> None:
    """A run that stops before the follow hook must NOT claim a native witness."""
    bindings = _OBSERVERS.get(runner)
    if not bindings:
        return
    open_bindings = [binding for binding in bindings if not binding['closed']]
    for binding in open_bindings:
        binding['closed'] = True

        def _mark_open(target, _observer_index=0) -> None:
            target['observers'][_observer_index]['incomplete_reason'] = (
                'run_ended_before_the_caller_follow_hook')
            target['observer_truncated'] = True

        # Post-commit metadata: prospective budget first, then a fixed-point
        # re-seal of BOTH size mirrors; an unrecordable marker leaves the legal
        # committed record untouched (the stop detail still reports it).
        _postcommit_mutate(binding['record'], _mark_open)
    if not open_bindings:
        return
    if runner.stop_category in ('fs_user_registration_postcommit_observation_failed',
                                'fs_user_registration_transaction_rolled_back',
                                'fs_user_registration_transaction_rollback_failed',
                                'fs_user_priority_postcommit_observation_failed',
                                'fs_user_priority_transaction_rolled_back',
                                'fs_user_priority_transaction_rollback_failed'):
        return
    first = open_bindings[0]
    runner.stop(first.get('stop_reason') or SDK_WRAPPER_SPEC.stop_reason,
                {'terminal': True, 'transaction_committed': True, 'guest_resumed': True,
                 'reason': 'run_ended_before_the_caller_follow_hook',
                 'open_bindings': len(open_bindings),
                 'record_sha256': canonical_sha256(first['record']),
                 'note': ((first.get('commit_note') or SDK_WRAPPER_SPEC.commit_note)
                          + '; the run ended before the caller follow hook, so the '
                            'native witness is incomplete and this is a tool error')})


def _append(observer, entry, binding=None) -> None:
    if len(observer['instructions']) >= BINDING_CAPACITY * 2:
        raise _ObserverError('observer_instruction_capacity')
    observer['instructions'].append(entry)


def record(runner) -> dict | None:
    records = getattr(runner, 'fs_user_registration_records', None)
    if not records:
        return None
    backend = runner.kernel.fs_user_backend if runner.kernel is not None else None
    return {
        'kind': 'fs_user_sdk_registration',
        'profile': getattr(runner.kernel, 'fs_user_init', 'none'),
        'registration_backend': (None if backend is None else
                                 fs_service_3ds.registration_record(
                                     backend.registration_backend)),
        'transactions': [copy.deepcopy(record_item) for record_item in records],
        'transaction_count': len(records),
        'capacity': RECORD_CAPACITY,
        'note': ('one record per committed 0x861 registration; the SDK version word is '
                 'recorded as an observed request value and never persisted'),
    }
