"""Typed unlocked mutexes only; object count is independent of App Commit.

Azahar mutex.cpp:33-50, svc.cpp CreateMutex, resource_limit.cpp:181 and
resource_limit.h ResourceLimitType::Mutex=4. No waits, owner references,
priority, acquisition or scheduling semantics are implemented.
"""
from __future__ import annotations

import resource_3ds


class MutexRegistry:
    def __init__(self, application: resource_3ds.ResourceLimit):
        if application.category != resource_3ds.RESOURCE_LIMIT_CATEGORY_APPLICATION:
            raise ValueError('unlocked mutexes require the explicit Application category')
        self.application = application
        self.maximum = 32
        self.live: dict[int, MutexBacking] = {}
        self.next_object_id = 1

    def publish(self, backing: MutexBacking):
        assert backing.registry is self and backing.object_id == self.next_object_id
        assert len(self.live) < self.maximum and backing.guest_refs > 0
        self.live[backing.object_id] = backing
        self.next_object_id += 1

    def as_record(self):
        return {'resource_type': 4, 'resource_name': 'Mutex', 'category': self.application.category,
                'maximum': self.maximum, 'current': len(self.live),
                'objects': [b.as_record() for b in self.live.values()],
                'source': 'Azahar resource_limit.h enum Mutex=4; resource_limit.cpp:181 Application max0x20',
                'accounting': 'live backing objects, not handles or App Commit bytes'}


class MutexBacking:
    def __init__(self, registry: MutexRegistry, created_by_thread: int):
        self.registry = registry
        self.object_id = registry.next_object_id
        self.created_by_thread = created_by_thread
        self.holding_owner = None
        self.recursion = 0
        self.waiters: tuple = ()
        self.priority = None  # not initialized until Acquire in the reference kernel
        self.guest_refs = 0
        self.destroyed = False

    def as_record(self):
        return {'type': 'MutexBacking', 'object_id': self.object_id,
                'created_by_thread': self.created_by_thread, 'holding_owner': self.holding_owner,
                'recursion': self.recursion, 'waiters': list(self.waiters), 'priority': self.priority,
                'guest_refs': self.guest_refs, 'destroyed': self.destroyed,
                'supported_state': 'unlocked only; wait/acquire/release unsupported'}


class MutexRef:
    def __init__(self, backing: MutexBacking, pc: int, count: int):
        self.type = 'Mutex'
        self.handle = 0
        self.backing: MutexBacking | None = backing
        self.create_pc = pc
        self.create_insn_count = count
        self.closed = False

    def close(self):
        backing = self.backing
        assert not self.closed and backing is not None and backing.guest_refs > 0
        assert backing.holding_owner is None and backing.recursion == 0 and not backing.waiters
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
