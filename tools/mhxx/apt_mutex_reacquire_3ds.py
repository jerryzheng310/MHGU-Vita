"""Read-only plan for the second, unlocked-contended APT service-mutex Acquire.

Source subset (Azahar, read-only comparison; host source policy, NOT hardware
evidence): ``mutex.cpp:47-63`` ``Mutex::Acquire`` computes
``ShouldWait = lock_count > 0 && thread != holding_thread``; the admitted shape
has ``lock_count == 0`` and no holding thread, so the ``ASSERT(!ShouldWait)``
branch runs:

1. ``priority = thread->current_priority`` (48 for the primary thread here),
2. ``thread->held_mutexes.insert(this)`` (strong held reference),
3. ``holding_thread = thread``,
4. ``thread->UpdatePriority()`` (``mutex.cpp:110-124``: best = nominal, then the
   min over held mutex priorities -> 48 stays 48),
5. ``kernel.PrepareReschedule()`` is **requested**,
6. ``lock_count++`` (0 -> 1).

``Acquire`` itself does not wake anything (``WakeupAllWaitingThreads`` lives in
``Release``), does not create a timer, does not write guest memory and does not
switch the current thread; ``thread.cpp:201-230`` ``PopNextReadyThread`` keeps a
Running current thread when no strictly better Ready thread exists.  This module
therefore **requests** the reschedule and then demonstrates that the actual
selection stays the current Running primary thread: it never claims that the
source skipped the call.

The admitted state is the exact live shape observed after the accepted
main->child transfer, child no-waiter release and child zero-ready WaitN block:

* the real ``APT_U:Lock`` service backing is unlocked: ``holding_owner is None``,
  ``recursion == 0``, ``waiters == ()``, ``priority == 63`` (the value the
  opt-in owner-held/no-waiter Release leaves), one live guest reference and not
  destroyed, and it is the actual ``APT:A`` backend ``lock`` object;
* the real primary/current/Running thread owns nothing: ``held_mutexes`` and
  ``pending_mutexes`` are empty and its effective == nominal priority is 48;
* there is no mutex waiter anywhere (no ``backing_waiters`` entry, no pending
  reference, no mutex wait state), and exactly two peers are blocked: one on the
  SM ``NotificationSemaphore`` with ``count == 0`` and one on the plural
  three-event WaitSynchronizationN group (three distinct real event namespace
  references of the supported typed kinds, retention 1 each, all members
  unsignaled, real member indices and real reverse relations; the observed
  composition is recorded, not assumed).  Neither peer is Ready, so no
  competitor exists;
* the ARM ``svc #0x24`` (bytes ``240000ef``) is live at PC, R0 is this handle,
  R2:R3 == 0xFFFFFFFF:0xFFFFFFFF, and the next instruction is the actual ARM
  ``bx lr`` (bytes ``1eff2fe1``).

Everything else fails closed: a non-zero recursion, another mutex priority or
owner, a different guest-reference count, a replaced backing object, another
timeout/mode, an unsupported wait kind, a Ready/equal-or-higher competitor,
several held mutexes, a general/App mutex, or a malformed scheduler/handle
graph.  The plan is pure: no model, CPU, TLS, handle or clock mutation happens
here, and no mutable JSON history is used to manufacture "it was released".
"""
from __future__ import annotations

from copy import deepcopy

from unicorn.unicorn import UcContext

import apt_init_3ds
import apt_lock_3ds
import event_3ds
import event_wait_retention
import kernel_3ds
import notification_3ds
import thread_wait_3ds
from kernel_3ds import ThreadState
from wait_n_block_3ds import GroupEventWaitState

