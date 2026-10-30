"""Only first immediate Acquire of the existing unlocked APT service mutex.

mutex.cpp53-70 and svc.cpp802-831: real strong owner/held references, priority
update and reschedule request. No recursive/contended waits or release/exit.
"""
import apt_lock_3ds

PROFILE_FIRST = 'apt-unlocked'
PROFILE_COMBINED = 'apt-unlocked-and-contended'
PROFILE_REACQUIRE = 'apt-unlocked-contended-reacquire'
POLICIES = ('none', PROFILE_FIRST, PROFILE_COMBINED, PROFILE_REACQUIRE)
#: Explicit capability sets (no silent fallback anywhere): the profiles that own the
#: first immediate Acquire, and those that additionally own the deferred secondary
#: contended wait.  The reacquire profile is a SUPERSET of the combined profile.
FIRST_ACQUIRE_PROFILES = (PROFILE_FIRST, PROFILE_COMBINED, PROFILE_REACQUIRE)
CONTENDED_WAIT_PROFILES = (PROFILE_COMBINED, PROFILE_REACQUIRE)


def prepare(kernel, handle, low, high, mode='arm', size=4):
    def no(reason):
        return {'ok': False, 'reason': reason, 'result_ready': False,
                'detail': 'first APT mutex Acquire subset refused; no owner/CPU/wait/timer mutation'}
    if kernel is None or kernel.mutex_waits not in FIRST_ACQUIRE_PROFILES:
        return no('mutex_wait_profile_disabled')
    if mode != 'arm' or size != 4 or type(low) is not int or type(high) is not int or (low, high) != (0xFFFFFFFF, 0xFFFFFFFF):
        return no('unsupported_mutex_wait_mode_or_timeout')
    manager, thread, handles = kernel.thread_manager, kernel.thread_state, kernel.handles
    if (manager is None or thread is None or not manager.owns(thread) or thread is not manager.primary
            or manager.current_id != thread.thread_id or manager.status.get(thread.thread_id) != 'Running'
            or kernel.process_identity is None or handles is None):
        return no('mutex_wait_not_owned_running_primary')
    ref = handles.lookup(handle)
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    if (not isinstance(ref, apt_lock_3ds.ServiceMutexRef) or ref.backing is None
            or ref.owner_pid != kernel.process_identity.pid or backend is None or ref.backing is not backend.lock):
        return no('not_current_service_mutex_ref')
    backing = ref.backing
    if (not backing.service_owned or backing.destroyed or backing.guest_refs < 1
            or backing.holding_owner is not None or backing.recursion != 0 or backing.waiters
            or backing.priority is not None or thread.held_mutexes):
        return no('mutex_not_first_unlocked_acquire')
    ids = set(manager.threads)
    if ids != set(manager.status) or ids != set(manager.priorities) or ids != set(manager.nominal_priorities):
        return no('inconsistent_scheduler_tables')
    for tid, other in manager.threads.items():
        if (not manager.owns(other) or type(manager.priorities[tid]) is not int or not 0 <= manager.priorities[tid] <= 63
                or type(manager.nominal_priorities[tid]) is not int or not 0 <= manager.nominal_priorities[tid] <= 63):
            return no('unknown_thread_priority')
        if other is thread:
            continue
        wait = manager.waits.get(tid)
        if (manager.status[tid] != 'WaitSynchAny' or wait is None or wait.thread is not other
                or other.held_mutexes):
            return no('unsupported_other_ready_or_unknown_thread')
    priority = manager.priorities[thread.thread_id]
    nominal = manager.nominal_priorities[thread.thread_id]
    if type(nominal) is not int or not 0 <= nominal <= 63 or nominal != priority:
        return no('unsupported_priority_state')
    best = min(nominal, priority)  # actual UpdatePriority over the newly held mutex
    decision = {'requested': True, 'source': 'Mutex::Acquire -> UpdatePriority -> PrepareReschedule',
                'nominal_priority': nominal, 'effective_before': priority, 'held_mutex_priorities': [priority],
                'effective_after': best, 'other_ready_thread_ids': [],
                'other_thread_status': {str(t): manager.status[t] for t in ids if t != thread.thread_id},
                'current_thread_id': thread.thread_id, 'selected_thread_id': thread.thread_id,
                'context_switch': False, 'decision': 'no other Ready thread; current Running remains selected'}
    return {'ok': True, 'thread': thread, 'backing': backing, 'manager': manager,
            'new_held': {backing}, 'priority': priority, 'effective': best, 'decision': decision,
            'new_decisions': (manager.mutex_reschedules + [decision])[-16:]}


def publish(plan):
    """Prevalidated synchronous commit after CPU return readback, no guest interval."""
    thread, backing, manager = plan['thread'], plan['backing'], plan['manager']
    backing.priority = plan['priority']
    thread.held_mutexes = plan['new_held']  # strong mutex reference
    backing.holding_owner = thread  # strong actual ThreadState, NOT numeric tid
    backing.recursion = 1
    manager.priorities[thread.thread_id] = plan['effective']
    manager.mutex_reschedules = plan['new_decisions']


def graph(kernel, backing):
    manager = kernel.thread_manager
    owner = backing.holding_owner
    return {'mutex': backing.as_record(), 'owner_is_actual_owned_thread': manager is not None and manager.owns(owner),
            'owner_tid': getattr(owner, 'thread_id', None),
            'owner_held_contains_same_object': owner is not None and backing in getattr(owner, 'held_mutexes', ()),
            'guest_refs_are_not_owner_refs': True,
            'strong_cycle_boundary': ('owner/held strong pair retained; opt-in transfer and '
                                     'owner-held/no-waiter Release subsets exist; general Release/wake '
                                     'and thread Exit symmetry not implemented')}
