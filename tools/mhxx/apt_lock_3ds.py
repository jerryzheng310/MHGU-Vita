"""APT GetLockHandle attr0 only: startup-owned unlocked mutex, COPY not MOVE.

apt.cpp:369-390; applet_manager.cpp:378-392,1773-1775; ipc_helpers.h:176-202.
No Applet/launcher/power state is invented. State0 is explicit reference compatibility.
"""
from __future__ import annotations

from typing import TYPE_CHECKING

import srv_ipc

if TYPE_CHECKING:
    from kernel_3ds import ThreadState

POLICIES = ('none', 'get-lock-attr0')


class ServiceMutexBacking:
    def __init__(self):
        self.name = 'APT_U:Lock'
        self.service_owned = True
        self.guest_refs = 0
        self.holding_owner: ThreadState | None = None
        self.priority: int | None = None
        self.recursion = 0
        self.waiters: tuple = ()
        self.destroyed = False

    def as_record(self):
        return {'type': 'ServiceMutexBacking', 'name': self.name, 'owner_role': 'APT backend strong startup member',
                'numeric_service_pid': None, 'service_owned': self.service_owned, 'service_mutex_count': 1,
                'guest_refs': self.guest_refs, 'holding_owner': self.owner_record(), 'recursion': self.recursion,
                'priority': self.priority, 'object_key': 'service:APT_U:Lock', 'currently_unlocked': self.recursion == 0,
                'waiters': [{'thread_id': t.thread_id, 'pending_contains_same_mutex': self in t.pending_mutexes}
                            for t in self.waiters], 'destroyed': self.destroyed, 'initial_locked': False,
                'creation_phase': 'explicit backend startup before first guest instruction; not lazy GetLock',
                'application_mutex_charge': 0, 'application_commit_charge': 0,
                'source': 'applet_manager.cpp:1773-1775 CreateMutex(false,APT_U:Lock); shared_ptr member h:439/592',
                'limits': 'GetLock never acquires; optional first Acquire only; recursive/contended '
                          'waits unsupported; Release implemented only for the opt-in single-waiter '
                          'transfer and owner-held/no-waiter subsets; every other Release/Exit unsupported'}

    def owner_record(self):
        from kernel_3ds import ThreadState
        owner = self.holding_owner
        if owner is None:
            return None
        if not isinstance(owner, ThreadState):
            return {'invalid_owner_type': type(owner).__name__}
        return {'thread_id': owner.thread_id, 'tls_base': owner.slot_base,
                'strong_actual_thread_reference': True, 'held_contains_same_mutex': self in owner.held_mutexes}


class ServiceMutexRef:
    def __init__(self, backing: ServiceMutexBacking, owner_pid: int, pc: int, count: int):
        self.type = 'ServiceMutexRef'
        self.handle = 0
        self.backing: ServiceMutexBacking | None = backing
        self.owner_pid = owner_pid
        self.create_pc, self.create_insn_count = pc, count
        self.closed = False

    def close(self):
        backing = self.backing
        assert not self.closed and backing is not None and backing.guest_refs > 0
        from kernel_3ds import ThreadState
        owner = backing.holding_owner
        valid_state = ((owner is None and backing.recursion == 0)
                       or (isinstance(owner, ThreadState) and backing.recursion == 1 and backing in owner.held_mutexes))
        assert (backing.service_owned and not backing.destroyed and valid_state
                and all(isinstance(t, ThreadState) and backing in t.pending_mutexes for t in backing.waiters))
        backing.guest_refs -= 1
        self.backing = None
        self.closed = True

    def as_record(self):
        return {'type': self.type, 'handle': self.handle, 'closed': self.closed, 'owner_pid': self.owner_pid,
                'create_pc': self.create_pc, 'create_insn_count': self.create_insn_count,
                'translation': 'COPY descriptor0: service strong source retained; independent guest alias',
                'backing': self.backing.as_record() if self.backing is not None else None}


def owned_backend(kernel, session):
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    peer = getattr(session, 'server_session', None)
    if (entry is None or peer is None or backend is None or kernel.handles is None
            or kernel.process_identity is None or getattr(session, 'closed', True)
            or session.port is not entry.transport or peer.port is not entry.transport
            or backend.server_sessions.get(peer.session_id) is not peer or peer.client_session is not session
            or peer.closed or kernel.handles.lookup(session.handle) is not session
            or session.owner_pid != kernel.process_identity.pid or peer.owner_pid != kernel.process_identity.pid):
        return None
    return backend