KIND = 'apt_mutex_unlocked_contended_reacquire'
PROFILE = 'apt-unlocked-contended-reacquire'
#: The ONE explicit release profile that may additionally leave the stale mutex
#: priority at 48 (its primary/no-waiter/no-Ready release never rewrites
#: ``mutex.priority``).  Every other release profile keeps the 63-only guard.
PRIMARY_CYCLE_RELEASE_PROFILE = 'apt-transfer-owner-primary-cycle'
PRIMARY_CYCLE_PRIORITY = 48
ADMISSION_LEGACY = 'legacy63_released_idle'
ADMISSION_PRIMARY48 = 'primary48_stale_priority'
THREAD_PRIO_LOWEST = 63
PRIMARY_NOMINAL_PRIORITY = 48
TRAP_RAW = '240000ef'
CONTINUATION_RAW = '1eff2fe1'
GROUP_MEMBERS = 3
INFINITE_TIMEOUT = 0xFFFFFFFF
SOURCE = ('Azahar mutex.cpp:47-63 Mutex::Acquire lock_count==0 branch; mutex.cpp:110-124 '
          'Mutex::UpdatePriority; thread.cpp:201-230 PopNextReadyThread/pop_first_better')
SOURCE_ORDER = (
    'ShouldWait(lock_count == 0, holding_thread == nullptr) is false; the Acquire ASSERT passes',
    'priority = thread->current_priority (48); mutex.priority 63 -> 48',
    'thread->held_mutexes.insert(this): strong held reference added',
    'holding_thread = thread (the actual primary ThreadState, not a numeric tid)',
    'thread->UpdatePriority(): best = min(nominal 48, held priority 48) -> effective stays 48',
    ('kernel.PrepareReschedule() IS requested; the request is staged before lock_count++ '
     'and observes that no other thread is Ready, so the current Running primary stays '
     'selected'),
    'lock_count++ (recursion 0 -> 1)',
)
PROVENANCE = ('live strong state only: holding_owner None, recursion 0, priority 63, '
              'waiters empty, guest_refs counted from the real handle namespace. No mutable '
              'release/wait history JSON is consulted or replayed')
PROVENANCE_PRIMARY48 = ('live strong state only: holding_owner None, recursion 0, priority 48 '
                        '(the stale value the previous Acquire stored; the primary-cycle Release '
                        'does not rewrite it), waiters empty, guest_refs counted from the real '
                        'handle namespace. No mutable release/wait history JSON is consulted or '
                        'replayed')


ROOT_IDENTITY_KEYS = ('kernel', 'manager', 'primary', 'handles', 'handles_objects',
                      'service_registry', 'entry', 'transport', 'backend', 'service',
                      'notification_registry', 'process', 'process_record', 'semaphore',
                      'backend_lock',
                      'mutex_ref', 'mutex_ref_backing', 'mutex_backing', 'uc', 'runner')
ROOT_VALUE_KEYS = ('handles_counters', 'slots')
ROOT_PEER_KEYS = ('thread', 'wait', 'context', 'refs', 'backings', 'reverse')


