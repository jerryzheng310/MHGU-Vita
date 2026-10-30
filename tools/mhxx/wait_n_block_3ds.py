"""Read-only preparation of the real zero-ready three-event WaitSynchronizationN block.

This is not an SVC implementation: nothing here blocks, wakes, schedules, consumes
an event or the APT pending record, produces a Result, writes the guest out index
or changes the guest schedule.  A future atomic commit must revalidate the plan and
the sealed Ready-context binding immediately before touching the model/CPU; a real
event signal must be accompanied by a real wake or fail closed before any effect.

Source boundary (Azahar ``svc.cpp`` WaitSynchronizationN, read-only reference):
with ``wait_all == 0`` and no acquirable object the thread becomes WaitSynchAny,
each object receives ``AddWaitingThread``, ``thread->wait_objects`` keeps the strong
references and ``WakeAfterDelay(-1)`` schedules no timer
(``thread.cpp:310-313`` rejects negative delays).  The source function then returns
ResultTimeout with ``*out = -1``.  On this host the out index lives in the ARM
wrapper's own stack slot (``push {r0,r4}`` before ``svc #0x25``); it is NOT an SVC
input and is never written here.  The source Result/-1 is a source fact only: this
host does not write it, and it claims neither an Azahar blocked-architecture
equivalence nor a hardware observation.
"""
from __future__ import annotations

import hashlib
import json
import struct
from dataclasses import dataclass
from typing import Any

from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcContext, UcError

import apt_init_3ds
import event_3ds
import event_wait_retention
import kernel_3ds
import notification_3ds
import ready_context_binding
import thread_boot
import thread_wait_3ds
import wait_n_diagnostic

COUNT = 3
INFINITE_TIMEOUT = -1
TRAP_RAW = bytes.fromhex('250000ef')
SOURCE_POLICY = ('host incomplete-SVC policy: the original trap PC/registers are retained; no out '
                 'index, R0 Result or guest word is written.  The source ResultTimeout and *out=-1 '
                 'are source facts only, not an Azahar blocked-architecture equivalence and not a '
                 'hardware observation')
WAKE_POLICY = ('no real event signal/wake path exists in this round; a future event signal must be '
               'accompanied by a real wake, otherwise it must fail closed before any effect')


@dataclass(frozen=True)
class WaitNBlockPlan:
    address: int
    handles: tuple[int, int, int]
    refs: tuple
    backings: tuple
    thread: Any
    binding: Any
    context: Any
    manager: Any
    trap_pc: int
    deferred_resume_pc: int
    trap_architecture: dict
    record: dict


def _event_members(kernel, handles):
    """Typed ownership of the three event references, identical to the one-ready subset."""
    slot = kernel.service_registry['APT:A'].transport.server_backend.application
    refs, backings = [], []
    for handle in handles:
        ref = kernel.handles.lookup(handle)
        if ref is None or ref.handle != handle:
            return None, 'invalid_handle'
        backing = getattr(ref, 'backing', None)
        if isinstance(ref, apt_init_3ds.ServiceEventRef) and ref.type == 'ServiceEventRef':
            if (ref.owner_pid != kernel.process_identity.pid
                    or not isinstance(backing, apt_init_3ds.ServiceEventBacking)
                    or not (backing is slot.notification_event or backing is slot.parameter_event)
                    or backing.service_owned is not True):
                return None, 'foreign_service_event'
        elif isinstance(ref, event_3ds.EventRef) and ref.type == 'ApplicationEventRef':
            registry = kernel.event_registry
            if (not isinstance(backing, event_3ds.ApplicationEventBacking)
                    or backing.registry is not registry
                    or registry.live.get(backing.object_id) is not backing
                    or backing.reset_type != 'OneShot'):
                return None, 'foreign_application_event'
        else:
            return None, 'unsupported_handle_type'
        if (ref.closed is not False or backing.destroyed is not False
                or type(backing.guest_refs) is not int or backing.guest_refs <= 0
                or type(backing.signaled) is not bool):
            return None, 'invalid_event_state'
        if any(backing is prior for prior in backings):
            return None, 'duplicate_event'
        refs.append(ref)
        backings.append(backing)
    return (tuple(refs), tuple(backings)), None


