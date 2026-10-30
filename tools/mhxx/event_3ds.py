"""Application-owned, initially unsignaled OneShot event backing and references.

These objects are separate from APT's service-owned event objects and from the
Application Commit, Thread, and Mutex ledgers. This module implements no SVC,
wait, signal, clear or guest DuplicateHandle operations.
"""
from __future__ import annotations

import event_wait_retention
import resource_3ds


class ApplicationEventRegistry:
    def __init__(self, application: resource_3ds.ResourceLimit):
        if application.category != resource_3ds.RESOURCE_LIMIT_CATEGORY_APPLICATION:
            raise ValueError('events require the Application resource category')
        self.application = application
        self.maximum = 32
        self.live: dict[int, ApplicationEventBacking] = {}
        self.next_object_id = 1

    def publish(self, backing: ApplicationEventBacking):
        if (backing.registry is not self or backing.object_id != self.next_object_id
                or backing.destroyed or backing.guest_refs <= 0
                or len(self.live) >= self.maximum):
            raise ValueError('invalid Application event publication')
        self.live[backing.object_id] = backing
        self.next_object_id += 1

    def as_record(self):
        return {'resource_type': 3, 'resource_name': 'Event',
                'category': self.application.category, 'maximum': self.maximum,
                'current': len(self.live), 'objects': [b.as_record() for b in self.live.values()],
                'accounting': 'Application-owned live backings; excludes service-owned APT events'}


class ApplicationEventBacking:
    def __init__(self, registry: ApplicationEventRegistry, created_by_thread: int):
        self.registry = registry
        self.object_id = registry.next_object_id
        self.created_by_thread = created_by_thread
        self.reset_type = 'OneShot'
        self.signaled = False
        self.guest_refs = 0
        self.destroyed = False

    def as_record(self):
        return {'type': 'ApplicationEventBacking', 'object_id': self.object_id,
                'created_by_thread': self.created_by_thread, 'reset_type': self.reset_type,
                'signaled': self.signaled, 'guest_refs': self.guest_refs,
                'destroyed': self.destroyed, 'owner': 'Application'}


class EventRef:
    def __init__(self, backing: ApplicationEventBacking, pc: int, count: int):
        self.type = 'ApplicationEventRef'
        self.handle = 0
        self.backing: ApplicationEventBacking | None = backing
        self.create_pc = pc
        self.create_insn_count = count
        self.closed = False

    def close(self):
        backing = self.backing
        if self.closed or backing is None or backing.guest_refs <= 0:
            raise ValueError('invalid event reference close')
        if event_wait_retention.retained(backing):
            raise ValueError('active multi-object wait retains this event backing; '
                             'close/wake is not implemented')
        if backing.registry.live.get(backing.object_id) is not backing:
            raise ValueError('event backing is not published')
        backing.guest_refs -= 1
        if backing.guest_refs == 0:
            del backing.registry.live[backing.object_id]
            backing.destroyed = True
        self.backing = None
        self.closed = True

    def as_record(self):
        return {'type': self.type, 'handle': self.handle, 'closed': self.closed,
                'create_pc': self.create_pc, 'create_insn_count': self.create_insn_count,
                'backing': self.backing.as_record() if self.backing is not None else None}