def roots(kernel, uc=None, *, ref=None, backing=None, runner=None):
    """Live strong root/binding view; actual objects only, NEVER serialized.

    A plan must keep the SAME live objects end-to-end.  A same-valued clone
    (``copy.copy(kernel)``, a new equal ``handles.objects`` dict, a copied
    backend that still exposes the same ``lock``, a peer saved context
    re-created with the same bytes, or a graph container replaced by an equal
    dict) is a DIFFERENT boundary: it must be refused as ``stale_plan`` instead
    of being silently rebound under the old plan.
    """
    manager = kernel.thread_manager
    handles = kernel.handles
    entry = kernel.service_registry.get('APT:A')
    transport = getattr(entry, 'transport', None)
    backend_obj = getattr(transport, 'server_backend', None)
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    process = kernel.process_identity
    process_record = (registry.records.get(process.pid)
                      if registry is not None and process is not None else None)
    semaphore = getattr(process_record, 'semaphore', None) if process_record is not None else None
    peers, slots = {}, {}
    if manager is not None:
        for tid, thread in manager.threads.items():
            # ``ThreadManager.threads`` keys are the kernel's integer thread ids
            # (admission already requires ``type(tid) is int``); a non-integer key
            # is malformed and must NOT be normalized with int() into a valid-looking
            # peer/slot entry.
            if type(tid) is not int:
                raise ValueError('ThreadManager.threads key is not an integer tid')
            slots[tid] = (thread.slot_base, thread.slot_index, thread.slot_size)
            if manager.primary is not None and thread is manager.primary:
                continue
            wait = manager.waits.get(tid)
            peer = {'thread': thread, 'wait': wait, 'context': manager.contexts.get(tid),
                    'refs': (), 'backings': (), 'reverse': ()}
            if isinstance(wait, GroupEventWaitState):
                peer['refs'] = tuple(wait.refs)
                peer['backings'] = tuple(wait.backings)
                peer['reverse'] = tuple((item, manager.backing_waiters.get(item))
                                        for item in wait.backings)
            elif wait is not None:
                item = getattr(wait, 'backing', None)
                peer['backings'] = (item,)
                peer['reverse'] = ((item, manager.backing_waiters.get(item)),)
            peers[tid] = peer
    containers = None
    if manager is not None:
        containers = {'threads': manager.threads, 'status': manager.status,
                      'priorities': manager.priorities,
                      'nominal_priorities': manager.nominal_priorities,
                      'waits': manager.waits, 'contexts': manager.contexts,
                      'backing_waiters': manager.backing_waiters}
    return {
        'kernel': kernel, 'manager': manager,
        'primary': (manager.primary if manager is not None else None),
        'handles': handles,
        'handles_objects': (handles.objects if handles is not None else None),
        'handles_counters': (None if handles is None else
                             (handles.created, handles.closed, handles._next_handle)),
        'service_registry': kernel.service_registry,
        'entry': entry, 'transport': transport, 'backend': backend_obj,
        'backend_lock': getattr(backend_obj, 'lock', None),
        'service': service, 'notification_registry': registry,
        'process': process, 'process_record': process_record, 'semaphore': semaphore,
        'mutex_ref': ref,
        'mutex_ref_backing': (getattr(ref, 'backing', None) if ref is not None else None),
        'mutex_backing': backing,
        'containers': containers, 'peers': peers, 'slots': slots,
        'uc': uc, 'runner': runner,
    }


def bind_runtime(plan, uc, runner):
    """Attach the live UC/runner roots to a read-only plan; never serialized."""
    bindings = plan.get('bindings')
    if not isinstance(bindings, dict):
        raise TypeError('plan has no strong root bindings')
    bindings['uc'] = uc
    bindings['runner'] = runner
    return plan


def _tuple_of_identities(left, right, nested=False):
    if not isinstance(left, tuple) or not isinstance(right, tuple) or len(left) != len(right):
        return False
    if not nested:
        return all(item is other for item, other in zip(left, right, strict=True))
    return all(isinstance(a, tuple) and isinstance(b, tuple) and len(a) == len(b)
               and all(x is y for x, y in zip(a, b, strict=True))
               for a, b in zip(left, right, strict=True))


def root_mismatches(staged, live):
    """Identity/value mismatches between two ``roots()`` views; same-valued clones count."""
    if not isinstance(staged, dict) or not isinstance(live, dict):
        return ['missing_roots']
    failures = []
    for key in ROOT_VALUE_KEYS:
        if staged.get(key) != live.get(key):
            failures.append(key)
    for key in ROOT_IDENTITY_KEYS:
        if staged.get(key) is not live.get(key):
            failures.append(key)
    staged_containers, live_containers = staged.get('containers'), live.get('containers')
    if not isinstance(staged_containers, dict) or not isinstance(live_containers, dict):
        failures.append('containers')
    else:
        for name, container in staged_containers.items():
            if live_containers.get(name) is not container:
                failures.append('containers.' + name)
    staged_peers, live_peers = staged.get('peers'), live.get('peers')
    if not isinstance(staged_peers, dict) or not isinstance(live_peers, dict):
        failures.append('peers')
    elif set(staged_peers) != set(live_peers):
        failures.append('peers.set')
    else:
        for tid, peer in staged_peers.items():
            other = live_peers[tid]
            for name in ROOT_PEER_KEYS:
                left, right = peer.get(name), other.get(name)
                if name == 'reverse':
                    matched = _tuple_of_identities(left, right, nested=True)
                elif name in ('refs', 'backings'):
                    matched = _tuple_of_identities(left, right)
                else:
                    matched = left is right
                if not matched:
                    failures.append(f'peers.{tid}.{name}')
    return failures


