"""Deferred (stopped-engine) transactions for the typed ``ndm:u`` lifecycle.

This module is the ONLY place that turns an ``ndm:u`` ``srv: GetServiceHandle``
(command 5) or an ``SVC 0x23`` close of an owned ``ndm:u`` client session into
real state.  The accepted APT:A path (``service_handles_boot.answer_get_service``
and the synchronous close) is NOT touched and is never taken here.

Flow for both kinds (``request`` inside the real SVC hook, ``apply_transition``
outside ``emu_start`` in :func:`thread_boot.run_engine`):

1. ``request`` is READ-ONLY: it re-runs ``service_handles_3ds.prepare`` (pure),
   proves the live trap/session/ACL/TLS scene, freezes the private strong roots
   and the full ``pre`` boundary, then calls ``uc.emu_stop()``.  NO session, NO
   namespace entry and NO guest byte is created at this point; only the receive
   fact (``session.requests_seen``) has been recorded by the runner.
2. ``apply_transition`` re-validates the staged plan against the LIVE objects
   (identity ``is`` checks and frozen values), freezes an independent ``pre``
   boundary, takes the opaque UC recovery context and the root-slot undo table,
   then performs the source action exactly once:

   * get: connect a real client/server pair that inherits the SAME typed
     backend object, ``active_sessions + 1`` / ``total_connections + 1``, then
     allocate the real namespace handle, write the real 16-byte MOVE reply
     ``[0x50042, 0, 0x10, h]`` and read it back fresh, mark the kernel-written
     TLS bytes, set ``R0 = 0`` (transport) / ``PC = trap + 4``, then charge the
     completion counters exactly once;
   * close: only an owned, open ``ClientSession`` of this endpoint, then the
     real handle close, the transport slot release (``active_sessions - 1``),
     the server-map removal and the disconnect counter.

3. Every failure after the ``pre`` boundary is rolled back completely (model
   fields, containers, ``_next_handle``, connection/lease counters, the 16
   guest bytes and the actual CPU/CP15 state) and CONTAINED: the original error
   is bounded and never replaced, ``context_restore`` runs in a ``finally``,
   the recovery boundary + strong roots are re-read, and the verdict is
   ``transaction_committed = False`` only when that restore is confirmed -
   otherwise ``None`` (unknown).  No guest step is invented and no error
   ``Result`` is sent to the guest.
4. On success ONE bounded record (<= 8 live) is appended after the model and
   CPU commit, with a fresh post-record/`final` readback, then the strong native
   observer is published for the REAL original instruction bytes
   (``0x12E550..0x12E564``: ``ands`` / ``bmi`` / ``ldr reply_word3`` /
   ``str outptr`` / ``ldr reply_word1``) read-only from the pinned image.
"""
from __future__ import annotations

import contextlib
import copy
import hashlib
import json
import struct
from typing import Any, cast
from weakref import WeakKeyDictionary

import apt_mutex_reacquire_record as record_bound
import exclusive_boot
import handle_boot
import service_endpoint_3ds
import service_handles_3ds
import thread_boot
from unicorn import arm_const as arm
from unicorn.unicorn import UcContext, UcError

KIND_GET = 'ndm_get_service_handle'
KIND_CLOSE = 'ndm_close_client_session'
KINDS = (KIND_GET, KIND_CLOSE)
RECORD_CAPACITY = 8
BINDING_CAPACITY = 8
MAX_RECORD_BYTES = record_bound.MAX_RECORD_BYTES
OBSERVER_HEADROOM_BYTES = record_bound.OBSERVER_HEADROOM_BYTES
record_bytes = record_bound.record_bytes
bounded_error = record_bound.bounded_error
canonical_sha256 = record_bound.canonical_sha256

#: Real bytes of the pinned srv helper continuation (read-only from
#: ``references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin``,
#: pc = file_off + 0x100000, addresses 0x12E550..0x12E564 in this order):
#:   ands r1, r0, #0x80000000 ; bmi 0x12E564 ; ldr r0,[r4,#0xC] ;
#:   str r0,[r5] ; ldr r0,[r4,#4] ; (pop {r4,r5,r6,r7,r8,pc})
HANDLER_ADDRESS = 0x12E550
HANDLER_WORDS = (0xE2101102, 0x4A000002, 0xE594000C, 0xE5850000, 0xE5940004)
HANDLER_RAW = b''.join(word.to_bytes(4, 'little') for word in HANDLER_WORDS)
HANDLER_SOURCE = ('references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin '
                  'pc 0x12E550-0x12E564 (read-only decode; ands/bmi, NOT cmp/blt)')
POST_POP_RAW = bytes.fromhex('f081bde8')     # 0x12E564 pop {r4,r5,r6,r7,r8,pc}
#: The rest of the same pinned helper, 0x12E514..0x12E54C (before the svc). The
#: `bl` at 0x12E53C is a PC-relative call to the pinned name writer at 0x12E5E0,
#: so a relocated copy must differ ONLY there; the observer accepts that one
#: word when its opcode is a BL and records the actual target.
HELPER_PROLOGUE = (
    (0x12E514, 0xE92D41F0),   # push {r4,r5,r6,r7,r8,lr}
    (0x12E518, 0xE1A05000),   # mov r5, r0        (the caller out pointer)
    (0x12E51C, 0xE1A06002),   # mov r6, r2        (declared name length)
    (0x12E520, 0xE1A07003),   # mov r7, r3        (flags)
    (0x12E524, 0xEE1D4F70),   # mrc p15,0,r4,c13,c0,3 (own TLS base)
    (0x12E528, 0xE59F0038),   # ldr r0,[pc,#0x38] = 0x00050100
    (0x12E52C, 0xE2844080),   # add r4, r4, #0x80 (command buffer)
    (0x12E530, 0xE2842004),   # add r2, r4, #4
    (0x12E534, 0xE5840000),   # str r0, [r4]
    (0x12E538, 0xE1A00002),   # mov r0, r2
    (0x12E53C, 0xEB000027),   # bl 0x12E5E0 (name writer; relocated in a copy)
    (0x12E540, 0xE59F0024),   # ldr r0,[pc,#0x24] = srv session handle slot
    (0x12E544, 0xE1C460FC),   # strd r6, r7, [r4, #0xC]
    (0x12E548, 0xE5900000),   # ldr r0, [r0]
)
HELPER_PROLOGUE_RELOCATED_BL_OFFSET = 0x12E53C - 0x12E514
NAME_WRITER_SOURCE = ('references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin '
                      'pc 0x12E5E0-0x12E5F0 (real 8-byte name copy, bx lr)')
NAME_WRITER_WORDS = (0xE5912000, 0xE5913004, 0xE5802000, 0xE5803004, 0xE12FFF1E)

SVC32_RAW = bytes.fromhex('320000ef')
SVC23_RAW = bytes.fromhex('230000ef')   # svc #0x23 (CloseHandle)


def _checkpoint(stage):
    """Fault-injection boundary; never touches model or CPU."""


def architecture_snapshot(uc):
    record = thread_boot.snapshot(uc)
    record['spsr'] = uc.reg_read(arm.UC_ARM_REG_SPSR)
    return record


def _sha(data) -> str:
    return hashlib.sha256(bytes(data)).hexdigest()


def _masks(ts):
    """The two TLS provenance masks as immutable bytes (no object reference kept)."""
    return {'initialized': bytes(ts.initialized), 'kernel_written': bytes(ts.kernel_written)}


def _threads(manager):
    if manager is None:
        return {'manager': None}
    return {'current_id': manager.current_id, 'threads': tuple(sorted(manager.threads)),
            'status': tuple(sorted(manager.status.items())),
            'priorities': tuple(sorted(manager.priorities.items())),
            'nominal': tuple(sorted(manager.nominal_priorities.items())),
            'held': tuple((tid, tuple(id(item) for item in thread.held_mutexes))
                          for tid, thread in sorted(manager.threads.items())),
            'waits': tuple(sorted(manager.waits)),
            'contexts': id(manager.contexts)}


def _group(manager):
    """Real peer/Group wait state per waiter: wait/context identity, every backing
    identity and every reverse inner dict (data only, read from the live objects)."""
    if manager is None:
        return ('no_thread_manager',)
    rows = []
    for tid, wait in sorted(manager.waits.items()):
        context = getattr(wait, 'context', None)
        backings = getattr(wait, 'backings', None)
        if backings is None:
            single = getattr(wait, 'backing', None)
            backings = () if single is None else (single,)
        refs = tuple(getattr(wait, 'refs', ()) or ())
        reverse = []
        for backing in backings:
            table = getattr(backing, 'reverse', None)
            reverse.append(tuple(sorted((str(key), tuple(sorted(str(id(value)) for value in members)))
                                        for key, members in table.items()))
                           if isinstance(table, dict) else None)
        rows.append((tid, id(wait), id(context) if context is not None else None,
                     tuple(id(backing) for backing in backings),
                     tuple(sorted(str(id(ref)) for ref in refs)), tuple(reverse)))
    return tuple(rows)


def _handles(kernel):
    handles = kernel.handles
    return {'capacity': handles.capacity, 'created': handles.created,
            'closed': handles.closed, 'open': handles.open_count,
            'next_handle': handles._next_handle, 'objects_identity': id(handles.objects),
            'objects': tuple(sorted((key, type(obj).__name__, id(obj), bool(obj.closed))
                                    for key, obj in handles.objects.items()))}


def _transport(entry):
    port = entry.transport
    return {'identity': id(port), 'backend_identity': id(port.server_backend),
            'active': port.active_sessions, 'open': port.open_sessions,
            'maximum': port.max_sessions, 'total': port.total_connections,
            'refused': port.refused_connections, 'rollbacks': port.rollbacks,
            'sessions_identity': id(port.sessions),
            'sessions': tuple(sorted((id(client), id(server), client.handle,
                                      bool(client.closed), bool(server.closed))
                                     for client, server in port.sessions)),
            'pending': tuple(id(server) for server in port.pending_sessions)}


def _backend(backend):
    return {'identity': id(backend), 'type': backend.type,
            'service_name': backend.service_name,
            'sessions_identity': id(backend.server_sessions),
            'sessions': tuple(sorted(backend.server_sessions)),
            'handed': tuple(sorted(backend.handed_server_sessions)),
            'connected': tuple(sorted(backend.connected_clients)),
            'counters': (backend.requests_received, backend.replies_sent,
                         backend.refused_requests, backend.disconnect_count),
            'high_water': backend.session_high_water,
            'commands_implemented': tuple(backend.commands_implemented),
            'labels': tuple(sorted(backend.known_command_labels)),
            # The NDM daemon-state object, when the endpoint has one at all; a
            # typed fs:USER backend has no such member and reports None here.
            'daemon_identity': (id(backend.daemon_state)
                                if getattr(backend, 'daemon_state', None) is not None else None)}


def _srv(service):
    return {'identity': id(service), 'requests': service.requests_received,
            'replies': service.replies_sent, 'refused': service.refused_requests,
            'registry_identity': id(service.notification_registry)}


def boundary(runner, uc, plan) -> dict:
    """Full data-only boundary snapshot (no live object is referenced from it)."""
    kernel = plan['kernel']
    ts = plan['primary']
    session, server = plan['session'], plan['session_server']
    return {
        'kind': plan['kind'],
        'cpu': architecture_snapshot(uc),
        'handles': _handles(kernel),
        'transport': _transport(plan['entry']),
        'backend': _backend(plan['backend']),
        'srv': _srv(plan['srv_service']),
        'scheduler': _threads(plan['manager']),
        'group': _group(plan['manager']),
        'session': {'client_identity': id(session), 'server_identity': id(server),
                    'client_handle': session.handle, 'client_closed': bool(session.closed),
                    'server_closed': bool(server.closed),
                    'requests_seen': session.requests_seen,
                    'replies_sent': session.replies_sent,
                    'requests_serviced': server.requests_serviced,
                    'bound_pid': server.bound_pid, 'pid_bindings': server.pid_bindings},
        'entry_moves': len(plan['entry'].moves),
        'entry_closed_history': len(plan['entry'].closed_clients),
        'tls': {'slot_base': ts.slot_base, 'slot_size': ts.slot_size,
                'slot_index': ts.slot_index, 'initialized_sha': _sha(ts.initialized),
                'kernel_written_sha': _sha(ts.kernel_written),
                'reply16_sha': _sha(uc.mem_read(plan['address'], 16))},
        'registry': tuple(sorted(kernel.service_registry)),
    }


