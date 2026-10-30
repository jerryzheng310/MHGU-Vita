"""Read-only plan for the PRIMARY-thread APT mutex ReleaseMutex with NO waiters.

This is the explicit ``--mutex-release apt-transfer-owner-primary-cycle`` release
admission.  It never replaces or widens the two accepted release profiles:

* ``apt-transfer-and-owner-release`` keeps its exact transfer plan and its exact
  owner/no-waiter plan (owner == the non-primary child, mutex ``priority == 63``,
  exactly one Ready peer == ``ThreadManager.primary`` with a numerically
  ``> effective`` priority, one blocked SM peer);
* the new profile is a strict SUPERSET of it: transfer first, then the accepted
  owner/no-waiter shape, and only then this primary/no-Ready admission.

Source subset (Azahar, read-only comparison; host source policy, NOT hardware
evidence): ``mutex.cpp:91-131`` ``Mutex::Release`` decrements ``lock_count``,
erases the held reference, runs ``UpdatePriority()``, clears ``holding_thread``,
calls ``WakeupAllWaitingThreads()`` (zero iterations here) and requests
``PrepareReschedule()``.  ``Release`` never writes ``mutex->priority``, so the
value the previous ``Acquire`` stored (``Mutex::Acquire`` step 1:
``priority = thread->current_priority``) stays: for the reported main thread that
is **48**, not the ``63`` ``ThreadPrioLowest`` that only a contended
``RemoveWaitingThread``/transfer leaves behind.  ``thread.cpp:201-230``
``PopNextReadyThread`` keeps the Running current thread when nothing Ready is
strictly better, and here NOTHING is Ready: every peer is blocked.

The admitted live shape is therefore the real state observed after the accepted
main->child transfer, the child's no-waiter release, the child's zero-ready
three-event WaitN block and the accepted 63 -> 48 reacquire by main:

* the actual ``APT:A`` backend ``lock`` object is the ``APT_U:Lock`` service
  backing, ``service_owned``, not destroyed, its live guest references are
  counted from the real handle namespace, ``holding_owner`` IS the live primary
  ``ThreadState``, ``recursion == 1``, it is the sole held mutex of that thread,
  ``waiters == ()``, no mutex waiter/pending reference, ``priority == 48``;
* the current Running thread is that same primary object, effective == nominal
  == 48 == min(nominal, 48);
* every other thread is ``WaitSynchAny`` on a validated typed wait (the real SM
  ``NotificationSemaphore`` with count 0, or the real plural three-member
  ``WaitSynchronizationN`` group with its three member refs/backings, real
  member indices, reverse relations and retention 1), and NONE is Ready.

Everything else fails closed (Ready/equal-or-higher competitor, a different
mutex priority/owner, recursion != 1, several held mutexes, another guest-ref
count, a replaced backing/slot/TLS, a foreign wait kind, malformed tables).  The
plan is pure: no model, CPU, TLS, handle or clock mutation happens here.
"""
from __future__ import annotations

from copy import deepcopy

from unicorn.unicorn import UcContext

import apt_lock_3ds
import apt_mutex_reacquire_3ds as peer_model
import kernel_3ds
from kernel_3ds import ThreadState

KIND = 'mutex_owner_primary_no_waiter_cycle'
PROFILE = 'apt-transfer-owner-primary-cycle'
PRIMARY_CYCLE_PRIORITY = 48
PRIMARY_CYCLE_THREADS = 3
THREAD_PRIO_LOWEST = 63  # Azahar thread.h:30-36
TRAP_RAW = '140000ef'
SOURCE = ('mutex.cpp:91-131 Release (lock_count--, held erase, UpdatePriority, holding_thread=nullptr, '
          'empty WakeupAllWaitingThreads, PrepareReschedule) + mutex.cpp:56-66 Acquire priority store '
          '(the stale mutex priority is not rewritten by Release) + thread.cpp:201-230 pop_first_better')
