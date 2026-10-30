"""One incomplete -1 wait on this process' service-owned notification semaphore.

No wake, Acquire, timer, timeout Result, WaitN, or notification delivery.
Source svc.cpp:802-831; thread.cpp:158-197,310-313; semaphore.cpp:42-50.
"""
from __future__ import annotations

from typing import TYPE_CHECKING

import notification_3ds

if TYPE_CHECKING:
    from kernel_3ds import ThreadState

POLICIES = ('none', 'notification-infinite')


class WaitState:
    def __init__(self, thread: ThreadState, backing: notification_3ds.NotificationSemaphore,
                 handle: int, trap_pc: int, instruction_size: int, context, context_record: dict,
                 tls_bytes_sha256_at_block: str):
        self.thread = thread  # strong waiter reference, not just a copied tid
        self.backing = backing  # survives guest handle close; not another App ref/object
        self.original_handle = handle
        self.trap_pc = trap_pc
        self.deferred_resume_pc = trap_pc + instruction_size
        self.context = context
        self.context_record = context_record
        self.tls_bytes_sha256_at_block = tls_bytes_sha256_at_block

    def as_record(self):
        return {'waiting_thread_id': self.thread.thread_id, 'original_handle': self.original_handle,
                'timeout_s64': -1, 'trap_pc': self.trap_pc, 'deferred_resume_pc': self.deferred_resume_pc,
                'result_ready': False, 'result': None, 'svc_complete': False,
                'timer_scheduled': False, 'wake_implemented': False,
                'backing': self.backing.as_record(), 'holds_backing_strong_reference': True,
                'tls_bytes_sha256_at_block': self.tls_bytes_sha256_at_block,
                'holds_waiter_thread_strong_reference': True, 'blocked_context': self.context_record,
                'pc_policy': 'host compatibility: original trap PC/registers retained; only future wake may set R0/PC'}


def validate(kernel, handle, timeout_low, timeout_high):
    def refuse(reason):
        return {'ok': False, 'reason': reason,
                'detail': 'no wait/result/context/queue mutation; only own notification count0 infinite wait supported'}
    manager, thread = kernel.thread_manager, kernel.thread_state
    if kernel.thread_waits != 'notification-infinite' or manager is None or thread is None:
        return refuse('notification_wait_profile_disabled')
    if type(timeout_low) is not int or type(timeout_high) is not int or (timeout_low, timeout_high) != (0xFFFFFFFF, 0xFFFFFFFF):
        return refuse('unsupported_notification_wait_timeout')
    if thread.thread_id in manager.waits:
        return refuse('duplicate_notification_wait')
    if (thread is manager.primary or not manager.owns(thread) or manager.current_id != thread.thread_id
            or manager.status.get(thread.thread_id) != 'Running'):
        return refuse('notification_wait_requires_running_secondary')
    if kernel.handles is None or type(handle) is not int:
        return refuse('missing_notification_wait_handle')
    ref = kernel.handles.lookup(handle)
    if not isinstance(ref, notification_3ds.SemaphoreRef) or ref.backing is None:
        return refuse('wrong_or_closed_notification_wait_handle')
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    identity = kernel.process_identity
    process = registry.records.get(identity.pid) if registry is not None and identity is not None else None
    if process is None or process.semaphore is not ref.backing or not process.notification_enabled:
        return refuse('foreign_or_unregistered_notification_wait_backing')
    backing = ref.backing
    if not backing.service_owned or backing.count != 0 or backing.maximum_count != 16:
        return refuse('notification_wait_requires_unsignalled_zero')
    if manager.backing_waiters.get(backing):
        return refuse('duplicate_notification_backing_waiter')
    ready = [tid for tid, status in manager.status.items() if status == 'Ready']
    primary_id = manager.primary.thread_id
    if (ready != [primary_id] or not manager.owns(manager.primary)
            or manager.contexts.get(primary_id) is None
            or manager.contexts.get(primary_id) is not manager.creation_context_archives.get(primary_id)):
        return refuse('notification_wait_requires_real_ready_primary')
    return {'ok': True, 'thread': thread, 'backing': backing, 'handle': handle,
            'ready_thread_id': primary_id}