def _no(reason, **extra):
    return {'ok': False, 'reason': reason, 'kind': KIND, 'result_ready': False,
            'detail': 'unlocked-contended APT mutex reacquire subset refused; no owner/CPU/wait/timer mutation',
            **extra}


def _semaphore_peer(kernel, manager, tid, thread):
    """Validate the real blocked SM NotificationSemaphore peer and record it."""
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    process = registry.records.get(kernel.process_identity.pid) if registry is not None else None
    semaphore = process.semaphore if process is not None else None
    wait = manager.waits.get(tid)
    if (process is None or process.notification_enabled is not True
            or not isinstance(semaphore, notification_3ds.NotificationSemaphore)
            or semaphore.service_owned is not True or semaphore.count != 0):
        return None, 'missing_or_live_notification_semaphore'
    if (not isinstance(wait, thread_wait_3ds.WaitState) or wait.thread is not thread
            or not isinstance(wait.context, UcContext)
            or manager.contexts.get(tid) is not wait.context
            or wait.backing is not semaphore
            or manager.backing_waiters.get(semaphore, {}).get(tid) is not wait
            or getattr(wait, 'result_ready', False) is not False or thread.held_mutexes
            or thread.pending_mutexes):
        return None, 'unsupported_semaphore_peer'
    return {'thread_id': tid, 'wait_kind': 'sm_notification_semaphore',
            'status': 'WaitSynchAny', 'priority': manager.priorities[tid],
            'nominal_priority': manager.nominal_priorities[tid],
            'semaphore_count': 0, 'semaphore_identity': id(semaphore),
            'semaphore_object_id': getattr(semaphore, 'object_id', None),
            'notification_enabled': True, 'context_identity': id(wait.context),
            'context_is_wait_context': True,
            'slot_base': thread.slot_base, 'slot_index': thread.slot_index,
            'slot_size': thread.slot_size, 'held_identities': [],
            'pending_identities': []}, None


def _group_peer(kernel, handles, manager, tid, thread):
    """Validate the real plural three-member group-wait peer and record it."""
    state = manager.waits.get(tid)
    registry = kernel.event_registry
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    application = backend.application if backend is not None else None
    if application is None:
        return None, 'missing_apt_application'
    if (not isinstance(state, GroupEventWaitState) or hasattr(state, 'backing')
            or state.thread is not thread or state.wait_kind != 'wait_n_multi_event'
            or state.published is not True or state.result_ready is not False
            or state.svc_complete is not False or state.timer_scheduled is not False
            or state.wake_implemented is not False
            or state.deferred_resume_pc != state.trap_pc + 4
            or not isinstance(state.context, UcContext)
            or manager.contexts.get(tid) is not state.context):
        return None, 'unsupported_group_wait_state'
    if (len(state.backings) != GROUP_MEMBERS or len(state.refs) != GROUP_MEMBERS
            or len(state.original_handles) != GROUP_MEMBERS
            or len({id(backing) for backing in state.backings}) != GROUP_MEMBERS
            or thread.held_mutexes or thread.pending_mutexes):
        return None, 'unsupported_group_member_set'
    service_backings, application_backings, members, reverse, retentions = [], [], [], {}, []
    for index, backing in enumerate(state.backings):
        ref, handle = state.refs[index], state.original_handles[index]
        if (handles.lookup(handle) is not ref or ref.closed is not False
                or ref.backing is not backing or type(handle) is not int or handle < 1):
            return None, 'unsupported_group_member_reference'
        if isinstance(backing, apt_init_3ds.ServiceEventBacking):
            if (not isinstance(ref, apt_init_3ds.ServiceEventRef)
                    or ref.owner_pid != kernel.process_identity.pid
                    or backing.service_owned is not True
                    or not any(backing is event for event in (application.notification_event,
                                                              application.parameter_event))):
                return None, 'unsupported_group_service_event'
            service_backings.append(backing)
        elif isinstance(backing, event_3ds.ApplicationEventBacking):
            if (not isinstance(ref, event_3ds.EventRef) or registry is None
                    or backing.registry is not registry
                    or registry.live.get(backing.object_id) is not backing
                    or backing.guest_refs < 1):
                return None, 'unsupported_group_application_event'
            application_backings.append(backing)
        else:
            return None, 'unsupported_group_backing_type'
        if backing.signaled is not False or backing.destroyed is not False:
            return None, 'group_member_signaled_or_destroyed'
        if (manager.backing_waiters.get(backing, {}).get(tid) is not state
                or state.member_index(backing) != index):
            return None, 'unsupported_group_reverse_relation'
        count = event_wait_retention.count(backing)
        if count != 1:
            return None, 'unsupported_group_retention'
        retentions.append(count)
        reverse[str(index)] = sorted(manager.backing_waiters.get(backing, {}))
        members.append({'member_index': index, 'handle': handle, 'ref_type': ref.type,
                        'backing_type': type(backing).__name__,
                        'backing_identity': id(backing),
                        'backing_object_id': getattr(backing, 'object_id', None),
                        'signaled': False, 'retained': count})
    return {'thread_id': tid, 'wait_kind': 'wait_n_multi_event',
            'composition': {'service_events': len(service_backings),
                            'application_events': len(application_backings)},
            'status': 'WaitSynchAny', 'priority': manager.priorities[tid],
            'nominal_priority': manager.nominal_priorities[tid],
            'member_count': GROUP_MEMBERS, 'members': members,
            'all_unsignaled': True, 'retentions': retentions, 'reverse_indices': reverse,
            'context_identity': id(state.context), 'context_is_wait_context': True,
            'trap_pc': state.trap_pc, 'deferred_resume_pc': state.deferred_resume_pc,
            'slot_base': thread.slot_base, 'slot_index': thread.slot_index,
            'slot_size': thread.slot_size, 'held_identities': [], 'pending_identities': []}, None