SOURCE_ORDER = (
    'decrement lock_count to 0 (recursion 1 -> 0)',
    'erase the held mutex shared reference from the actual primary ThreadState',
    ('UpdatePriority effect: the effective priority stays the nominal 48 (the mutex priority is 48, '
     'so min(48, 48) is 48)'),
    'clear the holding thread (holding_owner = nullptr)',
    ('WakeupAllWaitingThreads with an empty waiting list: zero iterations, no Acquire, no callback, '
     'no RemoveWaitingThread, no wake'),
    ('mutex.priority is NOT written by Release: it keeps the 48 the last Acquire stored'),
    'PrepareReschedule IS requested; no thread is Ready, so the Running current primary is selected',
)


#: Extra private root keys this module binds on top of the accepted
#: ``apt_mutex_reacquire_3ds.roots()`` view (backend application + permission + profile).
EXTRA_ROOT_KEYS = ('application', 'application_permission', 'release_profile',
                   'slot_geometry', 'statuses', 'priorities', 'nominal_priorities',
                   'current_id', 'thread_state')


def typed_permission(application):
    """The shared APT module permission field as a typed, comparable value."""
    value = getattr(application, 'screen_capture_post_permission', None)
    return (type(value).__name__, value)


def bind_runtime(plan, uc, runner, profile):
    """Bind the live UC/runner and the EXACT configured release profile."""
    bindings = plan.get('bindings')
    if not isinstance(bindings, dict):
        raise TypeError('plan has no strong root bindings')
    peer_model.bind_runtime(plan, uc, runner)
    bindings['release_profile'] = profile
    return plan


def extra_bindings(kernel):
    """Live view of the extra roots this module binds (identity + frozen values)."""
    manager = kernel.thread_manager
    entry = (kernel.service_registry or {}).get('APT:A')
    backend = getattr(getattr(entry, 'transport', None), 'server_backend', None)
    application = getattr(backend, 'application', None)
    slots = {}
    if manager is not None:
        for tid, thread in manager.threads.items():
            slots[tid] = (thread.slot_base, thread.slot_index, thread.slot_size)
    return {
        'application': application,
        'application_permission': typed_permission(application),
        'thread_state': kernel.thread_state,
        'slot_geometry': slots,
        'statuses': dict(manager.status) if manager is not None else None,
        'priorities': dict(manager.priorities) if manager is not None else None,
        'nominal_priorities': (dict(manager.nominal_priorities)
                               if manager is not None else None),
        'current_id': manager.current_id if manager is not None else None,
    }


def extra_root_mismatches(staged, live):
    """Identity/value mismatches for the extra roots (reference-free comparison)."""
    if not isinstance(staged, dict) or not isinstance(live, dict):
        return ['missing_roots']
    failures = []
    for key in ('application', 'thread_state'):
        if staged.get(key) is not live.get(key):
            failures.append('extra.' + key)
    for key in ('application_permission', 'release_profile', 'slot_geometry', 'statuses',
                'priorities', 'nominal_priorities', 'current_id'):
        if staged.get(key) != live.get(key):
            failures.append('extra.' + key)
    return failures


def _no(reason, **extra):
    return {'ok': False, 'reason': reason, 'kind': KIND, 'result_ready': False,
            'detail': ('primary owner/no-waiter APT mutex cycle release refused; '
                       'no owner/priority/CPU/wake mutation'),
            **extra}