def _peer_objects(manager):
    """The LIVE peer objects + the REAL context/reverse sources of the manager.

    ``context`` is ``manager.contexts[tid]`` (the kernel's saved context), never
    the wait's own copy; the reverse table is ``manager.backing_waiters[backing]``
    (the actual inner dict), never a per-backing attribute.
    """
    if manager is None:
        return ()
    contexts = getattr(manager, 'contexts', None) or {}
    backing_waiters = getattr(manager, 'backing_waiters', None) or {}
    rows = []
    for tid, thread in sorted(manager.threads.items()):
        wait = manager.waits.get(tid)
        context = contexts.get(tid)
        wait_context = getattr(wait, 'context', None) if wait is not None else None
        refs = tuple(getattr(wait, 'refs', ()) or ()) if wait is not None else ()
        if wait is None:
            backings = ()
        else:
            backings = tuple(getattr(wait, 'backings', ()) or ()) or (
                (getattr(wait, 'backing', None),)
                if getattr(wait, 'backing', None) is not None else ())
        reverse = tuple((backing, backing_waiters.get(backing)) for backing in backings)
        indices = []
        for backing in backings:
            index = None
            member_index = getattr(wait, 'member_index', None)
            if callable(member_index):
                try:
                    index = member_index(backing)
                except Exception:  # noqa: BLE001 - an unreadable index is recorded as None
                    index = None
            indices.append(index)
        retained: tuple | None = ()
        retained_counts = getattr(wait, 'retained_counts', None)
        if callable(retained_counts):
            try:
                counts = retained_counts()
                retained = tuple(int(count) for count in cast(Any, counts))
            except Exception:  # noqa: BLE001
                retained = None
        rows.append({'tid': tid, 'thread': thread, 'wait': wait, 'context': context,
                     'wait_context': wait_context,
                     'context_is_manager_context': (context is wait_context
                                                    if wait is not None else context is None),
                     'refs': refs, 'backings': backings, 'reverse': reverse,
                     'member_indices': tuple(indices), 'retained': retained,
                     'wait_kind': getattr(wait, 'wait_kind', None) if wait is not None else None})
    return tuple(rows)


def _peer_projection(rows) -> tuple:
    """Data-only projection: identities + every inner-dict member and member index."""
    out = []
    for row in rows:
        inner = []
        for backing, table in row['reverse']:
            inner.append((id(backing),
                          None if table is None else id(table),
                          None if table is None else
                          tuple(sorted((tid, id(wait)) for tid, wait in table.items())),
                          None if table is None else len(table)))
        out.append((row['tid'], id(row['thread']),
                    id(row['wait']) if row['wait'] is not None else None,
                    id(row['context']) if row['context'] is not None else None,
                    row['context_is_manager_context'],
                    tuple(id(ref) for ref in row['refs']),
                    tuple(id(backing) for backing in row['backings']),
                    tuple(inner), row['member_indices'], row['retained'], row['wait_kind']))
    return tuple(out)


def _fs_private_roots(backend):
    """The LIVE private FS members: the injected handler, the future filesystem
    backend, the typed-ref map and every typed ref that exists NOW.

    Only the FS endpoint has them; the NDM endpoint contributes nothing, so its
    frozen/live root schema stays exactly as accepted.  The refs are keyed by
    their session id and their identity + observable fields are frozen, so an
    equal-valued replacement of ANY of them is a real mismatch, never "the same
    value so nothing happened".
    """
    objects: dict = {}
    values: dict = {}
    if backend is None or not hasattr(backend, 'fs_user_handler'):
        return objects, values
    handler = backend.fs_user_handler
    filesystem = backend.filesystem_session_backend
    refs_map = getattr(backend, 'handoff_refs', None)
    objects['fs_user_handler'] = handler
    objects['fs_filesystem_backend'] = filesystem
    objects['fs_refs_map'] = refs_map
    if refs_map is not None:
        for session_id, ref in sorted(refs_map.items()):
            objects[f'fs_ref:{session_id}'] = ref
            values[f'fs_ref_fields:{session_id}'] = (
                id(ref), ref.program_id, ref.initialized, ref.archives,
                ref.sdk_version, ref.bound_pid,
                id(ref.client_session), id(ref.server_session),
                bool(ref.client_session.closed) if ref.client_session is not None else None)
    return objects, values


def live_roots(kernel, runner, uc, plan, handle=None) -> dict:
    """Re-derive EVERY strong root from the LIVE graph by lookup (never from the plan)."""
    plan_kind = plan['kind']
    endpoint = endpoint_of(plan)
    manager = runner.kernel.thread_manager if runner is not None else None
    primary = kernel.thread_state
    handles = kernel.handles
    entry = kernel.service_registry.get(endpoint.service_name)
    transport = entry.transport if entry is not None else None
    backend = transport.server_backend if transport is not None else None
    srv_service = kernel.srv_service()
    registry = getattr(srv_service, 'notification_registry', None)
    pid = kernel.process_identity.pid if kernel.process_identity is not None else None
    record = registry.records.get(pid) if registry is not None else None
    srv_handle = plan.get('srv_handle') if plan_kind == endpoint.kind_get else plan.get('srv_handle')
    srv_session = (handles.lookup(srv_handle)
                   if handles is not None and type(srv_handle) is int else None)
    close_handle = plan.get('handle') if plan_kind == endpoint.kind_close else None
    close_session = (handles.lookup(close_handle)
                     if handles is not None and type(close_handle) is int else None)
    peers = _peer_objects(manager)
    objects = {
        'kernel': kernel, 'runner': runner, 'uc': uc,
        'manager': manager, 'primary': primary,
        'manager_primary': getattr(manager, 'primary', None),
        'handles': handles, 'objects_map': getattr(handles, 'objects', None),
        'process_identity': kernel.process_identity,
        'srv_service': srv_service, 'srv_registry': registry, 'srv_record': record,
        'srv_session': srv_session,
        'entry': entry, 'transport': transport, 'backend': backend,
        'sessions_map': getattr(backend, 'server_sessions', None),
        'sessions_list': getattr(transport, 'sessions', None),
        'moves_list': getattr(entry, 'moves', None),
        'closed_list': getattr(entry, 'closed_clients', None),
        'handed_list': getattr(backend, 'handed_server_sessions', None),
        'connected_list': getattr(backend, 'connected_clients', None),
        'kernel_writes': getattr(primary, 'kernel_writes', None),
        'srv_port': kernel.named_ports.get('srv:'),
        'contexts': getattr(manager, 'contexts', None),
        'backing_waiters': getattr(manager, 'backing_waiters', None),
        'waits_map': getattr(manager, 'waits', None),
        'threads_map': getattr(manager, 'threads', None),
        'close_session': close_session,
        'close_server': getattr(close_session, 'server_session', None),
        'peers': peers,
    }
    fs_objects, fs_values = _fs_private_roots(backend)
    objects.update(fs_objects)
    values = {
        'pid': pid,
        'peer_wait_contexts_match_manager': all(
            row['context_is_manager_context'] for row in peers),
        f'backend_is_the_single_{endpoint.name}_backend': backend is endpoint.backend_of(kernel),
        'registry_entry_is_live_entry': (kernel.service_registry.get(endpoint.service_name)
                                         is entry),
        'named_ports_keys': tuple(sorted(kernel.named_ports)),
        'profile': kernel.service_handles,
        'primary_is_thread_state': primary is kernel.thread_state,
        'primary_in_manager': (manager is not None and manager.owns(primary)
                               if hasattr(manager, 'owns') else None),
        'manager_primary_is_primary': (manager is None and primary is None)
                                      or (getattr(manager, 'primary', None) is primary),
        'current_running': getattr(manager, 'current_id', None),
        'primary_status': (getattr(manager, 'status', {}) or {}).get(getattr(primary, 'thread_id', None)),
        'geometry': (getattr(primary, 'slot_base', None), getattr(primary, 'slot_size', None),
                     getattr(primary, 'slot_index', None)),
        'tls_base_programmed': (uc.cpr_read(15, 0, 13, 0, 3, 0, False) == primary.slot_base
                                if primary is not None and uc is not None else None),
        'srv_handle': srv_handle,
        'srv_session_handle': getattr(srv_session, 'handle', None),
        'session_is_srv_client': (srv_session is not None
                                  and getattr(srv_session, 'port', None)
                                  is kernel.named_ports.get('srv:')),
        'handle': handle if handle is not None else plan.get('handle'),
        'acl_sha': (None if record is None else
                    _sha(record.acl['registered_raw_hex']
                         if isinstance(record.acl['registered_raw_hex'], bytes)
                         else bytes.fromhex(record.acl['registered_raw_hex']))),
        'record_pid': None if record is None else getattr(record, 'pid', pid),
        'address': plan.get('address'),
        'known20_sha': _sha(plan['request_bytes']) if plan.get('request_bytes') is not None else None,
        'masks': (None if primary is None else _sha(bytes(primary.initialized) + b'|'
                                                    + bytes(primary.kernel_written))),
        'trap': (plan.get('trap_pc'), plan.get('trap_mode'), plan.get('trap_size'),
                 bytes(plan['trap_raw']).hex() if plan.get('trap_raw') else None),
        'next_raw_sha': _sha(plan['next_raw']) if plan.get('next_raw') else None,
        'frozen_r5': plan.get('frozen', {}).get('r5'),
        'frozen_lr': plan.get('frozen', {}).get('lr'),
        'frozen_sp': plan.get('frozen', {}).get('sp'),
        'peer_projection': _peer_projection(peers),
    }
    values.update(fs_values)
    return {'objects': objects, 'values': values}


def root_mismatches(frozen, live) -> list[str]:
    """`is` for every object root (live lookup), `==` for every frozen value."""
    if not isinstance(frozen, dict) or not isinstance(live, dict):
        return ['roots_unreadable']
    out = []
    fobj, lobj = frozen.get('objects', {}), live.get('objects', {})
    for key, expected in fobj.items():
        if key == 'peers':
            continue
        if lobj.get(key) is not expected:
            out.append('object:' + key)
    for key, expected in frozen.get('values', {}).items():
        if live.get('values', {}).get(key) != expected:
            out.append('value:' + key)
    if frozen.get('values', {}).get('peer_projection') != live.get('values', {}).get('peer_projection'):
        out.append('peers')
    return out


def roots_projection(roots) -> dict:
    """Data-only projection of a strong-root set (identity ints + frozen values)."""
    objects = roots.get('objects', {})
    return {'objects': {key: (id(value) if value is not None else None)
                        for key, value in objects.items() if key != 'peers'},
            'peer_count': len(objects.get('peers', ()) or ()),
            'values': roots.get('values', {})}


def roots_sha256(roots) -> str:
    return canonical_sha256(roots_projection(roots))


def _live_roots(kernel, runner, uc, plan, handle=None):
    try:
        return live_roots(kernel, runner, uc, plan, handle=handle)
    except Exception as error:  # noqa: BLE001 - unreadable roots are never intact
        return {'objects': {}, 'values': {'read': 'roots_read=' + bounded_error(error)}}


