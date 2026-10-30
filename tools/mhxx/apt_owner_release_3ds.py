"""Read-only plan for the APT service-mutex owner ReleaseMutex with NO waiters.

Source subset (Azahar, fixed commit): ``mutex.cpp:91-131`` ``Mutex::Release``
first decrements ``lock_count``; only when it becomes 0 does the old owner erase
the mutex from its ``held_mutexes``, run ``UpdatePriority()`` (with an empty
held/pending set the effective priority returns to the nominal value), set
``holding_thread = nullptr``, call ``WakeupAllWaitingThreads()`` (no candidate)
and request ``PrepareReschedule()``.  ``wait_object.cpp:51-105`` then performs
no ``Acquire``, no wakeup callback, no ``RemoveWaitingThread`` and no wake; and
``thread.cpp:201-230`` ``PopNextReadyThread`` only preempts a Running current
thread when the ready queue offers a **strictly better** (numerically lower)
priority, so the current owner keeps running.

This module only validates the real live object graph and returns a plan; the
model transform and the CPU return transaction live in
``apt_owner_release_boot``.  No wake, no thread/handle/context creation, no
guest memory write and no guest instruction are performed here.
"""
from copy import deepcopy

import apt_lock_3ds
import notification_3ds
from kernel_3ds import ThreadState
from thread_wait_3ds import WaitState
from unicorn.unicorn import UcContext

THREAD_PRIO_LOWEST = 63  # Azahar thread.h:30-36
KIND = 'mutex_owner_release_no_waiter'
SOURCE = ('mutex.cpp:91-131 Release/UpdatePriority/WakeupAllWaitingThreads/PrepareReschedule; '
          'wait_object.cpp:51-105 empty waiting list; thread.cpp:201-230 pop_first_better')


def _no(reason, **extra):
    return {'ok': False, 'reason': reason, 'kind': KIND, 'result_ready': False, **extra}