def prepare(kernel, handle, low, high, mode='arm', size=4, trap=None, *, release_profile='none'):
    """Validate the exact live reacquire subset; return a pure plan or fail closed.

    ``release_profile`` is the CONFIGURED release family, passed by the caller.  It
    only widens the pre-Acquire mutex-priority admission for the ONE explicit
    ``apt-transfer-owner-primary-cycle`` profile (whose primary/no-waiter release
    preserves the stale 48 instead of the contended-transfer 63).  The default is
    the legacy 63-only guard, so every other profile is unchanged.
    """
    try:
        if (kernel is None or type(handle) is not int or type(low) is not int
                or type(high) is not int or mode != 'arm' or size != 4
                or (low, high) != (INFINITE_TIMEOUT, INFINITE_TIMEOUT)
                or not isinstance(trap, dict)):
            return _no('unsupported_mutex_wait_mode_or_timeout')
        pc, raw_hex = trap.get('pc'), trap.get('raw_hex')
        next_raw = trap.get('next_raw_hex')
        architecture = trap.get('architecture')
        if (type(pc) is not int or pc < 0 or pc > 0xFFFFFFFB or pc & 3
                or raw_hex != TRAP_RAW or next_raw != CONTINUATION_RAW
                or not isinstance(architecture, dict)):
            return _no('invalid_reacquire_trap')
        gpr = architecture.get('gpr')
        if (not isinstance(gpr, dict) or gpr.get('pc') != pc or gpr.get('r0') != handle
                or gpr.get('r2') != INFINITE_TIMEOUT or gpr.get('r3') != INFINITE_TIMEOUT
                or type(gpr.get('cpsr')) is not int or gpr['cpsr'] & 0x20):
            return _no('invalid_live_trap')
        if kernel.mutex_waits != PROFILE:
            return _no('mutex_wait_profile_disabled')
        manager, thread, handles = kernel.thread_manager, kernel.thread_state, kernel.handles
        if (manager is None or handles is None or kernel.process_identity is None
                or not isinstance(thread, ThreadState) or not manager.owns(thread)
                or thread is not manager.primary or manager.current_id != thread.thread_id
                or manager.status.get(thread.thread_id) != 'Running' or kernel.thread_state is not thread):
            return _no('mutex_wait_not_owned_running_primary')
        if architecture.get('tpidruro') != thread.slot_base:
            return _no('invalid_live_tls')
        ref = handles.lookup(handle)
        entry = kernel.service_registry.get('APT:A')
        backend = entry.transport.server_backend if entry is not None else None
        if (not isinstance(ref, apt_lock_3ds.ServiceMutexRef) or ref.closed is not False
                or ref.handle != handle or ref.owner_pid != kernel.process_identity.pid
                or backend is None
                or not isinstance(backend, kernel_3ds.APTServerService)
                or backend.application is None or ref.backing is not backend.lock
                or not isinstance(ref.backing, apt_lock_3ds.ServiceMutexBacking)):
            return _no('not_current_service_mutex_ref')
        backing = ref.backing
        if (backing.name != 'APT_U:Lock' or backing.service_owned is not True
                or backing.destroyed is not False):
            return _no('invalid_mutex_identity')
        live_refs = [obj for obj in handles.objects.values()
                     if isinstance(obj, apt_lock_3ds.ServiceMutexRef) and not obj.closed
                     and obj.backing is backing]
        if (type(backing.guest_refs) is not int or backing.guest_refs < 1
                or len(live_refs) != backing.guest_refs or not any(obj is ref for obj in live_refs)):
            return _no('invalid_guest_reference_count')
        # The known unlocked shape the opt-in owner/no-waiter Release leaves behind.
        if (backing.holding_owner is not None or type(backing.recursion) is not int
                or backing.recursion != 0):
            return _no('mutex_not_unlocked')
        # Admission of the pre-Acquire mutex priority: 63 is the contended-transfer
        # value; ONLY the exact primary-cycle release profile may also leave 48
        # (its no-waiter Release never rewrites mutex.priority).  No global widening.
        primary_cycle_release = release_profile == PRIMARY_CYCLE_RELEASE_PROFILE
        if type(backing.priority) is not int:
            return _no('unsupported_mutex_priority')
        if primary_cycle_release and backing.priority in (THREAD_PRIO_LOWEST, PRIMARY_CYCLE_PRIORITY):
            admission = (ADMISSION_PRIMARY48 if backing.priority == PRIMARY_CYCLE_PRIORITY
                         else ADMISSION_LEGACY)
        elif backing.priority == THREAD_PRIO_LOWEST:
            admission = ADMISSION_LEGACY
        else:
            return _no('unsupported_mutex_priority')
        if (not isinstance(backing.waiters, tuple) or backing.waiters
                or manager.backing_waiters.get(backing) is not None
                or any(getattr(wait, 'backing', None) is backing for wait in manager.waits.values())):
            return _no('mutex_has_a_waiter')
        if (not isinstance(thread.held_mutexes, set) or thread.held_mutexes
                or not isinstance(thread.pending_mutexes, set) or thread.pending_mutexes):
            return _no('primary_holds_or_pends_a_mutex')
        ids = set(manager.threads)
        if (not ids or ids != set(manager.status) or ids != set(manager.priorities)
                or ids != set(manager.nominal_priorities) or manager.current_id not in ids
                or len(ids) != 3):
            return _no('inconsistent_scheduler_tables')
        for tid, other in manager.threads.items():
            if (type(tid) is not int or not isinstance(other, ThreadState) or other.thread_id != tid
                    or not manager.owns(other)
                    or type(manager.priorities[tid]) is not int or not 0 <= manager.priorities[tid] <= 63
                    or type(manager.nominal_priorities[tid]) is not int
                    or not 0 <= manager.nominal_priorities[tid] <= 63):
                return _no('invalid_thread_or_priority')
            if manager.status[tid] == 'Ready':
                return _no('unsupported_ready_competition')
        nominal = manager.nominal_priorities[thread.thread_id]
        effective = manager.priorities[thread.thread_id]
        if nominal != PRIMARY_NOMINAL_PRIORITY or effective != PRIMARY_NOMINAL_PRIORITY:
            return _no('unsupported_primary_priority')
        peers, kinds = {}, []
        for tid, other in manager.threads.items():
            if other is thread:
                continue
            if manager.status.get(tid) != 'WaitSynchAny' or other.held_mutexes or other.pending_mutexes:
                return _no('unsupported_competing_thread')
            wait_state = manager.waits.get(tid)
            if (wait_state is None
                    or not isinstance(wait_state, (thread_wait_3ds.WaitState,
                                                   GroupEventWaitState))):
                return _no('unknown_peer_wait_kind')
            semaphore_peer, semaphore_reason = _semaphore_peer(kernel, manager, tid, other)
            if semaphore_peer is not None:
                peers[str(tid)], kind = semaphore_peer, 'sm_notification_semaphore'
                kinds.append(kind)
                continue
            group_peer, group_reason = _group_peer(kernel, handles, manager, tid, other)
            if group_peer is not None:
                peers[str(tid)], kind = group_peer, 'wait_n_multi_event'
                kinds.append(kind)
                continue
            if isinstance(manager.waits.get(tid), GroupEventWaitState):
                return _no(group_reason)
            return _no(semaphore_reason)
        if sorted(kinds) != ['sm_notification_semaphore', 'wait_n_multi_event']:
            return _no('unsupported_peer_wait_kinds', peer_kinds=sorted(kinds))
        if set(manager.waits) != {other.thread_id for other in manager.threads.values()
                                  if other is not thread}:
            return _no('inconsistent_waits')
        for backing_key, waits in manager.backing_waiters.items():
            if not isinstance(waits, dict) or not waits:
                return _no('inconsistent_backing_waiters')
            for tid, wait in waits.items():
                if manager.waits.get(tid) is not wait:
                    return _no('inconsistent_backing_waiters')
                if isinstance(wait, GroupEventWaitState):
                    # The plural group wait has no single ``backing`` attribute: the
                    # reverse relation is the real member index of this backing.
                    if wait.member_index(backing_key) is None:
                        return _no('inconsistent_backing_waiters')
                elif getattr(wait, 'backing', None) is not backing_key:
                    return _no('inconsistent_backing_waiters')
        # SOURCE ORDER: Acquire FIRST assigns `priority = thread->current_priority`
        # (48) and only then inserts the held mutex, so Thread::UpdatePriority
        # observes the mutex at 48 -- NOT at the stale pre-Acquire 63.  The 63 is
        # kept as its own pre-Acquire field instead of feeding the metadata.
        acquired_priority = nominal  # == thread->current_priority == 48 (validated above)
        best = min(nominal, acquired_priority)  # actual UpdatePriority over the newly held mutex
        source_order: list[str] = list(SOURCE_ORDER)
        source_order[1] = (f'priority = thread->current_priority ({acquired_priority}); '
                           f'mutex.priority {backing.priority} -> {acquired_priority}')
        decision = {'requested': True,
                    'source': 'Mutex::Acquire -> UpdatePriority -> PrepareReschedule',
                    'staged_before': 'lock_count increment', 'nominal_priority': nominal,
                    'effective_before': effective,
                    'pre_mutex_priority': backing.priority,
                    'current_priority_at_acquire': acquired_priority,
                    'held_mutex_priorities': [acquired_priority],
                    'held_priority_source': ('mutex.priority after Acquire step 1 '
                                             '(priority = thread->current_priority), then '
                                             'held_mutexes.insert, then UpdatePriority'),
                    'effective_after': best, 'other_ready_thread_ids': [],
                    'other_thread_status': {str(tid): manager.status[tid] for tid in ids
                                            if tid != thread.thread_id},
                    'current_thread_id': thread.thread_id,
                    'selected_thread_id': thread.thread_id, 'context_switch': False,
                    'decision': ('PrepareReschedule was requested; no other thread is Ready, so the '
                                 'current Running primary thread remains selected')}
        record = {
            'kind': KIND, 'mutex': {
                'name': backing.name, 'object_key': 'service:APT_U:Lock',
                'identity': id(backing), 'backend_identity': id(backend),
                'owner_thread_id': None, 'owner_identity': None, 'recursion': 0,
                'priority': backing.priority, 'guest_refs': backing.guest_refs,
                'service_owned': True, 'destroyed': False, 'waiters': []},
            'owner_thread': {'thread_id': thread.thread_id, 'nominal_priority': nominal,
                             'effective_priority': effective, 'held_identities': [],
                             'pending_identities': [], 'slot_base': thread.slot_base,
                             'slot_index': thread.slot_index, 'slot_size': thread.slot_size},
            'handle': handle, 'trap': {
                'pc': pc, 'raw_hex': TRAP_RAW, 'mode': 'arm', 'size': 4,
                'r0_handle': handle, 'timeout_low_r2': low, 'timeout_high_r3': high,
                'r1_role': 'alignment padding, NOT timeout low',
                'next_pc': pc + 4, 'next_raw_hex': CONTINUATION_RAW, 'next_mode': 'arm'},
            'peers': peers, 'peer_wait_kinds': sorted(kinds),
            'expected_delta': {'mutex_priority': [backing.priority, best],
                               'update_priority_sees': [acquired_priority],
                               'owner': [None, thread.thread_id], 'recursion': [0, 1],
                               'held': [[], [id(backing)]],
                               'effective_priority': [effective, best]},
            'admission': {'mode': admission, 'release_profile': release_profile,
                          'pre_mutex_priority': backing.priority,
                          'admitted_pre_priorities': ([THREAD_PRIO_LOWEST, PRIMARY_CYCLE_PRIORITY]
                                                      if primary_cycle_release
                                                      else [THREAD_PRIO_LOWEST]),
                          'source': ('Release never writes mutex.priority, so the value the previous '
                                     'Acquire stored survives; only the exact primary-cycle release '
                                     'profile leaves the stale 48')},
            'source': SOURCE, 'source_order': source_order,
            'previous_release_provenance': (PROVENANCE_PRIMARY48
                                            if admission == ADMISSION_PRIMARY48 else PROVENANCE),
            'result_ready': False, 'svc_complete': False, 'timer_scheduled': False,
            'wake_implemented': False, 'guest_memory_written': False,
            'context_switch': False,
        }
        bindings = roots(kernel, ref=ref, backing=backing)
        known_model = {
            'kind': KIND, 'mutex_object_key': 'service:APT_U:Lock',
            'mutex_identity': id(backing), 'backend_identity': id(backend),
            'backend_lock_identity': id(getattr(backend, 'lock', None)),
            'owner_thread_id': None, 'owner_identity': None, 'recursion': 0,
            'priority': backing.priority, 'guest_refs': backing.guest_refs,
            'admission_mode': admission, 'release_profile': release_profile,
            'service_owned': True, 'destroyed': False, 'waiters': 0,
            'primary_thread_id': thread.thread_id, 'primary_nominal': nominal,
            'primary_effective': effective,
            'primary_held': [], 'primary_pending': [],
            'primary_held_container': id(thread.held_mutexes),
            'primary_pending_container': id(thread.pending_mutexes),
            'peers': {str(tid): {'thread_identity': id(manager.threads[tid]),
                                 'wait_identity': id(wait),
                                 'context_identity': id(manager.contexts.get(tid)),
                                 'kind': peers[str(tid)]['wait_kind']}
                      for tid, wait in manager.waits.items()},
            'slots': {str(tid): list(values) for tid, values in bindings['slots'].items()},
            'handle_counts': (handles.created, handles.closed, handles._next_handle),
            'container_identities': {name: id(container) for name, container in (
                ('threads', manager.threads), ('status', manager.status),
                ('priorities', manager.priorities),
                ('nominal_priorities', manager.nominal_priorities),
                ('waits', manager.waits), ('contexts', manager.contexts),
                ('backing_waiters', manager.backing_waiters))},
        }
        return {'ok': True, 'kind': KIND, 'manager': manager, 'thread': thread,
                'ref': ref, 'backing': backing, 'handle': handle, 'trap_pc': pc,
                'next_pc': pc + 4, 'trap_architecture': deepcopy(architecture),
                'nominal': nominal, 'effective_before': effective, 'effective_after': best,
                'mutex_priority_before': backing.priority,
                'mutex_priority_after': best, 'recursion_before': 0, 'recursion_after': 1,
                'guest_refs': backing.guest_refs, 'decision': decision,
                'peers': peers, 'record': record, 'source': SOURCE,
                'source_order': source_order, 'known_model': known_model,
                'admission': record['admission'],
                'bindings': bindings}
    except Exception as error:  # noqa: BLE001 - any malformed live graph/backend must fail closed
        return _no('malformed_state', error=str(error)[:200])