# ---------------------------------------------------------------------------
# GetServiceHandle (srv command 5, NDM name only)
# ---------------------------------------------------------------------------
def request(runner, uc, pc, raw, mode, size, rec, answer, session) -> None:
    """Read-only validation inside the real SVC 0x32 hook; then stop the engine."""
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None or kernel.handles is None:
        _fail(runner, pc, raw, rec, 'service_get_missing_kernel')
        return
    plan = answer.service_handle
    if plan is None:
        _fail(runner, pc, raw, rec, 'service_get_missing_plan')
        return
    entry = plan.entry
    endpoint = service_endpoint_3ds.endpoint_for_plan(kernel, plan)
    backend = entry.transport.server_backend
    if endpoint is None or not endpoint.matches(kernel, entry):
        # The accepted APT:A path never reaches this module.
        _fail(runner, pc, raw, rec,
              (endpoint.reason('get_not_the_' + endpoint.name + '_endpoint')
               if endpoint is not None else 'service_endpoint_mismatch'),
              endpoint=endpoint)
        return
    checked = service_handles_3ds.prepare(kernel, session, plan.snapshot)
    same = (checked.get('ok')
            and checked['plan'].entry is entry
            and checked['plan'].address == plan.address
            and checked['plan'].pid == plan.pid
            and checked['plan'].acl_slot == plan.acl_slot)
    if not same:
        _fail(runner, pc, raw, rec, checked.get('reason') or endpoint.reason('get_plan_changed'),
              endpoint=endpoint)
        return
    ts = kernel.thread_state
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != pc or bytes(uc.mem_read(pc, 4)) != SVC32_RAW
                or bytes(raw) != SVC32_RAW):
            _fail(runner, pc, raw, rec, endpoint.reason('get_invalid_live_trap'), endpoint=endpoint)
            return
        if uc.reg_read(arm.UC_ARM_REG_R0) != session.handle:
            _fail(runner, pc, raw, rec, endpoint.reason('get_session_handle_mismatch'), endpoint=endpoint)
            return
        engine = cast(Any, uc)
        if engine.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
            _fail(runner, pc, raw, rec, endpoint.reason('get_current_tls_mismatch'), endpoint=endpoint)
            return
        request_bytes = bytes(uc.mem_read(plan.address, 20))
        reply_bytes = bytes(uc.mem_read(plan.address, 16))
        next_raw = bytes(uc.mem_read(pc + 4, len(HANDLER_RAW)))
    except UcError as error:
        _fail(runner, pc, raw, rec, endpoint.reason('get_live_scene_unreadable'), reply_sent=None, endpoint=endpoint)
        rec['error'] = bounded_error(error)
        return
    words = [w.value for w in plan.snapshot.normal_words]
    if request_bytes != b''.join(int(word).to_bytes(4, 'little') for word in [0x50100] + words):
        _fail(runner, pc, raw, rec, endpoint.reason('get_request_bytes_changed'), endpoint=endpoint)
        return
    offset = plan.address - ts.slot_base
    if [ts.initialized[offset + index] for index in range(20)] != [1] * 20:
        _fail(runner, pc, raw, rec, endpoint.reason('get_request_not_fully_guest_known'), endpoint=endpoint)
        return
    if next_raw != HANDLER_RAW:
        rec['next_raw_hex'] = next_raw.hex()
        _fail(runner, pc, raw, rec, endpoint.reason('get_unsupported_continuation'), endpoint=endpoint)
        return
    if (entry.transport.active_sessions >= entry.transport.max_sessions
            or kernel.handles.open_count >= kernel.handles.capacity):
        # The same fail-closed guards as the synchronous path, but nothing is
        # allocated here: the caller's refusal is already exact.
        _fail(runner, pc, raw, rec, endpoint.reason('get_capacity_changed'), endpoint=endpoint)
        return
    frozen = {'r0': uc.reg_read(arm.UC_ARM_REG_R0), 'r1': uc.reg_read(arm.UC_ARM_REG_R1),
              'r2': uc.reg_read(arm.UC_ARM_REG_R2), 'r3': uc.reg_read(arm.UC_ARM_REG_R3),
              'r4': uc.reg_read(arm.UC_ARM_REG_R4), 'r5': uc.reg_read(arm.UC_ARM_REG_R5),
              'lr': uc.reg_read(arm.UC_ARM_REG_LR), 'sp': uc.reg_read(arm.UC_ARM_REG_SP)}
    if frozen['r5'] == 0:
        _fail(runner, pc, raw, rec, endpoint.reason('get_out_pointer_unknown'), endpoint=endpoint)
        return
    setattr(runner, endpoint.pending_get, {
        'kind': endpoint.kind_get, 'endpoint': endpoint,
        'kernel': kernel, 'runner': runner, 'uc': uc,
        'manager': kernel.thread_manager, 'primary': ts,
        'handles': kernel.handles, 'process_identity': kernel.process_identity,
        'srv_service': kernel.srv_service(),
        'srv_record': kernel.srv_service().notification_registry.records.get(
            kernel.process_identity.pid),
        'entry': entry, 'backend': backend, 'session': session,
        'session_server': session.server_session,
        'address': plan.address, 'pid': plan.pid, 'acl_slot': plan.acl_slot,
        'srv_handle': session.handle,
        'snapshot': plan.snapshot, 'request_bytes': request_bytes,
        'reply_bytes_before': reply_bytes, 'trap_pc': pc, 'trap_raw': raw,
        'trap_mode': mode, 'trap_size': size, 'next_pc': pc + size,
        'next_raw': next_raw, 'frozen': frozen,
        'kind_plan': plan, 'rec': rec, 'traced': True,
    })
    pending = getattr(runner, endpoint.pending_get)
    rec['registers_before'] = handle_boot.registers(uc)
    rec['trap'] = {'pc': pc, 'raw_hex': raw, 'next_raw_hex': next_raw.hex(),
                   'mode': mode, 'size': size}
    rec['request'] = {'address': hex(plan.address), 'raw_hex': request_bytes.hex(),
                      'fully_guest_known': True,
                      'words': [hex(word) for word in struct.unpack('<IIIII', request_bytes)],
                      'name_length': plan.request['name_length'],
                      'name_display': plan.request['name_display'],
                      'flags': plan.request['flags'],
                      'ignored_tail_hex': plan.request['ignored_tail_hex'],
                      'acl_slot': plan.acl_slot}
    try:
        pending['roots'] = live_roots(kernel, runner, uc, pending)
    except Exception as error:  # noqa: BLE001 - unfreezable roots are a refusal
        _fail(runner, pc, raw, rec, endpoint.reason('roots_unreadable_at_request'),
              reply_sent=None, endpoint=endpoint)
        rec['error'] = bounded_error(error)
        setattr(runner, endpoint.pending_get, None)
        return
    rec['deferred'] = {'engine_stopped_in_hook': True, 'session_created_in_hook': False,
                       'namespace_allocated_in_hook': False, 'guest_bytes_written': False,
                       'handler_source': HANDLER_SOURCE}
    uc.emu_stop()


def _cpu_expected(pre_cpu, plan):
    expected = copy.deepcopy(pre_cpu)
    expected['gpr']['r0'] = 0
    expected['gpr']['pc'] = plan['next_pc']
    return expected


def _expected_get(pre, plan):
    """The exact expected post boundary for a committed get (data only)."""
    expected = copy.deepcopy(pre)
    staged = plan['staged']
    handle, client_id, server_id, session_id = (staged['handle'], staged['client_identity'],
                                                staged['server_identity'],
                                                staged['server_session_id'])
    client_session_id = staged['client_session_id']
    expected['cpu'] = _cpu_expected(pre['cpu'], plan)
    expected['handles']['created'] += 1
    expected['handles']['open'] += 1
    expected['handles']['next_handle'] += 1
    expected['handles']['objects'] = tuple(sorted(
        list(pre['handles']['objects']) + [(handle, 'ClientSession', client_id, False)]))
    expected['transport']['active'] += 1
    expected['transport']['open'] += 1
    expected['transport']['total'] += 1
    expected['transport']['sessions'] = tuple(sorted(
        list(pre['transport']['sessions']) + [(client_id, server_id, handle, False, False)]))
    expected['backend']['sessions'] = tuple(sorted(
        list(pre['backend']['sessions']) + [session_id]))
    expected['backend']['handed'] = tuple(sorted(
        list(pre['backend']['handed']) + [session_id]))
    expected['backend']['connected'] = tuple(sorted(
        list(pre['backend']['connected']) + [client_session_id]))
    expected['backend']['high_water'] = max(pre['backend']['high_water'],
                                            len(expected['backend']['sessions']))
    expected['srv']['requests'] += 1
    expected['srv']['replies'] += 1
    expected['session']['replies_sent'] += 1
    expected['session']['requests_serviced'] += 1
    expected['entry_moves'] += 1
    expected['tls']['kernel_written_sha'] = _sha(plan['post_kernel_written'])
    expected['tls']['reply16_sha'] = _sha(plan['reply_payload'])
    return expected


def _expected_close(pre, plan):
    expected = copy.deepcopy(pre)
    handle, client_id, session_id = (plan['staged']['handle'],
                                     plan['staged']['client_identity'],
                                     plan['staged']['server_session_id'])
    expected['cpu'] = _cpu_expected(pre['cpu'], plan)
    expected['handles']['closed'] += 1
    expected['handles']['open'] -= 1
    expected['handles']['objects'] = tuple(
        (key, kind, identity, closed if key != handle else True)
        for key, kind, identity, closed in pre['handles']['objects'])
    expected['transport']['active'] -= 1
    expected['transport']['open'] -= 1
    expected['transport']['sessions'] = tuple(
        row for row in pre['transport']['sessions'] if row[0] != client_id)
    expected['backend']['sessions'] = tuple(sorted(
        sid for sid in pre['backend']['sessions'] if sid != session_id))
    expected['backend']['handed'] = tuple(sorted(
        sid for sid in pre['backend']['handed'] if sid != session_id))
    expected['backend']['connected'] = tuple(sorted(
        sid for sid in pre['backend']['connected']
        if sid != plan['staged']['client_session_id']))
    expected['backend']['counters'] = (pre['backend']['counters'][0],
                                       pre['backend']['counters'][1],
                                       pre['backend']['counters'][2],
                                       pre['backend']['counters'][3] + 1)
    expected['session']['client_closed'] = True
    expected['session']['server_closed'] = True
    expected['entry_closed_history'] += 1
    return expected


def _expected(pre, plan):
    return (_expected_get(pre, plan) if plan['kind'] == endpoint_of(plan).kind_get
            else _expected_close(pre, plan))


def _snapshot_model(kernel, plan):
    """Every field the transaction can touch, as (owner, attribute, value) slots."""
    handles = kernel.handles
    port = plan['entry'].transport
    backend = plan['backend']
    session, server = plan['session'], plan['session_server']
    entry = plan['entry']
    return {
        'handles': [(handles, 'created', handles.created), (handles, 'closed', handles.closed),
                    (handles, '_next_handle', handles._next_handle)],
        'objects': (handles.objects, dict(handles.objects)),
        'port': [(port, 'active_sessions', port.active_sessions),
                 (port, 'total_connections', port.total_connections),
                 (port, 'rollbacks', port.rollbacks)],
        'port_sessions': (port.sessions, list(port.sessions)),
        'backend': [(backend, 'requests_received', backend.requests_received),
                    (backend, 'replies_sent', backend.replies_sent),
                    (backend, 'refused_requests', backend.refused_requests),
                    (backend, 'disconnect_count', backend.disconnect_count),
                    (backend, 'session_high_water', backend.session_high_water)],
        'backend_sessions': (backend.server_sessions, dict(backend.server_sessions)),
        'backend_handed': (backend.handed_server_sessions, list(backend.handed_server_sessions)),
        'backend_connected': (backend.connected_clients, list(backend.connected_clients)),
        'backend_refs': ((backend.handoff_refs, dict(backend.handoff_refs))
                         if getattr(backend, 'handoff_refs', None) is not None else None),
        # The FS private members are REAL model state as well: the injected
        # handler, the future filesystem backend and the observable fields of
        # every typed ref that exists before the commit.
        'fs_handler_attr': ((backend, 'fs_user_handler', backend.fs_user_handler)
                            if hasattr(backend, 'fs_user_handler') else None),
        'fs_filesystem_attr': ((backend, 'filesystem_session_backend',
                                backend.filesystem_session_backend)
                               if hasattr(backend, 'filesystem_session_backend') else None),
        'fs_ref_fields': ([(ref, field, getattr(ref, field, None))
                           for ref in sorted((getattr(backend, 'handoff_refs', {}) or {}).values(),
                                             key=lambda item: item.session_id)
                           for field in ('program_id', 'initialized', 'archives',
                                         'sdk_version', 'bound_pid')]
                          if hasattr(backend, 'handoff_refs') else []),
        'srv': [(plan['srv_service'], 'requests_received', plan['srv_service'].requests_received),
                (plan['srv_service'], 'replies_sent', plan['srv_service'].replies_sent),
                (plan['srv_service'], 'refused_requests', plan['srv_service'].refused_requests)],
        'session': [(session, 'replies_sent', session.replies_sent),
                    (session, 'closed', session.closed)],
        'server': [(server, 'requests_serviced', server.requests_serviced),
                   (server, 'closed', server.closed)],
        'moves': (entry.moves, list(entry.moves)),
        'closed_clients': (entry.closed_clients, list(entry.closed_clients)),
        'handle_attr': ((session, 'handle', session.handle)
                        if plan['kind'] == endpoint_of(plan).kind_close else None),
        # The two provenance masks and the kernel-write history are real model state.
        'masks': [(plan['primary'].initialized, bytes(plan['primary'].initialized)),
                  (plan['primary'].kernel_written, bytes(plan['primary'].kernel_written))],
        'kernel_writes': (plan['primary'].kernel_writes,
                          list(plan['primary'].kernel_writes)),
    }


def _restore_model(kernel, plan, undo):
    """Restore every captured slot by identity; returns per-part booleans (never raises)."""
    report = {'model': True, 'containers': True}
    try:
        for owner, attr, value in undo['handles']:
            setattr(owner, attr, value)
        for owner, attr, value in undo['port']:
            setattr(owner, attr, value)
        for owner, attr, value in undo['backend']:
            setattr(owner, attr, value)
        for owner, attr, value in undo['srv']:
            setattr(owner, attr, value)
        for owner, attr, value in undo['session']:
            setattr(owner, attr, value)
        for owner, attr, value in undo['server']:
            setattr(owner, attr, value)
        if undo['handle_attr'] is not None:
            owner, attr, value = undo['handle_attr']
            setattr(owner, attr, value)
        for slot in (undo.get('fs_handler_attr'), undo.get('fs_filesystem_attr')):
            if slot is not None:
                owner, attr, value = slot
                setattr(owner, attr, value)
        for owner, attr, value in undo.get('fs_ref_fields') or ():
            setattr(owner, attr, value)
    except Exception:  # noqa: BLE001 - a field restore failure is reported, not raised
        report['model'] = False
    try:
        target, saved = undo['objects']
        target.clear()
        target.update(saved)
        target_rows, saved_rows = undo['port_sessions']
        target_rows[:] = saved_rows
        target_rows, saved_rows = undo['moves']
        target_rows[:] = saved_rows
        target_rows, saved_rows = undo['closed_clients']
        target_rows[:] = saved_rows
        for (target_map, saved_map) in (undo['backend_sessions'],):
            target_map.clear()
            target_map.update(saved_map)
        if undo.get('backend_refs') is not None:
            target_map, saved_map = undo['backend_refs']
            target_map.clear()
            target_map.update(saved_map)
        for (target_list, saved_list) in (undo['backend_handed'], undo['backend_connected'],
                                          undo['kernel_writes']):
            target_list[:] = saved_list
        for target_mask, saved_mask in undo['masks']:
            target_mask[:] = saved_mask
        # `ServiceEntry.moves`/`closed_clients` are truncated by REBINDING in the
        # kernel, so the identity is restored here as well as the contents.
        entry = plan['entry']
        if entry.moves is not undo['moves'][0]:
            entry.moves = undo['moves'][0]
        if entry.closed_clients is not undo['closed_clients'][0]:
            entry.closed_clients = undo['closed_clients'][0]
        report['containers'] = _containers_intact(kernel, plan, undo)
    except Exception:  # noqa: BLE001
        report['containers'] = False
    return report