def prepare(runner, uc):
    """Return a provisional zero-ready block plan, or fail closed without any mutation."""
    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'result_ready': False, 'svc_complete': False,
                'timer_scheduled': False, 'wake_implemented': False, **extra}

    kernel = getattr(runner, 'kernel', None)
    if (not isinstance(kernel, kernel_3ds.Kernel3DS) or not isinstance(uc, Uc)
            or kernel.handles is None or kernel.process_identity is None
            or kernel.event_registry is None or kernel.thread_manager is None):
        return no('missing_kernel_ownership')
    manager, current = kernel.thread_manager, kernel.thread_state
    if (not isinstance(current, kernel_3ds.ThreadState) or not manager.owns(current)
            or current is manager.primary or manager.current_id != current.thread_id
            or manager.status.get(current.thread_id) != 'Running'):
        return no('zero_ready_requires_running_current_child')
    if current.held_mutexes or current.pending_mutexes or current.thread_id in manager.waits:
        return no('current_thread_holds_or_waits_on_a_mutex')
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    if (not isinstance(backend, kernel_3ds.APTServerService)
            or not isinstance(backend.application, apt_init_3ds.ApplicationFirst)):
        return no('missing_apt_application')
    try:
        low, address, count, wait_all, high = (uc.reg_read(reg) for reg in (
            arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2,
            arm.UC_ARM_REG_R3, arm.UC_ARM_REG_R4))
        pc = uc.reg_read(arm.UC_ARM_REG_PC)
        cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
    except UcError:
        return no('register_read_failed')
    if count != COUNT or wait_all != 0 or low != 0xFFFFFFFF or high != 0xFFFFFFFF:
        return no('unsupported_wait_arguments')
    if cpsr & 0x20 or pc > 0xFFFFFFFB or pc & 3:
        return no('unsupported_mode_or_trap_alignment')
    try:
        raw = bytes(uc.mem_read(pc, 4))
    except UcError:
        return no('trap_unreadable')
    if raw != TRAP_RAW:
        return no('not_a_wait_synchronization_n_trap')
    data = wait_n_diagnostic.guarded_read(runner, uc, address, 4 * COUNT)
    if not data['ok']:
        return no(data['reason'])
    handles = struct.unpack('<III', bytes.fromhex(data['raw_hex']))
    members, reason = _event_members(kernel, handles)
    if members is None:
        return no(reason)
    refs, backings = members
    signaled = tuple(backing.signaled for backing in backings)
    ready_count = sum(signaled)
    if ready_count == 1:
        return no('one_ready_event_not_this_zero_ready_subset', ready_count=1,
                  detail='the existing single-ready WaitN path owns this shape')
    if ready_count > 1:
        return no('unsupported_ready_count', ready_count=ready_count)
    main = manager.primary
    ready = [tid for tid, status in manager.status.items() if status == 'Ready']
    if (ready != [main.thread_id] or not manager.owns(main)
            or manager.status.get(main.thread_id) != 'Ready'):
        return no('unsupported_ready_set', ready_thread_ids=sorted(ready))
    bound = ready_context_binding.lookup(kernel, uc, manager, main)
    if not bound.get('ok'):
        return no(bound.get('reason'), ready_context='sealed binding refused')
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    process = registry.records.get(kernel.process_identity.pid) if registry is not None else None
    semaphore = process.semaphore if process is not None else None
    if (process is None or not process.notification_enabled
            or not isinstance(semaphore, notification_3ds.NotificationSemaphore)):
        return no('missing_notification_process')
    ids = set(manager.threads)
    if ids != set(manager.status) or ids != set(manager.priorities) or ids != set(manager.nominal_priorities):
        return no('inconsistent_scheduler_tables')
    for tid, thread in manager.threads.items():
        if (type(tid) is not int or not isinstance(thread, kernel_3ds.ThreadState)
                or thread.thread_id != tid or not manager.owns(thread)
                or type(manager.priorities[tid]) is not int or not 0 <= manager.priorities[tid] <= 63
                or type(manager.nominal_priorities[tid]) is not int
                or not 0 <= manager.nominal_priorities[tid] <= 63):
            return no('invalid_thread_or_priority')
        if thread is current or thread is main:
            continue
        wait = manager.waits.get(tid)
        if (manager.status[tid] != 'WaitSynchAny' or not isinstance(wait, thread_wait_3ds.WaitState)
                or wait.thread is not thread or not isinstance(wait.context, UcContext)
                or manager.contexts.get(tid) is not wait.context
                or manager.backing_waiters.get(wait.backing, {}).get(tid) is not wait
                or wait.backing is not semaphore or semaphore.service_owned is not True
                or semaphore.count != 0 or thread.held_mutexes or thread.pending_mutexes):
            return no('unsupported_blocked_peer')
    if set(manager.waits) != ids - {current.thread_id, main.thread_id}:
        return no('inconsistent_waits')
    for backing, waits in manager.backing_waiters.items():
        if not waits or any(manager.waits.get(tid) is not wait or wait.backing is not backing
                            for tid, wait in waits.items()):
            return no('inconsistent_backing_waiters')
    try:
        context = uc.context_save()
    except Exception:  # noqa: BLE001 - an unsaveable live frame cannot be blocked
        return no('blocked_context_unavailable')
    if not isinstance(context, UcContext):
        return no('blocked_context_unavailable')
    trap = {'pc': pc, 'raw_hex': raw.hex(), 'mode': 'arm', 'size': 4}
    trap_architecture = thread_boot.snapshot(uc)
    trap_architecture['spsr'] = uc.reg_read(arm.UC_ARM_REG_SPSR)
    blocked = hashlib.sha256(bytes(context)).hexdigest()
    record = {
        'address': address, 'handles': list(handles), 'count': COUNT, 'wait_all': 0,
        'timeout_s64': INFINITE_TIMEOUT, 'ready_count': 0, 'signaled': list(signaled),
        'trap': trap, 'trap_kind': 'host-observed ARM SVC 0x25 boundary; not an implementation',
        'trap_architecture': trap_architecture,
        'trap_architecture_sha256': hashlib.sha256(
            json.dumps(trap_architecture, sort_keys=True).encode()).hexdigest(),
        'out_pointer': 'the ARM wrapper stack slot is not an SVC input and is never written here',
        'blocked_thread_id': current.thread_id, 'deferred_resume_pc': pc + 4,
        'blocked_context_sha256': blocked, 'blocked_context_bytes': len(bytes(context)),
        'ready_context': bound['binding'].as_record(), 'binding_epoch': bound['binding'].epoch,
        'members': [{'member_index': index, 'handle': handles[index], 'ref_type': refs[index].type,
                     'backing': backings[index].as_record()} for index in range(COUNT)],
        'membership_rule': ('one multi-object wait state holds all three distinct backings with '
                            'their real member indices; no single first-event backing'),
        'source_policy': SOURCE_POLICY, 'wake_policy': WAKE_POLICY,
        'result_ready': False, 'svc_complete': False, 'timer_scheduled': False,
        'wake_implemented': False,
        'no_guest_write': True, 'no_event_consumed': True, 'no_pending_consumed': True,
        'no_clock_or_handle_change': True, 'published_to_manager_waits': False,
    }
    plan = WaitNBlockPlan(address, handles, refs, backings, current, bound['binding'], context,
                          manager, pc, pc + 4, trap_architecture, record)
    return {'ok': True, 'plan': plan, 'record': record}