class GetLockPlan:
    def __init__(self, snapshot: srv_ipc.RequestSnapshot, backing: ServiceMutexBacking):
        self.snapshot, self.backing = snapshot, backing
        self.address = snapshot.command_buffer
        self.committed = False


def prepare(kernel, session, snapshot: srv_ipc.RequestSnapshot | None):
    def no(reason):
        return {'ok': False, 'reason': reason, 'reply_sent': False}
    backend = owned_backend(kernel, session)
    if backend is None:
        return no('foreign_apt_session')
    if kernel.apt_lock != 'get-lock-attr0' or backend.lock is None:
        return no('apt_lock_profile_disabled')
    if (snapshot is None or not snapshot.header.known or snapshot.header.value != 0x10040
            or snapshot.header.section != 'header' or snapshot.header.index != 0
            or snapshot.header.address != snapshot.command_buffer
            or len(snapshot.normal_words) != 1 or snapshot.translate_words):
        return no('invalid_apt_get_lock_request')
    word = snapshot.normal_words[0]
    if (not word.known or type(word.value) is not int or word.value != 0
            or word.section != 'normal' or word.index != 0 or word.address != snapshot.command_buffer + 4):
        return no('unsupported_or_unknown_apt_attributes')
    ts = kernel.thread_state
    if (ts is None or snapshot.command_buffer != ts.slot_base + 0x80 or snapshot.span_limit < 24
            or snapshot.command_buffer + 24 > ts.slot_end() or kernel.tls_owner(snapshot.command_buffer, 24) is not ts):
        return no('invalid_apt_lock_reply_span')
    handles = kernel.handles
    if (handles.open_count >= handles.capacity or not 0 < handles._next_handle <= 0xFFFFFFFF
            or handles._next_handle in (0xFFFF8000, 0xFFFF8001)):
        return no('apt_lock_namespace_full')
    backing = backend.lock
    if not backing.service_owned or backing.destroyed or backing.holding_owner is not None or backing.recursion or backing.waiters:
        return no('unsupported_service_mutex_state')
    return {'ok': True, 'plan': GetLockPlan(snapshot, backing)}


def complete(kernel, answer, writer, pc, count):
    plan = answer.apt_lock
    if plan is None or plan.committed:
        return {'ok': False, 'reason': 'invalid_apt_lock_transaction'}
    checked = prepare(kernel, answer.session, plan.snapshot)
    if not checked['ok'] or checked['plan'].backing is not plan.backing:
        return {'ok': False, 'reason': checked.get('reason', 'apt_lock_backing_changed')}
    handles = kernel.handles
    backing = plan.backing
    before = backing.as_record()
    obj = ServiceMutexRef(backing, kernel.process_identity.pid, pc, count)
    next_handle = handles._next_handle
    allocated = False
    try:
        handles.allocate('ServiceMutexRef', pc, count, session=obj)
        allocated = True
        reply = srv_ipc.ReplyPlan(plan.address, (0x100C2, 0, 0, 0, 0, obj.handle))
        writer(reply)
    except Exception:
        if allocated:
            handles.close(obj.handle)
            del handles.objects[obj.handle]
            handles.created -= 1
            handles.closed -= 1
            handles._next_handle = next_handle
        raise
    plan.committed = True
    session = answer.session
    backend = owned_backend(kernel, session)
    assert backend is not None
    backend.requests_received += 1
    backend.replies_sent += 1
    session.replies_sent += 1
    session.server_session.requests_serviced += 1
    kernel.sync_requests_answered += 1
    return {'ok': True, 'handle': obj.handle, 'reply': reply,
            'backing_before': before, 'backing_after': backing.as_record(),
            'copy': {'descriptor': 0, 'mode': 'COPY, not MOVE', 'source_ownership_retained': True,
                     'same_startup_backing': obj.backing is backend.lock, 'guest_handle': obj.handle,
                     'acquire_performed': False, 'numeric_sender_pid': None},
            'attributes': {'input': 0, 'corrected': 0, 'rule': 'Application0 echo; no lastLauncher access'},
            'state': {'value': 0, 'provenance': 'explicit reference-compatible constant from GetLockHandleResult; NOT Nintendo hardware/power capture'}}