def _containers_identity(kernel, plan, undo):
    """POST-COMMIT check: every container is still the same live object."""
    handles = kernel.handles
    port = plan['entry'].transport
    backend = plan['backend']
    return (handles.objects is undo['objects'][0]
            and port.sessions is undo['port_sessions'][0]
            and plan['entry'].moves is undo['moves'][0]
            and plan['entry'].closed_clients is undo['closed_clients'][0]
            and backend.server_sessions is undo['backend_sessions'][0]
            and backend.handed_server_sessions is undo['backend_handed'][0]
            and backend.connected_clients is undo['backend_connected'][0]
            and (getattr(backend, 'handoff_refs', None) is None
                 or backend.handoff_refs is undo['backend_refs'][0])
            and (undo.get('fs_handler_attr') is None
                 or backend.fs_user_handler is undo['fs_handler_attr'][2])
            and (undo.get('fs_filesystem_attr') is None
                 or backend.filesystem_session_backend is undo['fs_filesystem_attr'][2])
            and plan['primary'].kernel_writes is undo['kernel_writes'][0])


def _containers_intact(kernel, plan, undo):
    handles = kernel.handles
    port = plan['entry'].transport
    backend = plan['backend']
    return (_containers_identity(kernel, plan, undo)
            and handles.objects == undo['objects'][1]
            and port.sessions == undo['port_sessions'][1]
            and len(plan['entry'].moves) == len(undo['moves'][1])
            and len(plan['entry'].closed_clients) == len(undo['closed_clients'][1])
            and backend.server_sessions == undo['backend_sessions'][1]
            and backend.handed_server_sessions == undo['backend_handed'][1]
            and backend.connected_clients == undo['backend_connected'][1]
            and (getattr(backend, 'handoff_refs', None) is None
                 or backend.handoff_refs == undo['backend_refs'][1])
            and all(getattr(owner, attr, None) == value
                    for owner, attr, value in undo.get('fs_ref_fields') or ())
            and bytes(plan['primary'].kernel_written) == undo['masks'][1][1])


def _restore_cpu(uc, plan, recovery, pre):
    """Restore/verify the CPU and CP15 registers; only a fresh readback returns True."""
    trap = pre.get('cpu') if isinstance(pre, dict) else None
    if not isinstance(trap, dict):
        return False, 'trap_snapshot_unavailable', False, 'boundary pre has no cpu'
    errors = []
    try:
        if architecture_snapshot(uc) == trap:
            return True, 'verified_unchanged', False, None
    except Exception as error:  # noqa: BLE001 - unreadable scene is unconfirmed
        errors.append('read_before=' + bounded_error(error))
    try:
        uc.reg_write(arm.UC_ARM_REG_R0, trap['gpr']['r0'])
        uc.reg_write(arm.UC_ARM_REG_PC, trap['gpr']['pc'])
    except Exception as error:  # noqa: BLE001
        errors.append('register_restore=' + bounded_error(error))
    try:
        if architecture_snapshot(uc) == trap:
            return True, 'verified_register_restore', False, None
    except Exception as error:  # noqa: BLE001
        errors.append('read_after_registers=' + bounded_error(error))
    attempted = False
    try:
        try:
            uc.context_restore(recovery)
        finally:
            attempted = True
            exclusive_boot.context_loaded(
                plan['manager'], plan['primary'].thread_id,
                'ndm transaction rollback context restore attempted; monitor clear unverified')
        for restore in (lambda: uc.cpr_write(15, 0, 13, 0, 3, 0, False, trap['tpidruro']),
                        lambda: uc.cpr_write(15, 0, 13, 0, 2, 0, False, trap['tpidrurw']),
                        lambda: uc.cpr_write(15, 0, 1, 0, 2, 0, False, trap['cpacr']),
                        lambda: uc.reg_write(arm.UC_ARM_REG_SPSR, trap['spsr'])):
            try:
                restore()
            except Exception as error:  # noqa: BLE001 - keep restoring the rest
                errors.append('cp15_restore=' + bounded_error(error))
        try:
            restored = architecture_snapshot(uc) == trap
        except Exception as error:  # noqa: BLE001
            errors.append('read_after_context=' + bounded_error(error))
            restored = False
        return (restored, 'verified_restored' if restored else 'readback_mismatch',
                attempted, _detail(errors))
    except Exception as restore_error:  # noqa: BLE001 - CPU restore cannot escape
        errors.append('context_restore=' + bounded_error(restore_error))
        try:
            restored = architecture_snapshot(uc) == trap
        except Exception as read_error:  # noqa: BLE001
            errors.append('read_after_context=' + bounded_error(read_error))
            restored = False
        return (restored, 'verified_after_partial_restore' if restored else 'restore_failed',
                attempted, _detail(errors))


def _detail(errors):
    if not errors:
        return None
    return record_bound.bounded_text('; '.join(errors))


def kernel_ndm_backend():
    import kernel_3ds
    return kernel_3ds.NdmUserBackend


def is_service_plan(kernel, plan, endpoint) -> bool:
    """True only for the LIVE registered endpoint of ``endpoint``."""
    if kernel is None or plan is None or endpoint is None:
        return False
    entry = getattr(plan, 'entry', None)
    return entry is not None and endpoint.matches(kernel, entry)


def is_ndm_service_plan(kernel, plan) -> bool:
    """True only for the typed ndm:u endpoint under an ndm-enabled profile."""
    return is_service_plan(kernel, plan, service_endpoint_3ds.ENDPOINT_NDM)


def _close_scene(runner, uc, handle):
    """Read-only proof that ``handle`` is an owned, open session of a typed endpoint."""
    kernel = runner.kernel
    if kernel is None or kernel.handles is None:
        return None
    obj = kernel.handles.lookup(handle)
    if not isinstance(obj, (kernel_3ds().ClientSession,)):
        return None
    for endpoint in service_endpoint_3ds.ENDPOINTS:
        if not endpoint.enabled(getattr(kernel, 'service_handles', None)):
            continue
        entry = kernel.service_registry.get(endpoint.service_name)
        if entry is None:
            continue
        backend = entry.transport.server_backend
        if (not isinstance(backend, endpoint.backend_type())
                or backend is not endpoint.backend_of(kernel)
                or obj.port is not entry.transport
                or obj.server_session.port is not entry.transport
                or backend.server_sessions.get(obj.server_session.session_id)
                is not obj.server_session
                or kernel.process_identity is None
                or obj.owner_pid != kernel.process_identity.pid):
            continue
        return {'kernel': kernel, 'entry': entry, 'backend': backend, 'object': obj,
                'endpoint': endpoint}
    return None


def kernel_3ds():
    import kernel_3ds as module
    return module


def request_close(runner, uc, pc, raw, mode, size, handle) -> bool:
    """Defer an SVC 0x23 close of an owned ndm:u session; returns True when deferred."""
    scene = _close_scene(runner, uc, handle)
    if scene is None:
        return False
    kernel = scene['kernel']
    ts = kernel.thread_state
    if ts is None:
        return False
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != pc or bytes(uc.mem_read(pc, 4)) != SVC23_RAW
                or uc.reg_read(arm.UC_ARM_REG_R0) != handle
                or bytes(uc.mem_read(pc + 4, 4)) == b''):
            return False
        next_raw = bytes(uc.mem_read(pc + 4, 4))
        engine = cast(Any, uc)
        if engine.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
            return False
    except UcError:
        return False
    obj = scene['object']
    if obj.closed or obj.server_session.closed:
        return False
    endpoint = scene['endpoint']
    setattr(runner, endpoint.pending_close, {
        'kind': endpoint.kind_close, 'endpoint': endpoint,
        'kernel': kernel, 'runner': runner, 'uc': uc,
        'manager': kernel.thread_manager, 'primary': ts, 'handles': kernel.handles,
        'process_identity': kernel.process_identity,
        'srv_service': kernel.srv_service(),
        'srv_record': (kernel.srv_service().notification_registry.records.get(
            kernel.process_identity.pid) if kernel.srv_service().notification_registry else None),
        'entry': scene['entry'], 'backend': scene['backend'],
        'session': obj, 'session_server': obj.server_session,
        'address': ts.slot_base + 0x80, 'pid': obj.owner_pid, 'acl_slot': None,
        'snapshot': None, 'request_bytes': bytes(uc.mem_read(ts.slot_base + 0x80, 20)),
        'reply_bytes_before': bytes(uc.mem_read(ts.slot_base + 0x80, 16)),
        'trap_pc': pc, 'trap_raw': bytes(raw), 'trap_mode': mode, 'trap_size': size,
        'next_pc': pc + size, 'next_raw': next_raw,
        'srv_handle': ts.slot_base,  # unused for close; kept for the shared root reader
        'frozen': {'r0': handle, 'r5': uc.reg_read(arm.UC_ARM_REG_R5),
                   'lr': uc.reg_read(arm.UC_ARM_REG_LR),
                   'sp': uc.reg_read(arm.UC_ARM_REG_SP)},
        'kind_plan': None, 'rec': None, 'handle': handle, 'traced': True,
    })
    pending = getattr(runner, endpoint.pending_close)
    try:
        pending['roots'] = live_roots(kernel, runner, uc, pending, handle=handle)
    except Exception:  # noqa: BLE001 - unfreezable roots are a refusal
        setattr(runner, endpoint.pending_close, None)
        return False
    uc.emu_stop()
    return True


def _fail(runner, pc, raw, rec, reason, reply_sent: bool | None = False,
          endpoint=None) -> None:
    detail = {'pc': pc, 'raw_hex': raw if isinstance(raw, str) else raw.hex(),
              'reason': reason, 'reply_sent': reply_sent, 'terminal': True,
              'guest_resumed': False, 'transaction_committed': None}
    if rec is not None:
        rec['reason'] = reason
        rec['reply_sent'] = reply_sent
        detail['ipc_request'] = rec
    runner.stop((endpoint.reason('service_failclosed') if endpoint is not None
                 else 'service_handles_failclosed'), detail)


def _stale(plan, kernel, runner, uc):
    """Identity/value staleness against LIVE lookups (never against plan ids).

    The TLS ``kernel_written`` mask is the ONE documented post-commit delta of a
    get (the 16 reply bytes this module really wrote); after the commit it is
    compared against the mask READ BACK from the live object, never a computed one.
    """
    endpoint = endpoint_of(plan)
    handle = plan.get('handle') if plan['kind'] == endpoint.kind_close else None
    live = _live_roots(kernel, runner, uc, plan, handle=handle)
    mismatches = root_mismatches(plan['roots'], live)
    if plan.get('post_masks') is not None:
        mismatches = [item for item in mismatches if item != 'value:masks']
        if live['values'].get('masks') != plan['post_masks']:
            mismatches.append('value:masks_after_commit')
    if plan['kind'] == endpoint.kind_close and plan.get('staged') is not None:
        # The close REALLY removes its own session; that is the documented delta.
        closed = plan['roots']['objects'].get('close_session')
        if getattr(closed, 'closed', False):
            closed_session_id = plan['session_server'].session_id
            own_ref_keys = (f'object:fs_ref:{closed_session_id}',
                            f'value:fs_ref_fields:{closed_session_id}')
            mismatches = [item for item in mismatches
                          if item not in ('object:close_session', 'object:close_server')
                          and item not in own_ref_keys]
            live_close = live['objects'].get('close_session')
            if live_close is not None and live_close is not closed:
                mismatches.append('object:close_session_replaced')
    return mismatches


def _snapshot_roots(kernel, plan):
    endpoint = endpoint_of(plan)
    slots = [(kernel, 'handles', kernel.handles),
             (kernel, 'thread_manager', kernel.thread_manager),
             (kernel, 'service_registry', kernel.service_registry),
             (kernel, 'thread_state', kernel.thread_state),
             (kernel, endpoint.backend_attr, endpoint.backend_of(kernel))]
    handles = kernel.handles
    for attr in ('objects', '_next_handle', 'created', 'closed'):
        slots.append((handles, attr, getattr(handles, attr, None)))
    entry = kernel.service_registry.get(endpoint.service_name)
    transport = entry.transport
    slots.append((transport, 'server_backend', transport.server_backend))
    backend = plan['backend']
    slots.append((backend, 'server_sessions', backend.server_sessions))
    if hasattr(backend, 'fs_user_handler'):
        slots.append((backend, 'fs_user_handler', backend.fs_user_handler))
        slots.append((backend, 'filesystem_session_backend',
                      backend.filesystem_session_backend))
        slots.append((backend, 'handoff_refs', getattr(backend, 'handoff_refs', None)))
    return slots