class GroupEventWaitState:
    """One wait state that lives on three distinct event backings (plural by construction)."""

    def __init__(self, thread, refs, backings, handles, context, trap_pc):
        refs, backings, handles = tuple(refs), tuple(backings), tuple(handles)
        if not isinstance(thread, kernel_3ds.ThreadState):
            raise TypeError('invalid group wait thread')
        if not len(refs) == len(backings) == len(handles) == COUNT:
            raise ValueError('a group wait needs exactly three members')
        if any(not isinstance(backing, (apt_init_3ds.ServiceEventBacking,
                                        event_3ds.ApplicationEventBacking)) for backing in backings):
            raise ValueError('unsupported group backing type')
        if any(backings[left] is backings[right] for left in range(COUNT) for right in range(left + 1, COUNT)):
            raise ValueError('duplicate group backing')
        if any(ref.backing is not backing for ref, backing in zip(refs, backings, strict=True)):
            raise ValueError('group ref does not hold its own backing')
        if any(type(handle) is not int or not 0 < handle <= 0xFFFFFFFF for handle in handles):
            raise ValueError('invalid group original handle')
        if not isinstance(context, UcContext):
            raise TypeError('invalid group blocked context')
        if type(trap_pc) is not int or not 0 <= trap_pc <= 0xFFFFFFFB or trap_pc & 3:
            raise ValueError('invalid group trap pc')
        self.thread = thread
        self.refs = refs
        self.backings = backings
        self.original_handles = handles
        self.context = context
        self.trap_pc = trap_pc
        self.deferred_resume_pc = trap_pc + 4
        self.source_policy = SOURCE_POLICY
        self.result_ready = False
        self.svc_complete = False
        self.timer_scheduled = False
        self.wake_implemented = False
        self.published = False
        self.wait_kind = 'wait_n_multi_event'

    def member_index(self, backing):
        """The real WaitSynchronizationN member index of this backing, else None."""
        for index, candidate in enumerate(self.backings):
            if candidate is backing:
                return index
        return None

    def retained_counts(self):
        return tuple(event_wait_retention.count(backing) for backing in self.backings)

    def members(self):
        """The same wait state for each backing, with its real WaitSynchronizationN index."""
        return tuple({'member_index': index, 'backing': self.backings[index],
                      'ref': self.refs[index], 'original_handle': self.original_handles[index],
                      'wait_state': self} for index in range(COUNT))

    def as_record(self):
        return {
            'wait_kind': 'wait_n_multi_event', 'plural': True, 'member_count': COUNT,
            'single_backing': False,
            'member_index_rule': ('the same wait state is registered for each member backing; the '
                                  'index is the real WaitSynchronizationN order'),
            'members': [{'member_index': index, 'handle': self.original_handles[index],
                         'backing': self.backings[index].as_record(),
                         'shares_this_wait_state': True} for index in range(COUNT)],
            'waiting_thread_id': self.thread.thread_id,
            'thread_id_kind': 'host kernel ThreadState id, not a guest handle',
            'trap_pc': self.trap_pc, 'deferred_resume_pc': self.deferred_resume_pc,
            'timeout_s64': INFINITE_TIMEOUT, 'result_ready': False, 'svc_complete': False,
            'timer_scheduled': False, 'wake_implemented': False,
            'source_policy': self.source_policy, 'wake_policy': WAKE_POLICY,
            'tls_policy': ('only the waiting thread slot identity is used; no unknown TLS bytes '
                           'are trusted or synthesized'),
            'slot_base': self.thread.slot_base,
            'blocked_context_sha256': hashlib.sha256(bytes(self.context)).hexdigest(),
            'blocked_context_bytes': len(bytes(self.context)),
            'published_to_manager_waits': bool(self.published),
            'retained_backing_counts': list(self.retained_counts()),
        }


def wait_relation_record(wait):
    """Group-aware primitive view of one wait state for reports/stable snapshots."""
    if getattr(wait, 'wait_kind', None) == 'wait_n_multi_event':
        return {'wait_kind': 'wait_n_multi_event', 'single_backing': False,
                'member_count': len(wait.backings),
                'members': [{'member_index': index, 'backing': backing.as_record()}
                            for index, backing in enumerate(wait.backings)],
                'waiting_thread_id': wait.thread.thread_id}
    backing = getattr(wait, 'backing', None)
    return {'wait_kind': 'single_backing', 'single_backing': True,
            'member_count': 1, 'backing': backing.as_record() if backing is not None else None,
            'waiting_thread_id': getattr(getattr(wait, 'thread', None), 'thread_id', None)}
