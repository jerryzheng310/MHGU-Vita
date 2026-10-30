"""Read-only APT GlanceParameter prepare model; deliberately no dispatch/commit.

Compatibility sources are pinned Azahar, NOT hardware. The caller supplies the
stopped current Unicorn engine. No UC writes, reply, handle allocation, event
inference, pending consumption, or late/atomic transaction is implemented here.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Any, cast

import apt_init_3ds
import apt_lock_3ds
import kernel_3ds
import srv_ipc
from unicorn.unicorn import Uc, UcError

COMMIT = '01623d2fb707317410225c0eced82e3e0c84edc1'
LIBCTRU_COMMIT = '1f8d386e375ce734e11a3199eb51b8c98cc7e93a'
SOURCES = (
    f'Azahar {COMMIT} src/core/hle/service/apt/apt_a.cpp:27 (command E)',
    f'Azahar {COMMIT} src/core/hle/service/apt/apt.cpp:537-560 (resize, reply)',
    f'Azahar {COMMIT} src/core/hle/service/apt/applet_manager.cpp:322-341 (non-DSP preserve)',
    f'Azahar {COMMIT} src/core/hle/service/apt/applet_manager.h:33-43,127-132 (Wakeup/vector/null)',
    f'Azahar {COMMIT} src/core/hle/ipc_helpers.h:186-209 (MOVE then static)',
    f'Azahar {COMMIT} src/core/hle/ipc.h:38-63,67-69,88-101 (header/descriptors)',
    f'Azahar {COMMIT} src/core/hle/kernel/hle_ipc.cpp:138-145,240-299 (null/target/copy)',
    f'Azahar {COMMIT} src/core/memory.cpp:234-285,1144-1146 (full WriteBlock)',
    f'libctru {LIBCTRU_COMMIT} libctru/source/services/apt.c:1198-1227 (request/response)',
    f'libctru {LIBCTRU_COMMIT} libctru/include/3ds/svc.h:531-554 (TLS+80/+180)',
    f'libctru {LIBCTRU_COMMIT} libctru/include/3ds/ipc.h:29-32,84-89 (header/static)',
)
SIZE = 0x1000
STATIC_DESCRIPTOR = (SIZE << 14) | (0 << 10) | 2
MOVE_ONE = 0x10 | ((1 - 1) << 26)
REQUEST_WORDS = (srv_ipc.make_ipc_header(0xE, 2, 0), 0x300, SIZE)
UNSUPPORTED = ('other request/header/size/app', 'missing/different pending',
               'DSP signals or non-Wakeup', 'nonempty buffer or non-null object',
               'unknown TLS bytes', 'unowned/non-Running/overlapping TLS',
               'non-RW/executable/unmapped/unknown VMA target',
               'target overlapping any owned TLS page',
               'guest writes, reply commit, CPU return, stale-plan/atomic transaction, Runner')


class GlanceReplyPlan(srv_ipc.ReplyPlan):
    """Keep generic wire encoding, but never inherit unrelated srv provenance."""
    def as_record(self) -> dict:
        record = super().as_record()
        record['source'] = '; '.join(SOURCES)
        record['scope'] = 'read-only Glance reply plan; not sent'
        return record


@dataclass(frozen=True)
class GlancePlan:
    """An observation/expected-identity set, NOT an executable or validated token."""
    kernel: kernel_3ds.Kernel3DS
    session: kernel_3ds.ClientSession
    backend: kernel_3ds.APTServerService
    slot: apt_init_3ds.ApplicationFirst
    pending: dict
    thread: kernel_3ds.ThreadState
    uc: Uc
    snapshot: srv_ipc.RequestSnapshot
    expected_identities: tuple[Any, ...]
    table_address: int
    expected_table: bytes
    # Exact separate masks for request12/table8; neither is laundered as guest.
    request_provenance: tuple[bytes, bytes]
    table_provenance: tuple[bytes, bytes]
    reply: GlanceReplyPlan
    # Raw observations are NOT new known-byte licenses or rollback guarantees.
    expected_reply_before: bytes
    target_address: int
    expected_target_before: bytes
    static_payload: bytes
    expected_service_state: tuple = ()
    expected_tls_state: tuple = ()
    actual_size: int = 0
    null_guest_handle: int = 0
    handles_to_allocate: int = 0
    preserve_pending: bool = True
    preserve_events: bool = True
    source_references: tuple[str, ...] = SOURCES
    unsupported_cases: tuple[str, ...] = UNSUPPORTED


def service_state(slot):
    """Immutable values independent of the pending/event strong references."""
    events = (slot.notification_event, slot.parameter_event)
    if any(type(e.signaled) is not bool or type(e.service_owned) is not bool
           or type(e.destroyed) is not bool or type(e.guest_refs) is not int
           or e.guest_refs < 0 for e in events):
        raise ValueError('unknown_service_event_state')
    return ((slot.active_slot, slot.app_id, slot.attributes, slot.title_id,
             slot.media_type, slot.registered, slot.loaded),
            tuple(slot.pending.items()),
            tuple((e.name, e.signaled, e.service_owned, e.guest_refs, e.destroyed) for e in events))


def _provenance(ts, address, size):
    offset = address - ts.slot_base
    return (bytes(ts.initialized[offset:offset + size]),
            bytes(ts.kernel_written[offset:offset + size]))


def _uc_rw(regions, address, size):
    """Cover the entire range, including adjacent regions; exclude executable."""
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


def _request_valid(snapshot):
    if (not isinstance(snapshot, srv_ipc.RequestSnapshot) or snapshot.span_limit < 36
            or len(snapshot.normal_words) != 2 or snapshot.translate_words):
        return False
    for index, (word, value) in enumerate(zip((snapshot.header, *snapshot.normal_words), REQUEST_WORDS)):
        if (not word.known or type(word.value) is not int or word.value != value
                or word.address != snapshot.command_buffer + index * 4
                or word.section != ('header' if index == 0 else 'normal')
                or word.index != (0 if index == 0 else index - 1)):
            return False
    return True


def prepare(kernel: kernel_3ds.Kernel3DS, session, snapshot, uc):
    """Fail closed with no Result/reply on refusal; observe real current bytes."""
    def no(reason):
        return {'ok': False, 'reason': reason, 'reply_sent': False}

    if not isinstance(session, kernel_3ds.ClientSession):
        return no('foreign_apt_session')
    if not isinstance(uc, Uc) or not callable(getattr(uc, 'cpr_read', None)):
        return no('missing_current_arm_engine')
    backend = apt_lock_3ds.owned_backend(kernel, session)
    entry = kernel.service_registry.get('APT:A')
    if (not isinstance(backend, kernel_3ds.APTServerService) or entry is None
            or entry.server_port.backend is not backend
            or entry.server_port.transport is not session.port
            or entry.client_port.transport is not session.port):
        return no('foreign_apt_backend')
    slot = backend.application
    if kernel.apt_init != 'application-first' or not isinstance(slot, apt_init_3ds.ApplicationFirst):
        return no('unsupported_application_slot')
    if (slot.active_slot != 'Application' or type(slot.app_id) is not int or slot.app_id != 0x300
            or slot.registered is not True or slot.loaded is not False
            or type(slot.attributes) is not int or slot.attributes != 0
            or type(slot.media_type) is not int or slot.media_type != 0xFFFFFFFF
            or type(slot.title_id) is not int or not 0 < slot.title_id <= 0xFFFFFFFFFFFFFFFF
            or kernel.process_state is None or slot.title_id != kernel.process_state.program_id):
        return no('unsupported_application_state')
    events = (slot.notification_event, slot.parameter_event)
    if (events[0] is events[1] or any(not isinstance(e, apt_init_3ds.ServiceEventBacking)
            or not e.service_owned or e.destroyed for e in events)):
        return no('invalid_service_event_backing')
    pending = slot.pending
    if (type(pending) is not dict or set(pending) != {'sender_id', 'destination_id', 'signal', 'buffer', 'object'}
            or any(type(pending[k]) is not int or pending[k] != v
                   for k, v in (('sender_id', 0), ('destination_id', 0x300), ('signal', 1)))
            or type(pending['buffer']) is not bytes or pending['buffer'] != b''
            or pending['object'] is not None):
        return no('unsupported_pending_parameter')
    try:
        expected_service_state = service_state(slot)
    except ValueError:
        return no('unknown_service_event_state')
    if not _request_valid(snapshot):
        return no('invalid_glance_request')
    ts, manager, mm = kernel.thread_state, kernel.thread_manager, kernel.memory_map
    handles = kernel.handles
    if handles is None:
        return no('missing_apt_namespace')
    if (not isinstance(ts, kernel_3ds.ThreadState) or manager is None or not kernel.owns_thread(ts)
            or manager.current_id != ts.thread_id or manager.status.get(ts.thread_id) != 'Running'
            or snapshot.command_buffer != ts.slot_base + 0x80
            or kernel.tls_owner(snapshot.command_buffer, 36) is not ts
            or kernel.tls_owner(ts.slot_base + 0x180, 8) is not ts):
        return no('invalid_current_thread_tls')
    threads = tuple(manager.threads.values())
    for tid, thread in manager.threads.items():
        if (not isinstance(thread, kernel_3ds.ThreadState) or thread.thread_id != tid
                or thread.slot_size != 0x200 or type(thread.slot_index) is not int
                or not 0 <= thread.slot_index < 8
                or thread.slot_base != thread.page_start + thread.slot_index * 0x200
                or not kernel.owns_thread(thread)):
            return no('nonexclusive_tls_slots')
    if any(a is not b and a.slot_base < b.slot_end() and b.slot_base < a.slot_end()
           for a in threads for b in threads):
        return no('nonexclusive_tls_slots')
    if mm is None or not mm.finalized:
        return no('missing_guest_vma')
    table_address = ts.slot_base + 0x180
    if (not ts.is_initialized(snapshot.command_buffer, 12)
            or not ts.is_initialized(table_address, 8)):
        return no('unknown_request_or_static_table_bytes')
    try:
        # The generic Uc stub omits the ARM engine's real cpr_read method.
        if cast(Any, uc).cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
            return no('current_tpidruro_mismatch')
        regions = tuple(uc.mem_regions())
        if not all(_uc_rw(regions, a, n) and _vma_rw(mm, a, n)
                   for a, n in ((snapshot.command_buffer, 36), (table_address, 8))):
            return no('tls_reply_or_table_not_rw')
        raw_request = bytes(uc.mem_read(snapshot.command_buffer, 12))
        if raw_request != struct.pack('<3I', *REQUEST_WORDS):
            return no('stale_request_snapshot')
        table = bytes(uc.mem_read(table_address, 8))
        descriptor, target = struct.unpack('<2I', table)
        if descriptor != STATIC_DESCRIPTOR:
            return no('unsupported_static_descriptor')
        if target == 0 or target + SIZE > 0xFFFFFFFF:
            return no('invalid_static_target_range')
        if any(target < t.page_start + 0x1000 and t.page_start < target + SIZE for t in threads):
            return no('static_target_overlaps_tls_page')
        if not _uc_rw(regions, target, SIZE) or not _vma_rw(mm, target, SIZE):
            return no('static_target_not_mapped_guest_rw')
        target_before = bytes(uc.mem_read(target, SIZE))
        reply_before = bytes(uc.mem_read(snapshot.command_buffer, 36))
    except (UcError, kernel_3ds.MemoryMapError):
        return no('current_memory_unreadable')

    # apt.cpp MakeBuilder(4,4); ipc.h Header fields, MoveHandleDesc(1), StaticBufferDesc.
    # hle_ipc.cpp:268-275 null object => handle0, without Create/namespace charge.
    normal = (0, pending['sender_id'], pending['signal'], min(len(pending['buffer']), SIZE))
    translate = (MOVE_ONE, 0, STATIC_DESCRIPTOR, target)
    reply = GlanceReplyPlan(snapshot.command_buffer,
        (srv_ipc.make_ipc_header(0xE, len(normal), len(translate)), *normal, *translate))
    plan = GlancePlan(kernel, session, backend, slot, pending, ts, uc, snapshot,
        (kernel.process_identity, kernel.process_state, kernel.handles, manager, entry,
         session.port, session.server_session, *events, *threads,
         ts.initialized, ts.kernel_written, ts.kernel_writes, handles.objects,
         manager.threads, manager.status, manager.waits, manager.contexts, manager.backing_waiters),
        table_address, table, _provenance(ts, snapshot.command_buffer, 12),
        _provenance(ts, table_address, 8), reply, reply_before, target, target_before,
        pending['buffer'] + bytes(SIZE - len(pending['buffer'])),
        expected_service_state=expected_service_state,
        expected_tls_state=(bytes(ts.initialized), bytes(ts.kernel_written),
                            tuple(tuple(w.items()) for w in ts.kernel_writes)))
    return {'ok': True, 'plan': plan, 'reply_sent': False}