def _restore_roots(slots):
    try:
        for owner, attr, original in slots:
            if getattr(owner, attr, None) is not original:
                setattr(owner, attr, original)
        intact = all(getattr(owner, attr, None) is original for owner, attr, original in slots)
    except Exception as error:  # noqa: BLE001 - restoration cannot be attested
        return False, bounded_error(error)
    return intact, (None if intact else 'root_slot_verification_mismatch')


def _pair_record(plan):
    endpoint = endpoint_of(plan)
    staged = plan['staged']
    return {'backend_identity': id(plan['backend']),
            f'backend_is_the_single_{endpoint.name}_backend': (
                plan['backend'] is endpoint.backend_of(plan['kernel'])),
            'client_session_identity': staged['client_identity'],
            'server_session_identity': staged['server_identity'],
            'server_session_id': staged['server_session_id'],
            'client_handle': staged['handle'],
            'inherited_same_backend': True,
            # The SOURCE srv: session stays bound to its own synthetic PID; the
            # NEW service session keeps the kernel's real unbound value and is
            # never given that PID (two different objects, two different fields).
            'source_srv_session_bound_pid': plan['session_server'].bound_pid,
            'new_session_server_bound_pid': staged.get('new_server_pid'),
            'server_pid_bound': plan['session_server'].bound_pid,
            f'{endpoint.name}_session_pid_binding_created': False}


def _record_transaction(plan, pre, post, checks, staged, stage_name='committed'):
    endpoint = endpoint_of(plan)
    return {'kind': plan['kind'], 'profile': plan['kernel'].service_handles,
            'service_name': endpoint.service_name,
            'stage': stage_name, 'committed': True,
            'pair': _pair_record(plan) if plan['kind'] == endpoint.kind_get else None,
            'handle': staged.get('handle'),
            'counters': {'active': [pre['transport']['active'], post['transport']['active']],
                         'total': [pre['transport']['total'], post['transport']['total']],
                         'srv_requests': [pre['srv']['requests'], post['srv']['requests']],
                         'srv_replies': [pre['srv']['replies'], post['srv']['replies']],
                         'disconnects': [pre['backend']['counters'][3],
                                         post['backend']['counters'][3]],
                         'completion_charged_once': True},
            'reply': ({'wire_words': ['0x%x' % service_handles_3ds.REPLY_HEADER, '0x0',
                                      '0x%x' % service_handles_3ds.MOVE_DESCRIPTOR,
                                      hex(staged['handle'])],
                       'payload_hex': staged['payload'].hex() if 'payload' in staged else None,
                       'written_and_readback_verified': True,
                       'guest_outptr_written_by_host': False}
                      if plan['kind'] == endpoint.kind_get else None),
            'boundary': {'pre_sha256': canonical_sha256(pre), 'post_sha256': canonical_sha256(post),
                         'exact_expected_post': checks['post_is_expected'],
                         'checks': checks},
            'roots': {'stale_before_apply': False, 'intact_after_apply': True,
                      'pre_sha256': roots_sha256(plan['roots']),
                      'object_roots': sorted(plan['roots']['objects']),
                      'peer_roots': len(plan['roots']['objects'].get('peers', ()) or ())},
            'observers': []}


def _get_capacity_ok(runner, endpoint=None) -> bool:
    endpoint = endpoint or service_endpoint_3ds.ENDPOINT_NDM
    return len(getattr(runner, endpoint.records_attr, ())) < RECORD_CAPACITY


def apply_transition(runner, uc, pending=None):
    """Stopped-engine transaction for one deferred typed-service-handle action."""
    pending = pending if pending is not None else (
        getattr(runner, '_pending_ndm_get', None) or getattr(runner, '_pending_ndm_close', None)
        or getattr(runner, '_pending_fs_user_get', None)
        or getattr(runner, '_pending_fs_user_close', None))
    if not isinstance(pending, dict) or pending.get('uc') is not uc:
        return {'ok': False, 'reason': 'invalid_service_pending_plan', 'transaction_committed': False,
                'terminal': True}
    endpoint = endpoint_of(pending)
    kind = pending['kind']
    kernel = pending['kernel']
    plan = dict(pending)
    plan['runner'] = runner
    plan['manager'] = pending['manager']
    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': kind, 'guest_resumed': False,
                'terminal': True, **extra}

    manager_ok = ((plan['manager'] is None and kernel.thread_manager is None)
                  or plan['manager'] is kernel.thread_manager)
    if (kernel is not runner.kernel or not manager_ok
            or plan['primary'] is not kernel.thread_state
            or plan['handles'] is not kernel.handles
            or not endpoint.enabled(kernel.service_handles)):
        return fail(endpoint.stale_reason, transaction_committed=False)
    _checkpoint('apply_entry')
    frozen = plan.get('roots')
    if not isinstance(frozen, dict) or 'objects' not in frozen:
        return fail('ndm_roots_missing', transaction_committed=False)
    try:
        live_now = live_roots(kernel, runner, uc, plan,
                              handle=(plan.get('handle')
                                      if plan['kind'] == endpoint.kind_close else None))
    except Exception as error:  # noqa: BLE001 - unreadable roots cannot be attested
        return fail(endpoint.reason('roots_unreadable'), transaction_committed=False,
                    error=bounded_error(error))
    stale = root_mismatches(frozen, live_now)
    if stale:
        # The frozen roots were taken inside the read-only hook; any replacement
        # between request and apply is refused BEFORE any model/CPU write.
        return fail(endpoint.stale_reason, transaction_committed=False,
                    binding_failures=stale[:8], publication='none')
    try:
        live = architecture_snapshot(uc)
        if (uc.reg_read(arm.UC_ARM_REG_PC) != plan['trap_pc']
                or bytes(uc.mem_read(plan['trap_pc'], 4)) != plan['trap_raw']
                or bytes(uc.mem_read(plan['trap_pc'] + plan['trap_size'],
                                     len(plan['next_raw']))) != plan['next_raw']
                or live != architecture_snapshot(uc)):
            return fail('invalid_live_trap', transaction_committed=False)
    except Exception as error:  # noqa: BLE001
        return fail('invalid_live_trap', transaction_committed=False, error=bounded_error(error))
    if kind == endpoint.kind_get:
        if (plan['srv_record'] is None
                or kernel.srv_service().notification_registry.records.get(plan['pid'])
                is not plan['srv_record']
                or plan['backend'] is not endpoint.backend_of(kernel)
                or plan['entry'].transport.active_sessions >= plan['entry'].transport.max_sessions
                or kernel.handles.open_count >= kernel.handles.capacity):
            return fail(endpoint.reason('get_capacity_or_record_changed'),
                        transaction_committed=False)
    else:
        scene = _close_scene(runner, uc, plan['handle'])
        if (scene is None or scene['entry'] is not plan['entry']
                or scene['backend'] is not plan['backend']
                or scene['object'] is not plan['session']
                or scene['endpoint'] is not endpoint):
            return fail(endpoint.reason('close_scene_changed'), transaction_committed=False)
    try:
        pre = boundary(runner, uc, plan)
    except Exception as error:  # noqa: BLE001 - observation precedes every write
        return fail(endpoint.reason('precommit_observation_failed'), transaction_committed=False,
                    error=bounded_error(error))
    try:
        recovery_context = uc.context_save()
        if not isinstance(recovery_context, UcContext):
            raise TypeError('invalid recovery context')
        undo = _snapshot_model(kernel, plan)
        root_slots = _snapshot_roots(kernel, plan)
        if architecture_snapshot(uc) != pre['cpu']:
            raise RuntimeError('live CPU changed during recovery capture')
    except Exception as error:  # noqa: BLE001 - nothing was written yet
        return fail(endpoint.reason('recovery_capture_failed'), transaction_committed=False,
                    restoration_confirmed=False, error=bounded_error(error))
    bindings_before = list(_OBSERVERS.get(runner, ()))
    records_before = list(getattr(runner, endpoint.records_attr, ()))
    stage = 'model'
    staged: dict = {}
    try:
        if kind == endpoint.kind_get:
            result = _commit_get(runner, uc, plan)
        else:
            result = _commit_close(runner, uc, plan)
        if not result.get('ok'):
            raise RuntimeError(result.get('reason', endpoint.reason('commit_failed')))
        staged = result['staged']
        plan['staged'] = staged
        if kind == endpoint.kind_get:
            plan['post_kernel_written'] = bytes(plan['primary'].kernel_written)
            plan['post_masks'] = _sha(bytes(plan['primary'].initialized) + b'|'
                                      + bytes(plan['primary'].kernel_written))
            plan['reply_payload'] = result['payload']
        _checkpoint('model')
        stage = 'cpu_return'
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, plan['next_pc'])
        _checkpoint('cpu_return_write')
        if architecture_snapshot(uc) != _cpu_expected(pre['cpu'], plan):
            raise RuntimeError('ndm return CPU readback mismatch')
        _checkpoint('cpu_readback')
        stage = 'post_observe'
        after_stale = _stale(plan, kernel, runner, uc)
        if after_stale:
            raise RuntimeError('strong roots replaced during the transaction: '
                               + ','.join(after_stale[:8]))
        post = boundary(runner, uc, plan)
        expected = _expected(pre, plan)
        checks = {'post_is_expected': post == expected,
                  'cpu_exact': post['cpu'] == expected['cpu'],
                  'stable_components': {key: pre[key] == post[key]
                                        for key in ('scheduler', 'group', 'registry')
                                        if key in pre}}
        if not checks['post_is_expected']:
            raise RuntimeError('ndm boundary delta mismatch: '
                               + ','.join(key for key in pre if pre[key] != post.get(key)))
        _checkpoint('post_observe')
        stage = 'record'
        if not _get_capacity_ok(runner, endpoint):
            raise RuntimeError(endpoint.name + ' evidence capacity exceeded')
        record = _record_transaction(plan, pre, post, checks, staged)
        sealed = _seal_record_size(record)
        if not _record_bound_ok(sealed):
            # The REAL whole-record size (not a cached fragment) decides; nothing
            # is dropped and the cap is never relaxed.
            raise RuntimeError('ndm record exceeds the 64KiB bound '
                               f'(bytes={sealed})')
        _checkpoint('record')
        getattr(runner, endpoint.records_attr).append(record)
        stage = 'linearization'
        final_cpu = architecture_snapshot(uc)
        if final_cpu != post['cpu']:
            raise RuntimeError('ndm post-record CPU changed')
        final_boundary = boundary(runner, uc, plan)
        if final_boundary != post:
            raise RuntimeError('ndm post-record boundary changed')
        final_stale = _stale(plan, kernel, runner, uc)
        if final_stale:
            raise RuntimeError('strong roots changed after the record append: '
                               + ','.join(final_stale[:8]))
        record['linearization'] = {
            'post_record_boundary_verified': True, 'post_record_cpu_verified': True,
            'container_identities_verified': _containers_identity(kernel, plan, undo),
            'strong_roots_verified': True, 'record_appended_before_verification': True,
            'final_readback': {'parts': {key: canonical_sha256(final_boundary[key])
                                         for key in ('cpu', 'handles', 'transport', 'backend',
                                                     'srv', 'scheduler', 'group', 'session', 'tls')},
                               'whole_sha256': canonical_sha256(final_boundary),
                               'post_sha256': canonical_sha256(post),
                               'final_equals_post': True, 'fresh_read_after_append': True,
                               'guest_instructions_after_append': 0},
            'record_bytes': None}
        sealed = _seal_record_size(record, ('linearization', 'record_bytes'))
        if not _record_bound_ok(sealed):
            raise RuntimeError('ndm record exceeds the 64KiB bound after the final readback '
                               f'(bytes={sealed})')
        if not record['linearization']['container_identities_verified']:
            raise RuntimeError('ndm container identity changed')
        _checkpoint('post_record_linearization')
        _register_observer(runner, record, plan, uc)
        sealed = _seal_record_size(record, ('linearization', 'record_bytes'))
        if not _record_bound_ok(sealed):
            raise RuntimeError('ndm record + observer skeleton exceeds the 64KiB bound '
                               f'(bytes={sealed})')
        _checkpoint('observer_registered')
        return {'ok': True, 'kind': kind, 'recorded': True, 'guest_resumed': False,
                'history': record, 'staged': staged, 'transaction_committed': True,
                'record_bytes': record['serialized_bytes']}
    except Exception as error:  # noqa: BLE001 - one CONTAINED rollback for every stage
        bounded = bounded_error(error)
        rollback_errors = []
        model_restored = containers_restored = False
        try:
            restore = _restore_model(kernel, plan, undo)
            model_restored = restore['model'] is True
            containers_restored = restore['containers'] is True
        except Exception as rollback_error:  # noqa: BLE001
            rollback_errors.append('restore_model=' + bounded_error(rollback_error))
        roots_restored, roots_error = False, None
        try:
            roots_restored, roots_error = _restore_roots(root_slots)
        except Exception as rollback_error:  # noqa: BLE001
            rollback_errors.append('restore_roots=' + bounded_error(rollback_error))
        if roots_error:
            rollback_errors.append('roots=' + bounded_error(roots_error))
        try:
            getattr(runner, endpoint.records_attr)[:] = records_before
            _OBSERVERS[runner] = bindings_before
        except Exception as rollback_error:  # noqa: BLE001
            rollback_errors.append('records=' + bounded_error(rollback_error))
        # The 16 opaque reply bytes are restored from the frozen copy.
        bytes_restored = True
        try:
            if plan['uc'] is not uc:
                raise RuntimeError('uc_identity_changed')
            uc.mem_write(plan['address'], plan['reply_bytes_before'])
            bytes_restored = bytes(uc.mem_read(plan['address'], 16)) == plan['reply_bytes_before']
        except Exception as rollback_error:  # noqa: BLE001
            bytes_restored = False
            rollback_errors.append('reply_bytes=' + bounded_error(rollback_error))
        cpu_verified, cpu_state, cpu_attempted, cpu_error = False, 'restore_skipped', False, None
        try:
            cpu_verified, cpu_state, cpu_attempted, cpu_error = _restore_cpu(
                uc, plan, recovery_context, pre)
        except Exception as rollback_error:  # noqa: BLE001 - CPU restore cannot escape
            rollback_errors.append('restore_cpu=' + bounded_error(rollback_error))
            cpu_state = 'restore_exception'
        if cpu_error:
            rollback_errors.append('cpu=' + bounded_error(cpu_error))
        recovery = None
        recovery_confirmed = False
        recovery_failures = []
        plan.pop('post_masks', None)
        try:
            recovery = boundary(runner, uc, plan)
            recovery_failures = _stale(plan, kernel, runner, uc)
            recovery_confirmed = (recovery == pre and cpu_attempted is not None
                                  and not recovery_failures)
            if not recovery_confirmed and recovery is not None:
                recovery_confirmed = (recovery == pre and not recovery_failures)
        except Exception as boundary_error:  # noqa: BLE001 - a verify failure is not a restore
            rollback_errors.append('recovery_boundary=' + bounded_error(boundary_error))
            recovery = None
            recovery_confirmed = False
        if recovery_failures:
            rollback_errors.append('recovery_roots=' + ','.join(recovery_failures[:8]))
        restored = bool(model_restored and containers_restored and roots_restored
                        and bytes_restored and cpu_verified and recovery_confirmed)
        return fail(endpoint.reason('transaction_rolled_back') if restored
                    else endpoint.reason('transaction_rollback_failed'),
                    stage=stage, original_error=bounded,
                    rollback_error=_detail(rollback_errors),
                    restoration_confirmed=restored,
                    transaction_committed=False if restored else None,
                    model_restored=model_restored, containers_restored=containers_restored,
                    roots_restored=roots_restored, reply_bytes_restored=bytes_restored,
                    cpu_restored=cpu_verified, cpu_state=cpu_state, cpu_error=cpu_error,
                    context_restore_attempted=cpu_attempted,
                    recovery_confirmed=recovery_confirmed,
                    recovery_roots_intact=not recovery_failures,
                    boundary_pre_sha256=canonical_sha256(pre),
                    boundary_post_after_rollback_sha256=(canonical_sha256(recovery)
                                                         if recovery is not None else None))