def prepare(kernel, handle, trap):
    """Validate the exact live primary/no-waiter/no-Ready shape; return a pure plan."""
    try:
        if kernel is None or type(handle) is not int or not isinstance(trap, dict):
            return _no('unsupported_input')
        pc, raw_hex = trap.get('pc'), trap.get('raw_hex')
        mode, size, architecture = trap.get('mode'), trap.get('size'), trap.get('architecture')
        if (mode != 'arm' or type(size) is not int or size != 4 or raw_hex != TRAP_RAW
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
                or owner is not manager.primary
                or manager.current_id != owner.thread_id
                or manager.status.get(owner.thread_id) != 'Running'
                or kernel.thread_state is not owner):
            return _no('invalid_current_owner')
        if architecture.get('tpidruro') != owner.slot_base:
            return _no('invalid_live_tls')
        ref = handles.lookup(handle)
        entry = kernel.service_registry.get('APT:A')
        transport = getattr(entry, 'transport', None)
        backend = getattr(transport, 'server_backend', None)
        # The REAL APT:A server service object, not any duck-typed object that
        # happens to expose the same ``lock`` pointer.
        if (not isinstance(backend, kernel_3ds.APTServerService)
                or backend.application is None
                or not isinstance(ref, apt_lock_3ds.ServiceMutexRef) or ref.closed
                or ref.handle != handle
                or ref.owner_pid != kernel.process_identity.pid
                or ref.backing is not backend.lock
                or not isinstance(ref.backing, apt_lock_3ds.ServiceMutexBacking)):
            return _no('invalid_mutex_identity')
        backing = ref.backing
        if backing.name != 'APT_U:Lock' or backing.service_owned is not True or backing.destroyed is not False:
            return _no('invalid_mutex_identity')
        live_refs = [obj for obj in handles.objects.values()
                     if isinstance(obj, apt_lock_3ds.ServiceMutexRef) and not obj.closed
                     and obj.backing is backing]
        # The admitted scope is exactly ONE live guest reference (the original
        # scene's h9 / guest_refs 1); a second alias or any other count is refused
        # instead of being generalised to ``>= 1``.
        if (type(backing.guest_refs) is not int or backing.guest_refs != 1
                or len(live_refs) != 1 or not any(obj is ref for obj in live_refs)):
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
        # The exact value the accepted 63 -> 48 reacquire leaves stored; Release never rewrites it.
        if type(backing.priority) is not int or backing.priority != PRIMARY_CYCLE_PRIORITY:
            return _no('unsupported_mutex_priority')
        ids = set(manager.threads)
        # Exactly the accepted three-thread scene: the primary plus the single SM
        # peer and the single plural group peer, all really owned by this manager.
        if (len(ids) != PRIMARY_CYCLE_THREADS
                or ids != set(manager.status) or ids != set(manager.priorities)
                or ids != set(manager.nominal_priorities) or manager.current_id not in ids
                or any(not manager.owns(manager.threads[tid]) for tid in ids)):
            return _no('inconsistent_scheduler_tables')
        owner_id = owner.thread_id
        nominal = manager.nominal_priorities.get(owner_id)
        effective = manager.priorities.get(owner_id)
        # The exact admitted primary priority: 48 nominal == 48 effective ==
        # min(nominal, mutex 48).  A 47/0/49 primary is refused, not range-admitted.
        if (type(nominal) is not int or type(effective) is not int
                or nominal != PRIMARY_CYCLE_PRIORITY or effective != PRIMARY_CYCLE_PRIORITY
                or min(nominal, backing.priority) != PRIMARY_CYCLE_PRIORITY):
            return _no('unsupported_priority_state')
        peers = {}
        kinds = []
        for tid, thread in manager.threads.items():
            if (type(tid) is not int or not isinstance(thread, ThreadState) or thread.thread_id != tid
                    or not manager.owns(thread)
                    or type(manager.priorities[tid]) is not int or not 0 <= manager.priorities[tid] <= 63
                    or type(manager.nominal_priorities[tid]) is not int
                    or not 0 <= manager.nominal_priorities[tid] <= 63):
                return _no('invalid_thread_or_priority')
            if thread is owner:
                continue
            if (thread.held_mutexes or thread.pending_mutexes):
                return _no('unsupported_competing_thread')
            if manager.status.get(tid) != 'WaitSynchAny':
                # Ready (any priority) would be a reschedule competitor: fail closed.
                return _no('unsupported_ready_competition',
                           competitor_status=manager.status.get(tid))
            wait = manager.waits.get(tid)
            if wait is None:
                return _no('unknown_peer_wait_kind')
            semaphore_peer, semaphore_reason = peer_model._semaphore_peer(kernel, manager, tid, thread)
            if semaphore_peer is not None:
                peers[str(tid)], kind = semaphore_peer, 'sm_notification_semaphore'
                kinds.append(kind)
                continue
            group_peer, group_reason = peer_model._group_peer(kernel, handles, manager, tid, thread)
            if group_peer is not None:
                peers[str(tid)], kind = group_peer, 'wait_n_multi_event'
                kinds.append(kind)
                continue
            if isinstance(wait, peer_model.GroupEventWaitState):
                return _no(group_reason)
            return _no(semaphore_reason)
        # Exactly ONE real SM semaphore peer and exactly ONE real plural group peer.
        if (len(peers) != PRIMARY_CYCLE_THREADS - 1
                or sorted(kinds) != ['sm_notification_semaphore', 'wait_n_multi_event']
                or set(peers) != {str(tid) for tid in ids if tid != owner_id}):
            return _no('unsupported_peer_composition', peer_kinds=sorted(kinds),
                       peer_count=len(peers))
        group_peer = next(peer for peer in peers.values()
                          if peer['wait_kind'] == 'wait_n_multi_event')
        if (group_peer['member_count'] != 3 or len(group_peer['members']) != 3
                or len(group_peer['reverse_indices']) != 3
                or sorted(group_peer['retentions']) != [1, 1, 1]
                or group_peer['all_unsignaled'] is not True):
            return _no('unsupported_group_member_set')
        if set(manager.waits) != ids - {owner_id}:
            return _no('inconsistent_waits')
        for backing_key, waits in manager.backing_waiters.items():
            if (not isinstance(waits, dict) or not waits
                    or any(manager.waits.get(tid) is not wait
                           or (wait.member_index(backing_key) is None
                               if isinstance(wait, peer_model.GroupEventWaitState)
                               else getattr(wait, 'backing', None) is not backing_key)
                           for tid, wait in waits.items())):
                return _no('inconsistent_backing_waiters')
        if not isinstance(manager.contexts.get(owner_id), UcContext):
            return _no('missing_owner_context')
        bindings = peer_model.roots(kernel, ref=ref, backing=backing)
        bindings.update(extra_bindings(kernel))
        # Bound by the caller through bind_runtime with the EXACT configured profile;
        # a profile change between request and apply is refused as stale.
        bindings['release_profile'] = None
        return {'ok': True, 'kind': KIND, 'profile': PROFILE, 'result_ready': False,
                'manager': manager, 'owner': owner, 'ref': ref, 'backing': backing,
                'handle': handle, 'trap_pc': pc, 'trap_raw_hex': raw_hex, 'trap_mode': mode,
                'trap_size': size, 'trap_architecture': deepcopy(architecture),
                'owner_thread_id': owner_id, 'owner_nominal': nominal,
                'owner_effective_before': effective, 'owner_effective_after': nominal,
                'mutex_priority_before': backing.priority,
                'mutex_priority_after': backing.priority,
                'recursion_before': backing.recursion, 'recursion_after': 0,
                'guest_refs_before': backing.guest_refs,
                'blocked_peer_ids': tuple(sorted(thread.thread_id for tid, thread
                                                 in manager.threads.items() if thread is not owner)),
                'blocked_peer_kinds': sorted(kinds), 'blocked_peers': peers,
                'ready_peer_ids': (), 'ready_competitors': 0,
                'next_pc': pc + 4, 'selected_ready': owner, 'context_switch': False,
                'bindings': bindings,
                'source': SOURCE, 'source_order': list(SOURCE_ORDER)}
    except Exception:  # noqa: BLE001 - any malformed model/backend must fail closed
        return _no('malformed_state')
