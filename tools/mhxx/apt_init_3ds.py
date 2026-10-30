"""Narrow APT first-application state; no generic event or applet API.

This model is not a guest IPC implementation until wired into the kernel and
runner.  Events belong to the service, independently of guest aliases.
"""
from __future__ import annotations

import apt_lock_3ds
import event_wait_retention
import srv_ipc


class InitializePlan:
    def __init__(self, snapshot, slot, title_id):
        self.snapshot = snapshot
        self.address = snapshot.command_buffer
        self.slot = slot
        self.title_id = title_id
        self.committed = False


def prepare(kernel, session, snapshot):
    def no(reason):
        return {'ok': False, 'reason': reason, 'reply_sent': False}
    backend = apt_lock_3ds.owned_backend(kernel, session)
    if backend is None:
        return no('foreign_apt_session')
    slot = backend.application
    if kernel.apt_init != 'application-first' or slot is None:
        return no('apt_init_profile_disabled')
    if not valid_request(snapshot):
        return no('invalid_apt_initialize_request')
    ts, handles, process = kernel.thread_state, kernel.handles, kernel.process_state
    if (ts is None or snapshot.command_buffer != ts.slot_base + 0x80
            or snapshot.command_buffer + 20 > ts.slot_end()
            or kernel.tls_owner(snapshot.command_buffer, 20) is not ts):
        return no('invalid_apt_initialize_tls')
    if process is None or type(process.program_id) is not int or not 0 < process.program_id <= 0xFFFFFFFFFFFFFFFF:
        return no('missing_exheader_program_id')
    if not slot.is_first():
        return no('unsupported_apt_application_state')
    if handles is None or handles.open_count + 2 > handles.capacity:
        return no('apt_initialize_namespace_full')
    start = handles._next_handle
    if (not 0 < start <= 0xFFFFFFFE or start in (0xFFFF8000, 0xFFFF8001)
            or start + 1 in (0xFFFF8000, 0xFFFF8001)
            or start in handles.objects or start + 1 in handles.objects):
        return no('apt_initialize_namespace_full')
    return {'ok': True, 'plan': InitializePlan(snapshot, slot, process.program_id)}


def valid_request(snapshot: srv_ipc.RequestSnapshot | None) -> bool:
    """Require all request bytes to be known and in their canonical locations."""
    if (snapshot is None or snapshot.span_limit < 20 or not snapshot.header.known
            or snapshot.header.value != 0x20080 or snapshot.header.section != 'header'
            or snapshot.header.index != 0 or snapshot.header.address != snapshot.command_buffer
            or len(snapshot.normal_words) != 2 or snapshot.translate_words):
        return False
    for index, expected in enumerate((0x300, 0)):
        word = snapshot.normal_words[index]
        if (not word.known or type(word.value) is not int or word.value != expected
                or word.section != 'normal' or word.index != index
                or word.address != snapshot.command_buffer + 4 * (index + 1)):
            return False
    return True


def copy_reply(address: int, notification_handle: int, parameter_handle: int) -> srv_ipc.ReplyPlan:
    """Build the untranslated 20-byte reply with two COPY aliases in source order."""
    if (type(notification_handle) is not int or type(parameter_handle) is not int
            or not 0 < notification_handle <= 0xFFFFFFFF
            or not 0 < parameter_handle <= 0xFFFFFFFF
            or notification_handle in (0xFFFF8000, 0xFFFF8001)
            or parameter_handle in (0xFFFF8000, 0xFFFF8001)
            or notification_handle == parameter_handle):
        raise ValueError('invalid event aliases')
    return srv_ipc.ReplyPlan(address, (0x20043, 0, 0x04000000,
                                       notification_handle, parameter_handle))


class ServiceEventBacking:
    def __init__(self, name: str):
        self.name = name
        self.signaled = False
        self.service_owned = True
        self.guest_refs = 0
        self.destroyed = False

    def as_record(self):
        return {'type': 'ServiceEventBacking', 'name': self.name,
                'reset_type': 'OneShot', 'signaled': self.signaled,
                'service_owned': self.service_owned, 'guest_refs': self.guest_refs,
                'destroyed': self.destroyed, 'application_event_charge': 0}


class ServiceEventRef:
    def __init__(self, backing: ServiceEventBacking, owner_pid: int, pc: int, count: int):
        self.type = 'ServiceEventRef'
        self.handle = 0
        self.backing: ServiceEventBacking | None = backing
        self.owner_pid = owner_pid
        self.create_pc = pc
        self.create_insn_count = count
        self.closed = False

    def close(self):
        backing = self.backing
        if self.closed or backing is None or not backing.service_owned or backing.guest_refs <= 0:
            raise ValueError('invalid service event reference')
        if event_wait_retention.retained(backing):
            raise ValueError('active multi-object wait retains this service event backing; '
                             'close/wake is not implemented')
        backing.guest_refs -= 1
        self.backing = None
        self.closed = True

    def as_record(self):
        return {'type': self.type, 'handle': self.handle, 'owner_pid': self.owner_pid,
                'closed': self.closed, 'backing': self.backing.as_record() if self.backing else None}


class ApplicationFirst:
    """Explicit reference-compatible first launch; no Home Menu assumed."""
    def __init__(self):
        self.notification_event = ServiceEventBacking('APT:Notification')
        self.parameter_event = ServiceEventBacking('APT:Parameter')
        self.active_slot = None
        self.app_id = 0
        self.attributes = 0
        self.title_id = None
        self.media_type = 0xFFFFFFFF
        self.registered = False
        self.loaded = False
        self.pending = None

    def is_first(self):
        return (self.active_slot is None and self.app_id == 0 and self.attributes == 0
                and self.title_id is None and self.media_type == 0xFFFFFFFF
                and not self.registered and not self.loaded and self.pending is None
                and self.notification_event.service_owned and self.parameter_event.service_owned
                and not self.notification_event.destroyed and not self.parameter_event.destroyed
                and not self.notification_event.signaled and not self.parameter_event.signaled
                and self.notification_event is not self.parameter_event)

    def initialize(self, app_id: int, attributes: int, title_id: int):
        if (event_wait_retention.retained(self.notification_event)
                or event_wait_retention.retained(self.parameter_event)):
            raise ValueError('active multi-object wait retains a service event; signal refused')
        if (type(app_id) is not int or app_id != 0x300 or type(attributes) is not int
                or attributes != 0 or type(title_id) is not int
                or not 0 < title_id <= 0xFFFFFFFFFFFFFFFF or not self.is_first()):
            raise ValueError('unsupported APT first application state or request')
        self.app_id = app_id
        self.attributes = attributes
        self.title_id = title_id
        self.active_slot = 'Application'
        self.registered = True
        self.pending = {'sender_id': 0, 'destination_id': app_id, 'signal': 1,
                        'buffer': b'', 'object': None}
        self.parameter_event.signaled = True

    def as_record(self):
        pending = None if self.pending is None else {**self.pending, 'buffer': self.pending['buffer'].hex()}
        return {'active_slot': self.active_slot, 'app_id': self.app_id, 'attributes': self.attributes,
                'title_id': self.title_id, 'media_type': self.media_type, 'registered': self.registered,
                'loaded': self.loaded, 'pending': pending,
                'notification_event': self.notification_event.as_record(),
                'parameter_event': self.parameter_event.as_record(),
                'policy': 'Azahar-compatible first Application launch, not a hardware capture'}