def _commit_get(runner, uc, plan):
    """The real SM/completion action, exactly once; returns the staged identities."""
    kernel = plan['kernel']
    handles = kernel.handles
    entry = plan['entry']
    session = plan['session']
    before_handle = handles._next_handle
    conn = entry.transport.connect(kernel.owner_record(), plan['trap_pc'], runner.count, plan['pid'])
    if not conn.get('ok'):
        return {'ok': False, 'reason': 'service_capacity_would_block'}
    client, server = conn['client'], conn['server']
    obj = None
    try:
        obj = handles.allocate('ClientSession', plan['trap_pc'], runner.count, session=client)
    except Exception:
        entry.transport.rollback(conn)
        handles._next_handle = before_handle
        return {'ok': False, 'reason': endpoint_of(plan).reason('handle_namespace_full')}
    move = service_handles_3ds.OutgoingMove(client)
    reply = None
    try:
        payload = struct.pack('<IIII', service_handles_3ds.REPLY_HEADER, 0,
                              service_handles_3ds.MOVE_DESCRIPTOR, obj.handle)
        before = bytes(uc.mem_read(plan['address'], 16))
        if before != plan['reply_bytes_before']:
            raise RuntimeError('reply buffer changed between request and apply')
        uc.mem_write(plan['address'], payload)
        if bytes(uc.mem_read(plan['address'], 16)) != payload:
            raise RuntimeError('ndm reply readback mismatch')
        move.consume(obj.handle)
        plan['primary'].record_kernel_write(
            plan['address'], 16,
            'srv: GetServiceHandle 16B MOVE reply for the typed '
            + endpoint_of(plan).service_name + ' endpoint', plan['trap_pc'])
        reply = payload
    except Exception:
        with contextlib.suppress(Exception):
            uc.mem_write(plan['address'], plan['reply_bytes_before'])
        try:
            handles.close(obj.handle)
            del handles.objects[obj.handle]
            handles.created -= 1
            handles.closed -= 1
            handles._next_handle = before_handle
            entry.transport.sessions = [pair for pair in entry.transport.sessions
                                        if pair[0] is not obj]
            entry.transport.total_connections -= 1
            entry.transport.rollbacks += 1
            _restore_backend_handoff(plan, obj)
        except Exception as cleanup_error:  # noqa: BLE001 - the outer rollback re-verifies all
            plan['staged']['cleanup_error'] = bounded_error(cleanup_error)
        raise
    entry.moves.append(move.as_record())
    del entry.moves[:-16]                     # in place: the list identity is model state
    session.replies_sent += 1
    session.server_session.requests_serviced += 1
    kernel.sync_requests_answered += 1
    service = kernel.srv_service()
    if service is not None:
        service.requests_received += 1
        service.replies_sent += 1
    plan['kind_plan'].committed = True
    return {'ok': True, 'payload': reply,
            'staged': {'handle': obj.handle, 'client_identity': id(client),
                       'server_identity': id(server),
                       'server_session_id': server.session_id,
                       'client_session_id': client.session_id,
                       'new_server_pid': server.bound_pid,
                       'payload': reply}}


def _restore_backend_handoff(plan, client):
    backend = plan['backend']
    server = client.server_session
    backend.server_sessions.pop(server.session_id, None)
    if server.session_id in backend.handed_server_sessions:
        backend.handed_server_sessions.remove(server.session_id)
    if client.session_id in backend.connected_clients:
        backend.connected_clients.remove(client.session_id)
    plan['entry'].transport.active_sessions = max(0, plan['entry'].transport.active_sessions)
    if plan['staged'].get('committed_handoff') is None:
        plan['staged']['committed_handoff'] = False


def _commit_close(runner, uc, plan):
    kernel = plan['kernel']
    handles = kernel.handles
    obj = plan['session']
    handle = plan['handle']
    try:
        closed = handles.close(handle)
    except KeyError:
        return {'ok': False, 'reason': 'unknown_or_closed_handle'}
    if closed is not obj or not obj.closed or not obj.server_session.closed:
        return {'ok': False, 'reason': endpoint_of(plan).reason('close_not_the_owned_session')}
    entry = plan['entry']
    # The accepted `ServiceEntry.close_client` rebinds two lists; here the SAME
    # steps are performed in place so the container identities stay model state.
    pairs = entry.transport.sessions
    pairs[:] = [pair for pair in pairs if pair[0] is not obj]
    entry.closed_clients.append({'client_session_id': obj.session_id,
                                 'server_session_id': obj.server_session.session_id,
                                 'both_closed': obj.closed and obj.server_session.closed})
    del entry.closed_clients[:-16]
    return {'ok': True, 'staged': {'handle': handle, 'client_identity': id(obj),
                                   'server_identity': id(obj.server_session),
                                   'server_session_id': obj.server_session.session_id,
                                   'client_session_id': obj.session_id}}


# ---------------------------------------------------------------------------
# Strong native observer (post-commit, true stop on any inconsistency)
# ---------------------------------------------------------------------------
_OBSERVERS = WeakKeyDictionary()


def binding_count(runner) -> int:
    try:
        return sum(1 for binding in _OBSERVERS.get(runner, ()) if not binding['closed'])
    except TypeError:
        return 0


class _ObserverIdentityError(Exception):
    pass


def endpoint_of(plan) -> service_endpoint_3ds.ServiceEndpoint:
    """The endpoint descriptor of a pending plan (NDM when the plan predates one)."""
    endpoint = plan.get('endpoint') if isinstance(plan, dict) else None
    return endpoint if endpoint is not None else service_endpoint_3ds.ENDPOINT_NDM


def helper_prologue_proof(uc, trap_pc) -> dict:
    """Verify the 14 real helper words before the svc (one relocated `bl` allowed)."""
    failures = []
    words = []
    base = trap_pc - len(HELPER_PROLOGUE) * 4
    for index, (_address, expected) in enumerate(HELPER_PROLOGUE):
        offset = index * 4
        try:
            actual = int.from_bytes(bytes(uc.mem_read(base + offset, 4)), 'little')
        except UcError as error:
            failures.append(f'word_{offset:#x}_unreadable:{bounded_error(error)}')
            continue
        relocated = offset == HELPER_PROLOGUE_RELOCATED_BL_OFFSET
        words.append({'offset': hex(offset), 'expected': hex(expected), 'actual': hex(actual),
                      'relocated_pc_relative': relocated,
                      'opcode_is_bl': (actual & 0x0F000000) == 0x0B000000})
        if relocated:
            if (actual & 0x0F000000) != 0x0B000000 or (actual & 0xF0000000) != 0xE0000000:
                failures.append(f'word_{offset:#x}_not_a_bl')
            continue
        if actual != expected:
            failures.append(f'word_{offset:#x}_changed')
    return {'ok': not failures, 'failures': failures, 'base': base,
            'words': words, 'source': HANDLER_SOURCE,
            'name_writer_source': NAME_WRITER_SOURCE,
            'relocated_bl_offset': hex(HELPER_PROLOGUE_RELOCATED_BL_OFFSET)}


def _saved_registers(uc, sp) -> dict:
    """The six registers the real helper pushed, read from the guest stack."""
    names = ('r4', 'r5', 'r6', 'r7', 'r8', 'lr')
    try:
        raw = bytes(uc.mem_read(sp, 4 * len(names)))
    except UcError as error:
        return {'readable': False, 'error': bounded_error(error)}
    values = {name: int.from_bytes(raw[index * 4:index * 4 + 4], 'little')
              for index, name in enumerate(names)}
    values['readable'] = True
    values['sp'] = sp
    return values


def _register_observer(runner, record, plan, uc):
    bindings = _OBSERVERS.setdefault(runner, [])
    if len(bindings) >= BINDING_CAPACITY:
        raise RuntimeError('ndm observer registry capacity exceeded')
    record.setdefault('observers', []).append(
        {'instructions': [], 'native_execution_witness': 'pending',
         'handler_source': HANDLER_SOURCE, 'frozen_handler_words':
             [hex(word) for word in HANDLER_WORDS]})
    endpoint = endpoint_of(plan)
    if plan['kind'] != endpoint.kind_get:
        raw = bytes(uc.mem_read(plan['next_pc'], 4))
        bindings.append({'record': record, 'endpoint': endpoint,
                         'kind': endpoint.kind_close, 'closed': False, 'plan': plan,
                         'kernel': runner.kernel, 'manager': plan['manager'],
                         'primary': plan['primary'], 'uc': uc,
                         'expected_pc': plan['next_pc'], 'expected_raw': raw,
                         'expected_mode': 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm',
                         'handle': plan['handle'], 'stage': 0,
                         'last_hook_count': None,
                         'tls': plan['primary'].slot_base,
                         'final_cpu': architecture_snapshot(uc),
                         'instructions': []})
        return
    raw = bytes(uc.mem_read(plan['next_pc'], len(HANDLER_RAW)))
    if raw != HANDLER_RAW:
        raise RuntimeError('the admitted continuation is not the pinned srv helper bytes')
    prologue = helper_prologue_proof(uc, plan['trap_pc'])
    if not prologue['ok']:
        raise RuntimeError('the executing routine is not the pinned srv helper prologue: '
                           + ','.join(prologue['failures']))
    pop = bytes(uc.mem_read(plan['next_pc'] + len(HANDLER_RAW), 4))
    bindings.append({'record': record, 'endpoint': endpoint,
                     'kind': endpoint.kind_get, 'closed': False, 'plan': plan,
                     'kernel': runner.kernel, 'manager': plan['manager'],
                     'primary': plan['primary'], 'uc': uc,
                     'expected_pc': plan['next_pc'], 'expected_raw': raw,
                     'expected_mode': 'arm', 'pop_raw': pop,
                     'handle': plan['staged']['handle'],
                     'outptr': plan['frozen']['r5'],
                     'tls': plan['primary'].slot_base, 'stage': 0,
                     'last_hook_count': None,
                     'final_cpu': architecture_snapshot(uc), 'instructions': [],
                     'dataloads': [], 'stores': [], 'return_proof': None,
                     'frozen_lr': plan['frozen']['lr'], 'prologue': prologue,
                     'stack': _saved_registers(uc, plan['frozen']['sp']),
                     'caller_lr': _saved_registers(uc, plan['frozen']['sp'])['lr']})
    watch = {'address': plan['frozen']['r5'],
             'buffer': endpoint.name + '_service_handle_outptr',
             'field': 'client_session_handle', 'offset': 0,
             'expected_value': plan['staged']['handle'], 'captures': []}
    runner.watch_scope.bind(watch, runner.count, (plan['next_pc'] + 12, HANDLER_RAW[12:16]),
                            (plan['next_pc'], plan['next_pc'] + 24),
                            key=(endpoint.name + ' get outptr', runner.count))
    bindings[-1]['store_watch'] = watch
    for offset, role in ((8, 'reply_word3_handle'), (16, 'reply_word1_result')):
        read = {'base': plan['address'], 'size': 16, 'captures': [], 'role': role}
        runner.watch_scope.bind(read, runner.count,
                                (plan['next_pc'] + offset, HANDLER_RAW[offset:offset + 4]),
                                (plan['next_pc'], plan['next_pc'] + 24),
                                kind='read', key=(endpoint.name + ' get read', offset, runner.count))
        bindings[-1].setdefault('read_watches', []).append(read)
        # The engine's own read hook records into `reply_read_watches` (the same
        # bounded sampler the accepted SM path uses); the host never reads for the
        # guest.
        runner.reply_read_watches.append(read)