def prepare(kernel, handle, trap):
    """Validate the exact owner-with-no-waiters subset against live objects only."""
    try:
        if kernel is None or type(handle) is not int or not isinstance(trap, dict):
            return _no('unsupported_input')
        pc, raw_hex = trap.get('pc'), trap.get('raw_hex')
        mode, size, architecture = trap.get('mode'), trap.get('size'), trap.get('architecture')
        if (mode != 'arm' or type(size) is not int or size != 4 or raw_hex != '140000ef'
                or type(pc) is not int or not 0 <= pc <= 0xfffffffb or pc % 4
                or not isinstance(architecture, dict)):
            return _no('invalid_release_trap')
        gpr = architecture.get('gpr')
        if (not isinstance(gpr, dict) or gpr.get('pc') != pc or gpr.get('r0') != handle
                or type(gpr.get('cpsr')) is not int or gpr['cpsr'] & 0x20):
            return _no('invalid_live_trap')
        manager, owner, handles = kernel.thread_manager, kernel.thread_state, kernel.handles
        if (manager is None or handles is None or kernel.process_identity is None
                or not isinstance(owner, ThreadState) or not manager.owns(owner)
                or manager.current_id != owner.thread_id
                or manager.status.get(owner.thread_id) != 'Running'):
            return _no('invalid_current_owner')
        if architecture.get('tpidruro') != owner.slot_base:
            return _no('invalid_live_tls')
        ref = handles.lookup(handle)
        entry = kernel.service_registry.get('APT:A')
        backend = entry.transport.server_backend if entry is not None else None
        if (not isinstance(ref, apt_lock_3ds.ServiceMutexRef) or ref.closed or ref.handle != handle
                or ref.owner_pid != kernel.process_identity.pid or backend is None
                or ref.backing is not backend.lock
                or not isinstance(ref.backing, apt_lock_3ds.ServiceMutexBacking)):
            return _no('invalid_mutex_identity')
        backing = ref.backing
        if backing.name != 'APT_U:Lock' or backing.service_owned is not True or backing.destroyed is not False:
            return _no('invalid_mutex_identity')
        # guest_refs must be the exact number of live guest refs to this same backing.
        live_refs = [obj for obj in handles.objects.values()
                     if isinstance(obj, apt_lock_3ds.ServiceMutexRef) and not obj.closed
                     and obj.backing is backing]
        if (type(backing.guest_refs) is not int or backing.guest_refs < 1
                or len(live_refs) != backing.guest_refs or not any(obj is ref for obj in live_refs)):
            return _no('invalid_guest_reference_count')
        if (backing.holding_owner is not owner or type(backing.recursion) is not int
                or backing.recursion != 1 or backing not in owner.held_mutexes
                or len(owner.held_mutexes) != 1 or owner.pending_mutexes):
            return _no('invalid_ownership')
        if not isinstance(backing.waiters, tuple) or backing.waiters:
            return _no('has_waiters')
        if backing in manager.backing_waiters:
            return _no('has_waiters')
        if any(getattr(wait, 'backing', None) is backing for wait in manager.waits.values()):
            return _no('has_waiters')
        if any(backing in thread.pending_mutexes for thread in manager.threads.values()):
            return _no('has_waiters')
        if type(backing.priority) is not int or backing.priority != THREAD_PRIO_LOWEST:
            return _no('unsupported_mutex_priority')
        ids = set(manager.threads)
        if (not ids or ids != set(manager.status) or ids != set(manager.priorities)
                or ids != set(manager.nominal_priorities) or manager.current_id not in ids):
            return _no('inconsistent_scheduler_tables')
        owner_id = owner.thread_id
        nominal = manager.nominal_priorities.get(owner_id)
        effective = manager.priorities.get(owner_id)
        # Thread::UpdatePriority over the still-held (priority 63) mutex keeps effective == nominal.
        if (type(nominal) is not int or not 0 <= nominal <= 63 or type(effective) is not int
                or effective != nominal or effective != min(nominal, backing.priority)):
            return _no('unsupported_priority_state')
        ready, blocked = [], []
        service = kernel.srv_service()
        registry = service.notification_registry if service is not None else None
        process = registry.records.get(kernel.process_identity.pid) if registry is not None else None
        for tid, thread in manager.threads.items():
            if (type(tid) is not int or not isinstance(thread, ThreadState) or thread.thread_id != tid
                    or not manager.owns(thread)
                    or type(manager.priorities[tid]) is not int or not 0 <= manager.priorities[tid] <= 63
                    or type(manager.nominal_priorities[tid]) is not int
                    or not 0 <= manager.nominal_priorities[tid] <= 63):
                return _no('invalid_thread_or_priority')
            if thread is not owner and (thread.held_mutexes or thread.pending_mutexes):
                return _no('unsupported_competing_thread')
            if thread is owner:
                continue
            wait = manager.waits.get(tid)
            if manager.status[tid] == 'Ready':
                if wait is not None:
                    return _no('inconsistent_waits')
                ready.append(thread)
            elif manager.status[tid] == 'WaitSynchAny':
                if (not isinstance(wait, WaitState) or wait.thread is not thread
                        or not isinstance(wait.context, UcContext)
                        or manager.contexts.get(tid) is not wait.context
                        or process is None or not process.notification_enabled
                        or wait.backing is not process.semaphore
                        or not isinstance(wait.backing, notification_3ds.NotificationSemaphore)
                        or not wait.backing.service_owned or wait.backing.count != 0
                        or manager.backing_waiters.get(wait.backing, {}).get(tid) is not wait):
                    return _no('unsupported_competing_thread')
                blocked.append(thread)
            else:
                return _no('unsupported_competing_thread')
        # main must be the ONLY Ready peer and its priority must be numerically greater
        # (i.e. strictly less urgent) so pop_first_better cannot preempt the Running owner.
        if len(ready) != 1 or ready[0] is not manager.primary:
            return _no('unsupported_ready_competition')
        main = manager.primary
        if manager.priorities[main.thread_id] <= effective:
            return _no('unsupported_ready_competition')
        if set(manager.waits) != {thread.thread_id for thread in blocked}:
            return _no('inconsistent_waits')
        for backing_key, waits in manager.backing_waiters.items():
            if (not isinstance(waits, dict) or not waits
                    or any(manager.waits.get(tid) is not wait or wait.backing is not backing_key
                           for tid, wait in waits.items())):
                return _no('inconsistent_backing_waiters')
        return {'ok': True, 'kind': KIND, 'result_ready': False, 'manager': manager,
                'owner': owner, 'ref': ref, 'backing': backing, 'handle': handle,
                'trap_pc': pc, 'trap_raw_hex': raw_hex, 'trap_mode': mode, 'trap_size': size,
                'trap_architecture': deepcopy(architecture),
                'owner_thread_id': owner_id, 'owner_nominal': nominal,
                'owner_effective_before': effective, 'owner_effective_after': nominal,
                'mutex_priority_before': backing.priority,
                'mutex_priority_after': backing.priority,
                'recursion_before': backing.recursion, 'recursion_after': 0,
                'guest_refs_before': backing.guest_refs,
                'ready_peer': main, 'ready_peer_priority': manager.priorities[main.thread_id],
                'blocked_peer_ids': tuple(sorted(thread.thread_id for thread in blocked)),
                'next_pc': pc + 4, 'selected_ready': owner, 'context_switch': False,
                'source': SOURCE, 'source_order': (
                    'decrement lock_count to 0 (recursion 1 -> 0)',
                    'erase the held mutex shared reference',
                    'UpdatePriority effect: effective priority stays nominal while mutex priority stays 63',
                    'clear the holding thread',
                    'WakeupAllWaitingThreads with zero candidates: no Acquire/callback/RemoveWaitingThread/wake',
                    'PrepareReschedule selects the still-Running current owner: no context switch')}
    except Exception:  # noqa: BLE001 - any malformed model/backend must fail closed
        return _no('malformed_state')