def observe(runner, uc, pc, size):
    """Per-code-hook strong witness: identity, frozen bytes, real reads/stores."""
    bindings = _OBSERVERS.get(runner)
    if not bindings:
        return
    for binding in bindings:
        if binding['closed']:
            continue
        record = binding['record']
        endpoint = binding.get('endpoint') or service_endpoint_3ds.ENDPOINT_NDM
        if all(item is not record for item in getattr(runner, endpoint.records_attr, ())):
            binding['closed'] = True
            continue
        observer = record['observers'][0]
        try:
            manager = runner.kernel.thread_manager
            if (binding['kernel'] is not runner.kernel or binding['uc'] is not uc
                    or binding['manager'] is not manager
                    or binding['primary'] is not runner.kernel.thread_state
                    or (manager is not None
                        and manager.current_id != binding['primary'].thread_id)):
                raise _ObserverIdentityError('observer_strong_identity_changed')
            live = _live_roots(runner.kernel, runner, uc, binding['plan'], handle=binding.get('handle'))
            if live['objects'].get('manager') is not binding['plan']['roots']['objects']['manager']:
                raise _ObserverIdentityError('observer_manager_replaced')
            if live['objects'].get('entry') is not binding['plan']['roots']['objects']['entry']:
                raise _ObserverIdentityError('observer_entry_replaced')
            if live['objects'].get('backend') is not binding['plan']['roots']['objects']['backend']:
                raise _ObserverIdentityError('observer_backend_replaced')
            if live['objects'].get('sessions_map') is not binding['plan']['roots']['objects']['sessions_map']:
                raise _ObserverIdentityError('observer_session_map_replaced')
            if (live['values'].get('tls_base_programmed') is not True
                    or live['values'].get('geometry')
                    != binding['plan']['roots']['values']['geometry']):
                raise _ObserverIdentityError('observer_geometry_or_tls_changed')
            if manager is not None and live['values'].get('primary_status') != 'Running':
                raise _ObserverIdentityError('observer_primary_not_running')
            frozen_peers = binding['plan']['roots']['values'].get('peer_projection')
            if (frozen_peers is not None
                    and live['values'].get('peer_projection') != frozen_peers):
                raise _ObserverIdentityError('observer_peer_roots_changed')
            current = runner.count
            if binding['last_hook_count'] is not None and current <= binding['last_hook_count']:
                raise _ObserverIdentityError('code_hook_counter_not_increasing')
            binding['last_hook_count'] = current
            if binding['kind'] == endpoint.kind_close:
                _observe_close(runner, uc, pc, size, binding, observer)
            else:
                _observe_get(runner, uc, pc, size, binding, observer)
        except _ObserverIdentityError as error:
            _observer_stop(runner, uc, binding, observer, str(error))
            return
        except Exception as error:  # noqa: BLE001 - an unreadable witness is incomplete
            _observer_stop(runner, uc, binding, observer, 'observer_error:' + bounded_error(error))
            return


def _observe_get(runner, uc, pc, size, binding, observer):
    base = binding['expected_pc']
    stage = binding['stage']
    if stage == 0:
        if pc != base or size != 4:
            raise _ObserverIdentityError('first_hook_pc_mismatch')
        actual = bytes(uc.mem_read(pc, 4))
        if actual != HANDLER_RAW[:4]:
            raise _ObserverIdentityError('first_hook_bytes_changed')
        live = architecture_snapshot(uc)
        if live != binding['final_cpu']:
            raise _ObserverIdentityError('first_hook_cpu_differs_from_committed_final')
        entry = {'role': 'transport_result_test', 'pc': pc, 'raw_hex': actual.hex(),
                 'frozen_raw_hex': HANDLER_RAW[:4].hex(), 'mode': 'arm',
                 'hook_count': runner.count,
                 'architecture_sha256': canonical_sha256(live),
                 'committed_final_cpu_sha256': canonical_sha256(binding['final_cpu']),
                 'owner_thread_id': binding['primary'].thread_id,
                 'frozen_lr': live['gpr']['lr'], 'frozen_sp': live['gpr']['sp'],
                 'tls_base': live['tpidruro']}
        _append(observer, entry, binding)
        binding['stage'] = 1
        return
    if stage == 1:
        if pc != base + 4 or size != 4:
            raise _ObserverIdentityError('second_hook_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != HANDLER_RAW[4:8]:
            raise _ObserverIdentityError('second_hook_bytes_changed')
        if uc.reg_read(arm.UC_ARM_REG_PC) != pc:
            raise _ObserverIdentityError('second_hook_pc_register_mismatch')
        # The BMI has NOT executed yet: only the expected target and the flags it
        # will read are recorded here. The decision is proven by the NEXT hook.
        cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
        _append(observer, {'role': 'negative_result_branch', 'pc': pc,
                           'raw_hex': HANDLER_RAW[4:8].hex(), 'mode': 'arm',
                           'hook_count': runner.count,
                           'branch_expected_target': base + 20,
                           'flags_before_branch': {'cpsr': cpsr,
                                                   'n': (cpsr >> 31) & 1,
                                                   'z': (cpsr >> 30) & 1},
                           'branch_decision_recorded': False,
                           'claim': 'decision_proven_by_the_next_hook'}, binding)
        binding['stage'] = 2
        return
    if stage == 2:
        if pc != base + 8 or size != 4:
            raise _ObserverIdentityError('reply_word3_load_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != HANDLER_RAW[8:12]:
            raise _ObserverIdentityError('reply_word3_load_bytes_changed')
        cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
        _append(observer, {'role': 'reply_word3_load', 'pc': pc,
                           'raw_hex': HANDLER_RAW[8:12].hex(), 'mode': 'arm',
                           'hook_count': runner.count,
                           'tls_offset': 0xC,
                           'expected_loaded_value': binding['handle'],
                           'branch_not_taken_proven': True,
                           'branch_proof': ('pc == base+8 (the fall-through) while the '
                                            'recorded BMI target was base+20'),
                           'flags_at_fall_through': {'cpsr': cpsr, 'n': (cpsr >> 31) & 1}},
                 binding)
        binding['stage'] = 3
        return
    if stage == 3:
        if pc != base + 12 or size != 4:
            raise _ObserverIdentityError('outptr_store_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != HANDLER_RAW[12:16]:
            raise _ObserverIdentityError('outptr_store_bytes_changed')
        if uc.reg_read(arm.UC_ARM_REG_R0) != binding['handle']:
            raise _ObserverIdentityError('stored_value_is_not_the_new_handle')
        entry = {'role': 'guest_store_of_new_handle', 'pc': pc,
                 'raw_hex': HANDLER_RAW[12:16].hex(), 'mode': 'arm',
                 'hook_count': runner.count, 'outptr': binding['outptr'],
                 'r0': uc.reg_read(arm.UC_ARM_REG_R0),
                 'value_being_stored': uc.reg_read(arm.UC_ARM_REG_R0),
                 'matches_new_handle': uc.reg_read(arm.UC_ARM_REG_R0) == binding['handle'],
                 'hook_fires_before_execution': True,
                 'readback_deferred_to_next_hook': True}
        binding['stores'].append(entry)
        _append(observer, entry, binding)
        binding['stage'] = 4
        return
    if stage == 4:
        # The IMMEDIATE next instruction after the STR: the real readback happens
        # here, bound to the engine's own store capture and to the two hook counts.
        if pc != base + 16 or size != 4:
            raise _ObserverIdentityError('reply_word1_load_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != HANDLER_RAW[16:20]:
            raise _ObserverIdentityError('reply_word1_load_bytes_changed')
        watch = binding.get('store_watch') or {}
        captures = [capture for capture in watch.get('captures', ())
                    if capture.get('matches_expected') and capture.get('pc') == base + 12]
        if len(captures) != 1 or watch.get('writer_verified') is not True:
            raise _ObserverIdentityError('native_store_event_missing')
        outptr_value = int.from_bytes(bytes(uc.mem_read(binding['outptr'], 4)), 'little')
        if outptr_value != binding['handle']:
            raise _ObserverIdentityError('outptr_readback_at_next_hook_mismatch')
        store = binding['stores'][0]
        store['fresh_readback_at_next_hook'] = {
            'pc': pc, 'hook_count': runner.count,
            'store_hook_count': base + 12 and store['hook_count'],
            'next_hook_count': runner.count,
            'counter_strictly_increased': runner.count > store['hook_count'],
            'guest_instructions_since_store': 1,
            'value': outptr_value, 'matches_new_handle': outptr_value == binding['handle'],
            'native_store_event': {'pc': captures[0]['pc'], 'value': captures[0]['value'],
                                   'writer_verified': captures[0].get('writer_verified'),
                                   'instruction_bytes': captures[0].get('instruction_bytes')}}
        observer['instructions'][3]['fresh_readback_at_next_hook'] = \
            store['fresh_readback_at_next_hook']
        _append(observer, {'role': 'reply_word1_load', 'pc': pc,
                           'raw_hex': HANDLER_RAW[16:20].hex(), 'mode': 'arm',
                           'hook_count': runner.count,
                           'tls_offset': 0x4,
                           'expected_loaded_value': 0,
                           'store_readback_proven': True,
                           'store_hook_count': store['hook_count'],
                           'next_hook_count': runner.count}, binding)
        binding['stage'] = 5
        return
    if stage == 5:
        if pc != base + 20 or size != 4:
            raise _ObserverIdentityError('post_result_hook_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != binding['pop_raw']:
            raise _ObserverIdentityError('closing_pop_bytes_changed')
        if uc.reg_read(arm.UC_ARM_REG_R0) != 0:
            raise _ObserverIdentityError('result_word_is_not_zero')
        result_word = int.from_bytes(bytes(uc.mem_read(binding['tls'] + 0x84, 4)), 'little')
        if result_word != 0:
            raise _ObserverIdentityError('reply_result_word_not_zero')
        _append(observer, {'role': 'reply_result_load', 'pc': pc,
                           'raw_hex': binding['pop_raw'].hex(), 'mode': 'arm',
                           'hook_count': runner.count, 'r0': 0,
                           'reply_word1': result_word,
                           'closing_instruction_bytes': binding['pop_raw'].hex(),
                           'pop_execution_claimed': False,
                           'claim': 'only the Result load is closed here'}, binding)
        binding['stage'] = 6
        return
    if stage == 6:
        # The real helper's own prologue saved the caller LR on the guest stack;
        # the closing `pop {...,pc}` returns exactly there. This is the STACK
        # value, not the trap-time LR (which the helper's own `bl` overwrote).
        expected = binding['caller_lr'] & 0xFFFFFFFE
        if pc != expected:
            raise _ObserverIdentityError('caller_return_pc_mismatch')
        _append(observer, {'role': 'caller_return', 'pc': pc,
                           'mode': 'thumb' if binding['caller_lr'] & 1 else 'arm',
                           'hook_count': runner.count,
                           'caller_lr_from_guest_stack': binding['caller_lr'],
                           'trap_time_lr_overwritten_by_helper_bl': binding['frozen_lr'],
                           'returned_to_frozen_caller': True,
                           'pop_execution_claimed': False,
                           'saved_registers_on_guest_stack': binding['stack']}, binding)
        binding['stage'] = 7
        _verify_native_complete(binding, observer)
        binding['closed'] = True


def _next_control_flow(op: int, pc: int, size: int, lr: int, mode: str) -> dict:
    """Decode what the FIRST hook instruction must do to the control flow.

    Only two forms are admitted, and both are decided from the REAL instruction
    bytes (never from "another hook arrived"):
      * ``bx lr`` / ``blx lr``  -> target ``lr & ~1``, mode from ``lr & 1``;
      * a data-processing / load-store / coprocessor instruction that writes NO
        PC      -> sequential ``pc + size`` in the same mode.
    Everything else (B/BL, a load or DP write to r15, an unknown encoding) is
    refused, because the next PC could not be derived from the instruction.
    """
    if op in (0xE12FFF1E, 0xE12FFF3E):        # bx lr / blx lr
        return {'kind': 'return_via_lr', 'raw_mnemonic': 'bx lr' if op == 0xE12FFF1E else 'blx lr',
                'pc': lr & 0xFFFFFFFE, 'mode': 'thumb' if lr & 1 else 'arm',
                'target_from': 'lr'}
    top = (op >> 25) & 0x7
    if top == 0b101:                          # B / BL immediate
        return {'kind': 'branch_refused', 'pc': None, 'mode': None}
    if ((op >> 26) & 0x3) == 0b00 and ((op >> 12) & 0xF) == 0xF:
        return {'kind': 'writes_pc_refused', 'pc': None, 'mode': None}
    if ((op >> 26) & 0x3) == 0b01 and ((op >> 12) & 0xF) == 0xF:
        return {'kind': 'load_to_pc_refused', 'pc': None, 'mode': None}
    return {'kind': 'sequential', 'pc': pc + size, 'mode': mode, 'target_from': 'fallthrough'}


def _observe_close(runner, uc, pc, size, binding, observer):
    if binding['stage'] == 0:
        if pc != binding['expected_pc'] or size != 4:
            raise _ObserverIdentityError('close_return_pc_mismatch')
        actual = bytes(uc.mem_read(pc, 4))
        if actual != binding['expected_raw']:
            raise _ObserverIdentityError('close_return_bytes_changed')
        if uc.reg_read(arm.UC_ARM_REG_R0) != 0:
            raise _ObserverIdentityError('close_transport_result_not_zero')
        live = architecture_snapshot(uc)
        if live != binding['final_cpu']:
            raise _ObserverIdentityError('close_first_hook_cpu_differs_from_committed_final')
        if live['tpidruro'] != binding['tls']:
            raise _ObserverIdentityError('close_first_hook_tls_changed')
        lr = uc.reg_read(arm.UC_ARM_REG_LR)
        op = int.from_bytes(actual, 'little')
        flow = _next_control_flow(op, pc, size, lr,
                                 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm')
        if flow.get('pc') is None:
            raise _ObserverIdentityError('close_control_flow_not_admitted:' + str(flow.get('kind')))
        binding['first'] = {'pc': pc, 'raw_hex': actual.hex(), 'op': op, 'size': size,
                            'lr': lr, 'mode': 'arm' if not uc.reg_read(
                                arm.UC_ARM_REG_CPSR) & 0x20 else 'thumb',
                            'flow': flow, 'cpu': live}
        # FIRST HOOK: independent observation. No claim about what it will do.
        _append(observer, {'role': 'close_svc_return', 'pc': pc,
                           'raw_hex': actual.hex(), 'hook_count': runner.count, 'r0': 0,
                           'opcode': hex(op), 'decoded_control_flow': flow['kind'],
                           'expected_next_pc': flow['pc'], 'expected_next_mode': flow['mode'],
                           'frozen_lr': lr, 'tls_base': live['tpidruro'],
                           'architecture_sha256': canonical_sha256(live),
                           'committed_final_cpu_sha256': canonical_sha256(binding['final_cpu']),
                           'independent': True, 'previous_instruction_claimed': False}, binding)
        binding['stage'] = 1
        return
    if binding['stage'] == 1:
        first = binding['first']
        if pc != first['flow']['pc']:
            raise _ObserverIdentityError('close_next_pc_violates_decoded_flow')
        mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
        if mode != first['flow']['mode']:
            raise _ObserverIdentityError('close_next_mode_violates_decoded_flow')
        if first['flow']['kind'] == 'return_via_lr':
            if uc.reg_read(arm.UC_ARM_REG_LR) != first['lr']:
                raise _ObserverIdentityError('close_lr_changed_before_return')
        if size != (2 if mode == 'thumb' else 4):
            raise _ObserverIdentityError('close_next_size_wrong_for_mode')
        fresh = bytes(uc.mem_read(pc, size))
        _append(observer, {'role': 'close_next_instruction', 'pc': pc, 'mode': mode,
                           'size': size, 'raw_hex': fresh.hex(),
                           'hook_count': runner.count,
                           'decoded_from': first['flow']['kind'],
                           'target_from': first['flow'].get('target_from'),
                           'lr_unchanged': (uc.reg_read(arm.UC_ARM_REG_LR) == first['lr']),
                           'previous_instruction_executed': True,
                           'proof': ('the second hook is exactly the PC/mode the FIRST '
                                     'instruction bytes require'),
                           'closed_handle': binding['handle']}, binding)
        binding['stage'] = 2
        _verify_close_complete(binding, observer)
        binding['closed'] = True


def standard_record_bytes(record) -> int:
    """The REAL whole-record size: default ``json.dumps(record).encode()`` bytes.

    This is exactly the measure a report reader applies to the saved record
    (``len(json.dumps(transaction).encode())``), so the sealed field below can be
    recomputed independently instead of trusting a cached fragment size.
    """
    return len(json.dumps(record).encode())


def _seal_record_size(record, mirror=None) -> int | None:
    """Seal ``serialized_bytes`` (and an optional mirror) to a REAL fixed point.

    The sealed number is the standard JSON byte length of the WHOLE record,
    including the size field itself, so its own digit width is part of the
    measurement.  ``mirror`` is a ``(key, key)`` path (the accepted linearization
    ``record_bytes``) that must equal the same value.  Returns the sealed size,
    or ``None`` when no fixed point is reached - a stale value is never left in
    place.
    """
    if mirror is not None:
        record[mirror[0]][mirror[1]] = None
    record['serialized_bytes'] = None
    for _ in range(12):
        size = standard_record_bytes(record)
        stable = (record.get('serialized_bytes') == size
                  and (mirror is None or record[mirror[0]][mirror[1]] == size))
        record['serialized_bytes'] = size
        if mirror is not None:
            record[mirror[0]][mirror[1]] = size
        if stable:
            return size
    record['serialized_bytes'] = None
    if mirror is not None:
        record[mirror[0]][mirror[1]] = None
    return None


def _record_bound_ok(sealed) -> bool:
    """The commit gate: a REAL sealed size plus the proven observer headroom."""
    return (type(sealed) is int and sealed >= 0
            and sealed + OBSERVER_HEADROOM_BYTES < MAX_RECORD_BYTES)


def _prospective_record(binding, observer, instructions=None) -> dict:
    """The FULL record as it would be stored right now (no shared mutable watch).

    Every part that can grow is included: the candidate instructions, the closed
    real read captures, the store/readback evidence, any error and the sealed
    size field. Nothing is measured from a fragment only.
    """
    record = copy.deepcopy(binding['record'])
    observers = record.get('observers') or [{}]
    projected = observers[0]
    projected['instructions'] = (list(instructions) if instructions is not None
                                 else list(observer.get('instructions') or ()))
    watches = binding.get('read_watches', ())
    projected['dataloads'] = [{'role': watch.get('role'), 'base': watch.get('base'),
                               'size': watch.get('size'),
                               'captures': copy.deepcopy(list(watch.get('captures', ())[:4]))}
                              for watch in watches]
    projected['store_readback'] = copy.deepcopy(list(binding.get('stores', ())[:1]))
    projected['native_execution_witness'] = observer.get('native_execution_witness')
    projected['incomplete_reason'] = observer.get('incomplete_reason')
    projected['prologue'] = copy.deepcopy(observer.get('helper_prologue'))
    record['serialized_bytes'] = None
    return record


def _append(observer, entry, binding):
    """Append one native instruction record only when the WHOLE record still fits.

    The prospective copy is sealed FIRST (so its own size field, the growing
    instruction list and every other already-recorded payload all count) and the
    live record is re-sealed after the append: the published ``serialized_bytes``
    is never a stale pre-append fragment.
    """
    record = binding['record']
    mirror = ('linearization', 'record_bytes') if isinstance(
        record.get('linearization'), dict) else None
    candidate = observer['instructions'] + [entry]
    prospective = _prospective_record(binding, observer, candidate)
    sealed = _seal_record_size(prospective, mirror)
    if not _record_bound_ok(sealed):
        raise _ObserverIdentityError('observer_record_capacity')
    observer['instructions'] = candidate
    _seal_record_size(record, mirror)


def _verify_native_complete(binding, observer):
    roles = [entry['role'] for entry in observer['instructions']]
    if roles != ['transport_result_test', 'negative_result_branch', 'reply_word3_load',
                 'guest_store_of_new_handle', 'reply_word1_load', 'reply_result_load',
                 'caller_return']:
        raise _ObserverIdentityError('native_roles_incomplete')
    store = binding['stores'][0]
    if not store.get('fresh_readback_at_next_hook', {}).get('matches_new_handle'):
        raise _ObserverIdentityError('native_store_readback_missing')
    observer['native_execution_witness'] = 'all_roles_and_next_hook_readback_confirmed'
    observer['all_code_bytes_match_pinned_handler'] = True
    observer['helper_prologue'] = binding['prologue']
    observer['handler_source'] = HANDLER_SOURCE
    observer['store_readback_confirmed'] = True
    watches = binding.get('read_watches', [])
    observer['dataloads'] = [{'role': watch['role'], 'base': watch['base'],
                              'size': watch['size'],
                              'captures': watch['captures'][:4]} for watch in watches]
    observer['dataloads_are_real_mem_reads'] = bool(watches) and all(
        any(capture.get('writer_verified')
            and capture.get('destination_holds_the_read_value')
            for capture in watch['captures']) for watch in watches)
    _seal_record_size(binding['record'], ('linearization', 'record_bytes')
                      if isinstance(binding['record'].get('linearization'), dict) else None)


def _verify_close_complete(binding, observer):
    observer['native_execution_witness'] = 'svc_return_and_next_instruction_confirmed'
    observer['closed_handle'] = binding['handle']
    _seal_record_size(binding['record'], ('linearization', 'record_bytes')
                      if isinstance(binding['record'].get('linearization'), dict) else None)


def _observer_stop(runner, uc, binding, observer, reason):
    binding['closed'] = True
    try:
        bounded_reason = record_bound.bounded_text(str(reason))[:400]
    except Exception:  # noqa: BLE001 - a hostile __str__ cannot become a second exception
        bounded_reason = 'observer_reason_unprintable'
    observer['incomplete_reason'] = bounded_reason
    record = binding['record']
    record['observer_truncated'] = True
    projected = None
    try:
        mirror = ('linearization', 'record_bytes') if isinstance(
            record.get('linearization'), dict) else None
        projected = _seal_record_size(record, mirror)
    except Exception:  # noqa: BLE001 - a measurement failure is reported as unknown
        projected = None
    endpoint = binding.get('endpoint') or service_endpoint_3ds.ENDPOINT_NDM
    runner.stop(endpoint.reason('postcommit_observation_failed'),
                {'terminal': True, 'transaction_committed': True, 'guest_resumed': True,
                 'reason': bounded_reason, 'kind': binding['kind'],
                 'prospective_record_bytes': projected,
                 'record_bound_ok': (projected is not None
                                     and projected < MAX_RECORD_BYTES),
                 'record_sha256': canonical_sha256(record),
                 'note': ('the transaction is committed; the native witness could not be '
                          'completed, so the run stops instead of claiming it')})


def record(runner, endpoint=None) -> dict | None:
    endpoint = endpoint or service_endpoint_3ds.ENDPOINT_NDM
    records = list(getattr(runner, endpoint.records_attr, ()))
    if not records:
        return None
    # Defensive final seal of EVERY published record (the appends already seal,
    # so this is the same fixed point) and the real maximum of the family.
    sizes = []
    for transaction in records:
        mirror = ('linearization', 'record_bytes') if isinstance(
            transaction.get('linearization'), dict) else None
        sizes.append(_seal_record_size(transaction, mirror))
    return {'kind': endpoint.transactions_key, 'capacity': RECORD_CAPACITY,
            'count': len(records), 'transactions': records,
            'serialized_bytes_max': max((size for size in sizes
                                         if type(size) is int), default=None),
            'serialized_bytes_all_sealed': all(type(size) is int for size in sizes),
            'serialized_bytes_measure': ('len(json.dumps(transaction).encode()) of the '
                                         'WHOLE record including its own size field'),
            'observer_bindings_open': binding_count(runner),
            'note': ('deferred stopped-engine transactions for the typed '
                     + endpoint.service_name + ' endpoint only; replies are the real '
                     '16-byte MOVE written by this module, the business RPC path never '
                     'reaches it')}
