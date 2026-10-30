"""Deferred owner ReleaseMutex with no waiters: model + CPU-return transaction.

``apply_transition`` runs outside ``emu_start``.  It re-validates the plan and the
live trap, freezes independent pre/post boundaries, performs only the
source-supported delta (recursion 1 -> 0, held set erase, holding_owner -> None,
priority stays 63, effective priority stays nominal, current Running owner stays
selected), stages the host-compatibility return (R0 = 0, PC = trap + 4) with a
fresh full architecture read-back, and publishes a bounded evidence record.

The model mutations follow the exact ``Mutex::Release`` source order: recursion
1 -> 0 first, then the held-set erase, then the ``UpdatePriority`` effect (the
effective priority stays nominal), then ``holding_owner = None``, then the empty
wakeup (zero iterations) and reschedule that keeps the Running current owner.
No wake, no handle/TLS/thread creation, no scheduler switch, no IPC counter and
no guest memory write happen here; the guest executes the next real instruction
(``bx lr`` in the fixture) after the transaction.

Rollback never infers the CPU state from a stage flag: it takes a fresh full
architecture snapshot on every failure, restores the source-owned UcContext plus
CPACR/TPIDRURO/TPIDRURW/SPSR when the CPU really changed, and then re-freezes an
independent recovery boundary that must equal the pre boundary (the conservative
exclusive-monitor guard delta is the only permitted difference). Container
objects are restored by identity, the release-record list included.
"""
import hashlib
from copy import deepcopy
from typing import Any
from weakref import WeakKeyDictionary

import apt_owner_release_3ds as model
import exclusive_boot
import notification_boot
import thread_boot
import threading_3ds
from unicorn import arm_const as arm
from unicorn.unicorn import UcContext

KIND = model.KIND
HISTORY_CAPACITY = 8
_CONSERVED_KEYS = ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                   'resource_backing_sha256', 'physical_pool_sha256', 'mutex_registry_sha256',
                   'tid_allocator')


def _checkpoint(stage):
    """Fault-injection boundary; never touches model or CPU."""


def architecture_snapshot(uc):
    """Full ARM11/VFPv2 projection plus SPSR, every read taken live from this UC."""
    record = thread_boot.snapshot(uc)
    record['spsr'] = uc.reg_read(arm.UC_ARM_REG_SPSR)
    return record


def _sha(data):
    return hashlib.sha256(bytes(data)).hexdigest()


def _port_record(port):
    return {'identity': id(port), 'backend_identity': id(port.server_backend),
            'active': port.active_sessions, 'open': port.open_sessions,
            'maximum': port.max_sessions, 'total_connections': port.total_connections,
            'refused': port.refused_connections, 'rollbacks': port.rollbacks,
            'sessions': [{'client_identity': id(client), 'server_identity': id(server),
                          'client_handle': client.handle, 'client_closed': client.closed,
                          'server_closed': server.closed} for client, server in port.sessions],
            'pending_server_identities': [id(server) for server in port.pending_sessions]}


def _handles_record(kernel):
    handles = kernel.handles
    return {'capacity': handles.capacity, 'created': handles.created, 'closed': handles.closed,
            'open': handles.open_count, 'next_handle': handles._next_handle,
            'objects': [{'handle': key, 'type': type(ref).__name__, 'identity': id(ref),
                         'closed': ref.closed,
                         'backing_identity': id(ref.backing) if getattr(ref, 'backing', None) is not None else None,
                         'backing_guest_refs': getattr(getattr(ref, 'backing', None), 'guest_refs', None),
                         'owner_pid': getattr(ref, 'owner_pid', None),
                         'server_session_identity': (id(ref.server_session)
                                                     if getattr(ref, 'server_session', None) is not None else None)}
                        for key, ref in sorted(handles.objects.items())],
            'named_ports': {name: _port_record(port) for name, port in sorted(kernel.named_ports.items())},
            'service_ports': {name: _port_record(item.transport)
                              for name, item in sorted(kernel.service_registry.items())}}


def boundary_snapshot(runner, uc, plan, phase):
    """Freeze bounded, cycle-free live state at a real transaction boundary."""
    kernel, manager = runner.kernel, plan['manager']
    owner, backing = plan['owner'], plan['backing']
    shared = notification_boot.conserved_state(runner, uc)
    if shared.get('tls_readable_bytes') != kernel.thread_state.slot_size:
        raise RuntimeError('current TLS snapshot incomplete')
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    application = backend.application if backend is not None else None
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    peers = {}
    for tid, thread in manager.threads.items():
        if thread is owner:
            continue
        wait = manager.waits.get(tid)
        context = manager.contexts.get(tid)
        peers[str(tid)] = {
            'thread_identity': id(thread), 'status': manager.status[tid],
            'priority': manager.priorities[tid],
            'nominal_priority': manager.nominal_priorities[tid],
            'context_identity': id(context) if context is not None else None,
            'context_sha256': _sha(context) if context is not None else None,
            'tls_opaque_sha256': _sha(uc.mem_read(thread.slot_base, thread.slot_size)),
            'guest_known_mask_hex': bytes(thread.initialized).hex(),
            'kernel_known_mask_hex': bytes(thread.kernel_written).hex(),
            'held_identities': tuple(sorted(id(item) for item in thread.held_mutexes)),
            'pending_identities': tuple(sorted(id(item) for item in thread.pending_mutexes)),
            'wait_record': deepcopy(wait.as_record()) if wait is not None else None,
            'wait_context_is_published': wait is not None and context is wait.context,
            'backing_relation_is_original': (
                wait is not None and bool(threading_3ds.wait_backings(wait))
                and all(manager.backing_waiters.get(backing, {}).get(tid) is wait
                        for backing in threading_3ds.wait_backings(wait)))}
    window_lo = max(0, plan['trap_pc'] - 0x40)
    window_hi = min(0x100000000 - 4, plan['trap_pc'] + 0x40)
    snapshot = {
        'phase': phase,
        'source': 'live outside emu_start; opaque TLS hashes do not imply known bytes',
        'stable': {
            'conserved': {key: shared.get(key) for key in _CONSERVED_KEYS},
            'event_registry': deepcopy(kernel.event_registry.as_record()) if kernel.event_registry else None,
            'event_registry_next_id': kernel.event_registry.next_object_id if kernel.event_registry else None,
            'mutex_registry_next_id': kernel.mutex_registry.next_object_id if kernel.mutex_registry else None,
            'apt_application': deepcopy(application.as_record()) if application is not None else None,
            'apt_event_identities': ([id(application.notification_event), id(application.parameter_event)]
                                     if application is not None else None),
            'handles': _handles_record(kernel),
            'sm_registry': deepcopy(registry.as_record()) if registry is not None else None,
            'sm_semaphore_identities': ({str(pid): id(record.semaphore)
                                         for pid, record in registry.records.items()}
                                        if registry is not None else None),
            'peers': peers,
            'exclusive_guard': {'generation': manager.exclusive_generation,
                                'thread_id': manager.exclusive.get('thread_id'),
                                'trusted': manager.exclusive.get('trusted'),
                                'backend_monitor_clear_verified':
                                    manager.exclusive.get('backend_monitor_clear_verified'),
                                'reason': manager.exclusive.get('reason'),
                                'pending': manager.exclusive_pending is not None},
            'guest_memory': {'thread_tls_sha256': {str(tid): _sha(uc.mem_read(thread.slot_base,
                                                                             thread.slot_size))
                                                   for tid, thread in manager.threads.items()},
                             'trap_window_sha256': _sha(uc.mem_read(window_lo, window_hi - window_lo)),
                             'trap_bytes_hex': bytes(uc.mem_read(plan['trap_pc'], 4)).hex()},
            'mutex': {'identity': id(backing),
                      'owner_thread_id': backing.holding_owner.thread_id if backing.holding_owner else None,
                      'owner_identity': id(backing.holding_owner) if backing.holding_owner else None,
                      'recursion': backing.recursion, 'guest_refs': backing.guest_refs,
                      'priority': backing.priority,
                      'service_owned': backing.service_owned, 'destroyed': backing.destroyed,
                      'owner_held_contains_mutex': backing in owner.held_mutexes,
                      'waiters': tuple(thread.thread_id for thread in backing.waiters),
                      'in_backing_waiters': backing in manager.backing_waiters}},
        'scheduler': {'current_id': manager.current_id,
                      'kernel_thread_id': kernel.thread_state.thread_id,
                      'kernel_thread_identity': id(kernel.thread_state),
                      'status': dict(manager.status), 'priorities': dict(manager.priorities),
                      'nominal_priorities': dict(manager.nominal_priorities),
                      'thread_identities': {tid: id(thread) for tid, thread in manager.threads.items()},
                      'held_identities': {tid: tuple(sorted(id(item) for item in thread.held_mutexes))
                                          for tid, thread in manager.threads.items()},
                      'pending_identities': {tid: tuple(sorted(id(item) for item in thread.pending_mutexes))
                                             for tid, thread in manager.threads.items()},
                      'wait_ids': sorted(manager.waits),
                      'context_identities': {tid: id(context) for tid, context in manager.contexts.items()},
                      'backing_waiter_identities': tuple(sorted(
                          (id(backing_key), tuple(sorted(tids)))
                          for backing_key, tids in manager.backing_waiters.items())),
                      'mutex_priority': backing.priority,
                      'mutex_recursion': backing.recursion,
                      'mutex_holding_owner_identity': (id(backing.holding_owner)
                                                       if backing.holding_owner is not None else None),
                      'mutex_waiters': tuple(thread.thread_id for thread in backing.waiters)},
        'cpu_architecture': architecture_snapshot(uc)}
    return deepcopy(snapshot)


def _cpu_expected(pre_cpu, plan):
    expected = deepcopy(pre_cpu)
    expected['gpr']['r0'] = 0
    expected['gpr']['pc'] = plan['next_pc']
    return expected


def boundary_checks(pre, post, plan):
    """Independent pre/post comparison with only the expected delta allowed."""
    a, z = pre['scheduler'], post['scheduler']
    owner_id = plan['owner_thread_id']
    components = {key: pre['stable'][key] == post['stable'][key]
                  for key in pre['stable'] if key != 'mutex'}
    pre_mutex, post_mutex = pre['stable']['mutex'], post['stable']['mutex']
    mutex_delta = (
        pre_mutex['identity'] == post_mutex['identity'] == id(plan['backing'])
        and pre_mutex['owner_identity'] == id(plan['owner'])
        and post_mutex['owner_identity'] is None
        and pre_mutex['owner_thread_id'] == owner_id and post_mutex['owner_thread_id'] is None
        and pre_mutex['recursion'] == 1 and post_mutex['recursion'] == 0
        and pre_mutex['priority'] == post_mutex['priority'] == plan['mutex_priority_after']
        and pre_mutex['guest_refs'] == post_mutex['guest_refs'] == plan['guest_refs_before']
        and pre_mutex['service_owned'] is True and post_mutex['service_owned'] is True
        and pre_mutex['destroyed'] is False and post_mutex['destroyed'] is False
        and pre_mutex['waiters'] == post_mutex['waiters'] == ()
        and pre_mutex['in_backing_waiters'] is False and post_mutex['in_backing_waiters'] is False
        and pre_mutex['owner_held_contains_mutex'] is True
        and post_mutex['owner_held_contains_mutex'] is False)
    expected = deepcopy(a)
    expected['held_identities'][owner_id] = ()
    expected.update({'current_id': owner_id, 'kernel_thread_id': owner_id,
                     'kernel_thread_identity': id(plan['owner']),
                     'mutex_recursion': 0, 'mutex_holding_owner_identity': None,
                     'mutex_waiters': ()})
    return {
        'stable_components': components,
        'stable_fields_equal': all(components.values()),
        'preconditions': (
            a['current_id'] == owner_id and a['kernel_thread_id'] == owner_id
            and a['kernel_thread_identity'] == id(plan['owner'])
            and a['status'][owner_id] == 'Running'
            and a['priorities'][owner_id] == plan['owner_effective_before']
            and a['priorities'][owner_id] == a['nominal_priorities'][owner_id] == plan['owner_nominal']
            and a['held_identities'][owner_id] == (id(plan['backing']),)
            and a['pending_identities'][owner_id] == ()
            and not a['mutex_waiters'] and a['mutex_priority'] == plan['mutex_priority_before']
            and a['status'][plan['ready_peer'].thread_id] == 'Ready'
            and a['priorities'][plan['ready_peer'].thread_id] == plan['ready_peer_priority']),
        'mutex_owner_released': mutex_delta,
        'scheduler_exact_release_delta': z == expected,
        'no_context_switch': (a['current_id'] == z['current_id'] == owner_id
                              and a['kernel_thread_identity'] == z['kernel_thread_identity']
                              == id(plan['owner'])
                              and a['status'] == z['status'] and a['priorities'] == z['priorities']),
        'main_ready_unchanged': (z['status'][plan['ready_peer'].thread_id] == 'Ready'
                                 and z['priorities'][plan['ready_peer'].thread_id]
                                 == plan['ready_peer_priority']),
        'waits_unchanged': (a['wait_ids'] == z['wait_ids']
                            and a['backing_waiter_identities'] == z['backing_waiter_identities']),
        'pre_cpu_matches_live_trap': pre['cpu_architecture'] == plan['trap_architecture'],
        'cpu_return_exact': post['cpu_architecture'] == _cpu_expected(pre['cpu_architecture'], plan)}


def _build_record(plan, pre, post, checks, actual_cpu):
    history = {
        'kind': KIND, 'owner_thread_id': plan['owner_thread_id'],
        'owner_nominal': plan['owner_nominal'],
        'owner_effective_before': plan['owner_effective_before'],
        'owner_effective_after': plan['owner_effective_after'],
        'mutex_priority_before': plan['mutex_priority_before'],
        'mutex_priority_after': plan['mutex_priority_after'],
        'recursion_before': 1, 'recursion_after': 0,
        'guest_refs_before': plan['guest_refs_before'], 'holding_owner_after': None,
        'owner_held_after': False, 'selected_thread_id': plan['owner_thread_id'],
        'context_switch': False, 'context_loaded': False,
        'waiter_count': 0, 'wakeup_iterations': 0, 'wakeups': 0, 'waiters_woken': 0,
        'threads_created': 0, 'handles_allocated': 0, 'guest_memory_written': False,
        'source': plan['source'], 'source_order': plan['source_order'],
        'pc_policy': ('host compatibility: ARM trap PC + 4; the following native guest '
                      'BX LR determines the real mode/PC, no hardware behavior claimed'),
        'owner_live_trap': deepcopy(plan['trap_architecture']),
        'expected_cpu_after_return': deepcopy(actual_cpu),
        'boundary_pre': deepcopy(pre), 'boundary_post': deepcopy(post),
        'boundary_checks': deepcopy(checks)}
    return {'kind': KIND, 'owner_thread_id': plan['owner_thread_id'],
            'handle': plan['handle'], 'mutex_object_key': 'service:APT_U:Lock',
            'trap': {'pc': plan['trap_pc'], 'raw_hex': plan['trap_raw_hex'],
                     'mode': plan['trap_mode'], 'size': plan['trap_size'],
                     'thread_id': plan['owner_thread_id'], 'r0_handle': plan['handle'],
                     'tpidruro': plan['trap_architecture']['tpidruro']},
            'prepared_return': {'r0': 0, 'pc': plan['next_pc'], 'native_svc': False,
                                'policy': 'host compatibility return; the guest executes the next instruction'},
            'history': history, 'result_staged': True, 'guest_resumed_at_commit': False,
            'context_switched': False, 'exclusive_monitor_clear_verified': False,
            'status_at_commit': dict(plan['manager'].status),
            'selected_thread_id': plan['owner_thread_id'],
            'observers': [{'thread_id': plan['owner_thread_id'],
                           'expected_initial_pc': plan['next_pc'], 'instructions': [],
                           'binding': ('strong live owner ThreadState + ThreadManager + this UC '
                                       '+ live TPIDRURO; object refs stay private, never JSON'),
                           'same_owner_verified': False, 'live_tpidruro_matches': False,
                           'native_guest_executed_by_owner': False,
                           'native_execution_witness': 'not_witnessed'}]}


_MANAGER_CONTAINERS = ('priorities', 'nominal_priorities', 'status', 'waits',
                       'backing_waiters', 'contexts', 'threads', 'exclusive')


def _snapshot_model(kernel, plan, runner):
    """Capture the real container objects AND their contents for identity-preserving undo."""
    manager, backing = plan['manager'], plan['backing']
    containers = {}
    for name in _MANAGER_CONTAINERS:
        container = getattr(manager, name)
        containers[name] = (container, dict(container))
    containers['wait_transitions'] = (manager.wait_transitions, list(manager.wait_transitions))
    containers['release_transactions'] = (runner.release_transactions,
                                          list(runner.release_transactions))
    thread_objects = dict(manager.threads)
    held = {tid: (thread.held_mutexes, set(thread.held_mutexes))
            for tid, thread in thread_objects.items()}
    pending = {tid: (thread.pending_mutexes, set(thread.pending_mutexes))
               for tid, thread in thread_objects.items()}
    return {'containers': containers, 'thread_objects': thread_objects,
            'held': held, 'pending': pending,
            'holding_owner': backing.holding_owner, 'recursion': backing.recursion,
            'priority': backing.priority, 'waiters': backing.waiters,
            'guest_refs': backing.guest_refs,
            'current_id': manager.current_id, 'thread_state': kernel.thread_state,
            'exclusive_generation': manager.exclusive_generation,
            'exclusive_pending': manager.exclusive_pending}


def _rebind_and_restore(manager, name, container, contents):
    if getattr(manager, name) is not container:
        setattr(manager, name, container)
    container.clear()
    container.update(contents)


def _restore_model(kernel, plan, runner, undo):
    """Rebind the ORIGINAL containers, restore contents in place, then verify identity."""
    manager, backing = plan['manager'], plan['backing']
    try:
        for name in _MANAGER_CONTAINERS:
            container, contents = undo['containers'][name]
            _rebind_and_restore(manager, name, container, contents)
        transitions, transition_contents = undo['containers']['wait_transitions']
        if manager.wait_transitions is not transitions:
            manager.wait_transitions = transitions
        transitions[:] = transition_contents
        records, record_contents = undo['containers']['release_transactions']
        if runner.release_transactions is not records:
            runner.release_transactions = records
        records[:] = record_contents
        for tid, thread in undo['thread_objects'].items():
            container, contents = undo['held'][tid]
            if thread.held_mutexes is not container:
                thread.held_mutexes = container
            container.clear()
            container.update(contents)
            container, contents = undo['pending'][tid]
            if thread.pending_mutexes is not container:
                thread.pending_mutexes = container
            container.clear()
            container.update(contents)
        backing.holding_owner = undo['holding_owner']
        backing.recursion = undo['recursion']
        backing.priority = undo['priority']
        backing.waiters = undo['waiters']
        backing.guest_refs = undo['guest_refs']
        manager.current_id = undo['current_id']
        kernel.thread_state = undo['thread_state']
        manager.exclusive_generation = undo['exclusive_generation']
        manager.exclusive_pending = undo['exclusive_pending']
    except Exception:  # noqa: BLE001 - restoration cannot be attested
        return {'containers': False, 'model': False, 'records': False}
    checks = {
        'containers': all(getattr(manager, name) is undo['containers'][name][0]
                          and getattr(manager, name) == undo['containers'][name][1]
                          for name in _MANAGER_CONTAINERS)
        and manager.wait_transitions is undo['containers']['wait_transitions'][0]
        and manager.wait_transitions == undo['containers']['wait_transitions'][1]
        and runner.release_transactions is undo['containers']['release_transactions'][0],
        'records': (runner.release_transactions is undo['containers']['release_transactions'][0]
                    and runner.release_transactions == undo['containers']['release_transactions'][1]),
        'model': (
            all(undo['held'][tid][0] is thread.held_mutexes
                and thread.held_mutexes == undo['held'][tid][1]
                and undo['pending'][tid][0] is thread.pending_mutexes
                and thread.pending_mutexes == undo['pending'][tid][1]
                for tid, thread in undo['thread_objects'].items())
            and backing.holding_owner is undo['holding_owner']
            and backing.recursion == undo['recursion'] and backing.priority == undo['priority']
            and backing.waiters is undo['waiters'] and backing.guest_refs == undo['guest_refs']
            and manager.current_id == undo['current_id']
            and kernel.thread_state is undo['thread_state']
            and manager.exclusive is undo['containers']['exclusive'][0]
            and manager.exclusive == undo['containers']['exclusive'][1]
            and manager.exclusive_generation == undo['exclusive_generation']
            and manager.exclusive_pending is undo['exclusive_pending']
            and manager.threads is undo['containers']['threads'][0]
            and all(manager.threads.get(tid) is thread
                    for tid, thread in undo['thread_objects'].items()))}
    return checks


def _containers_intact(manager, runner, undo):
    """Container identity check independent of the model-restore return value."""
    if not all(getattr(manager, name) is undo['containers'][name][0]
               for name in _MANAGER_CONTAINERS):
        return False
    if manager.wait_transitions is not undo['containers']['wait_transitions'][0]:
        return False
    if runner.release_transactions is not undo['containers']['release_transactions'][0]:
        return False
    return all(undo['held'][tid][0] is thread.held_mutexes
               and undo['pending'][tid][0] is thread.pending_mutexes
               for tid, thread in undo['thread_objects'].items())


def _boundary_equal(post, final):
    """Phase-label-insensitive equality of a re-frozen boundary against the verified one."""
    return all(post[key] == final[key] for key in ('stable', 'scheduler', 'cpu_architecture'))


def _recovery_confirmed(pre, recovery, exclusive_delta):
    """Independent fresh recovery boundary must equal pre (guard delta explicitly allowed)."""
    if recovery is None:
        return False
    components = {}
    for key in pre['stable']:
        if key == 'exclusive_guard' and exclusive_delta:
            components[key] = True
        else:
            components[key] = pre['stable'][key] == recovery['stable'][key]
    return (all(components.values())
            and pre['scheduler'] == recovery['scheduler']
            and pre['cpu_architecture'] == recovery['cpu_architecture'])


_BINDINGS = WeakKeyDictionary()  # runner -> bounded private strong-identity bindings


def _register_observer(runner, record, plan, uc):
    bindings = _BINDINGS.setdefault(runner, [])
    if len(bindings) >= HISTORY_CAPACITY:
        raise RuntimeError('owner release observer registry capacity exceeded')
    owner = plan['owner']
    bindings.append({'record': record, 'owner': owner, 'manager': plan['manager'], 'uc': uc,
                     'expected_pc': plan['next_pc'], 'mode': plan['trap_mode'],
                     'size': plan['trap_size'], 'tls': owner.slot_base, 'closed': False})


def binding_count(runner: Any) -> int:
    """Open strong observer bindings for this runner (diagnostics/tests only)."""
    try:
        return sum(1 for binding in _BINDINGS.get(runner, ()) if not binding['closed'])
    except TypeError:
        return 0


class _ObserverIdentityError(Exception):
    def __init__(self, reason, detail):
        super().__init__(reason)
        self.reason = reason
        self.detail = detail


def observe(runner: Any, uc: Any, pc: int, size: int) -> None:
    """Strong-identity native observation for the owner/no-waiter record only.

    The code hook fires BEFORE the instruction at ``pc`` executes, so the first
    (trap-side) hook only proves the owner is current at the staged return PC.
    Execution of that instruction is claimed only when a SECOND real same-owner
    hook supplies a fresh readback at a different PC; a missing / budget-truncated
    second hook stays an explicit ``not_witnessed`` (never back-filled at run end).
    """
    if runner is None:
        return
    bindings = _BINDINGS.get(runner)
    if not bindings:
        return
    run: Any = runner
    kernel = run.kernel
    if kernel is None:
        return
    manager = kernel.thread_manager
    if manager is None:
        return
    for binding in bindings:
        if binding['closed']:
            continue
        record = binding['record']
        if all(item is not record for item in run.release_transactions):
            binding['closed'] = True
            continue
        owner = binding['owner']
        observer = record['observers'][0]
        try:
            if binding['uc'] is not uc or binding['manager'] is not manager:
                raise _ObserverIdentityError(
                    'uc_or_manager_identity_changed',
                    {'same_uc': binding['uc'] is uc,
                     'same_manager': binding['manager'] is manager})
            live = kernel.thread_state
            live_tpidruro = uc.cpr_read(15, 0, 13, 0, 3, 0, False)
            if live is not owner or not manager.owns(owner) or manager.current_id != owner.thread_id:
                raise _ObserverIdentityError(
                    'owner_not_current_or_replaced',
                    {'registered_owner_thread_id': owner.thread_id,
                     'live_thread_id': getattr(live, 'thread_id', None),
                     'live_thread_is_registered_owner': live is owner,
                     'manager_owns_registered_owner': manager.owns(owner),
                     'manager_current_id': manager.current_id})
            if live_tpidruro != binding['tls']:
                raise _ObserverIdentityError(
                    'live_tpidruro_mismatch',
                    {'live_tpidruro': live_tpidruro, 'registered_tls': binding['tls']})
            mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
            instructions = observer['instructions']  # the record's own bounded list
            if not instructions:
                if pc != binding['expected_pc']:
                    raise _ObserverIdentityError(
                        'next_hook_pc_mismatch',
                        {'hook_pc': pc, 'expected_pc': binding['expected_pc']})
                if mode != binding['mode'] or size != binding['size']:
                    raise _ObserverIdentityError(
                        'next_hook_mode_or_size_mismatch',
                        {'hook_mode': mode, 'hook_size': size,
                         'expected_mode': binding['mode'], 'expected_size': binding['size']})
                instructions.append({'pc': pc, 'raw_hex': bytes(uc.mem_read(pc, size)).hex(),
                                     'thread_id': owner.thread_id, 'mode': mode, 'size': size,
                                     'hook_count': run.count,
                                     'before': thread_boot.snapshot(uc),
                                     'owner_verified': True, 'tpidruro': live_tpidruro})
                observer['instruction_1_owner_verified'] = True
            elif len(instructions) == 1 and 'next_readback' not in instructions[-1]:
                instructions[-1].update({'next_readback': thread_boot.snapshot(uc),
                                         'next_pc': pc, 'next_mode': mode, 'next_size': size,
                                         'next_hook_owner_verified': True})
                instructions.append({'pc': pc, 'raw_hex': bytes(uc.mem_read(pc, size)).hex(),
                                     'thread_id': owner.thread_id, 'mode': mode, 'size': size,
                                     'hook_count': run.count,
                                     'before': thread_boot.snapshot(uc),
                                     'owner_verified': True, 'tpidruro': live_tpidruro})
                observer['instruction_2_owner_verified'] = True
                binding['closed'] = True
            observer['same_owner_verified'] = True
            observer['live_tpidruro_matches'] = True
            # Derived from the captured evidence only: a next_readback exists on
            # the first hook exactly when the second real hook was observed. No
            # retired-instruction counter is read and nothing is filled in at
            # run end -- a single trap-side hook never claims guest execution.
            witnessed = bool(instructions) and 'next_readback' in instructions[0]
            observer['native_guest_executed_by_owner'] = witnessed
            observer['native_execution_witness'] = ('next_readback_confirmed' if witnessed
                                                    else 'not_witnessed')
        except _ObserverIdentityError as error:
            binding['closed'] = True
            observer['identity_failure'] = error.reason
            observer['identity_failure_detail'] = error.detail
            run.stop('owner_release_observer_identity_mismatch',
                        {'terminal': True, 'transaction_committed': True,
                         'reason': error.reason, **error.detail,
                         'native_hooks_observed': len(observer['instructions']),
                         'guest_continued': False})
            return
        except Exception as error:  # noqa: BLE001 - committed; never invent evidence
            binding['closed'] = True
            observer['identity_failure'] = 'observer_read_failed'
            run.stop('owner_release_observer_failed',
                        {'terminal': True, 'transaction_committed': True, 'error': str(error)})
            return


def apply_transition(runner, uc, pending):
    """Stopped-engine transaction: validate, commit, linearize, observe, or fully roll back."""
    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND, 'guest_resumed': False, **extra}

    plan = pending.get('plan') if isinstance(pending, dict) else None
    if (not isinstance(plan, dict) or plan.get('ok') is not True or plan.get('kind') != KIND
            or pending.get('uc') is not uc):
        return fail('invalid_owner_release_plan', transaction_committed=False, terminal=True)
    kernel = runner.kernel
    trap = {'pc': plan['trap_pc'], 'raw_hex': plan['trap_raw_hex'], 'mode': plan['trap_mode'],
            'size': plan['trap_size'], 'architecture': plan['trap_architecture']}
    try:
        fresh = model.prepare(kernel, plan.get('handle'), trap)
    except Exception:  # noqa: BLE001 - a malformed live graph is a refusal, not a commit
        fresh = {'ok': False}
    identities = ('manager', 'owner', 'ref', 'backing', 'ready_peer')
    values = ('handle', 'trap_pc', 'trap_raw_hex', 'trap_mode', 'trap_size', 'owner_thread_id',
              'owner_nominal', 'owner_effective_before', 'mutex_priority_before',
              'recursion_before', 'guest_refs_before', 'ready_peer_priority',
              'blocked_peer_ids', 'next_pc')
    if (not fresh.get('ok') or any(plan.get(key) is not fresh.get(key) for key in identities)
            or any(plan.get(key) != fresh.get(key) for key in values)
            or plan['trap_architecture'] != fresh['trap_architecture']):
        return fail('stale_plan', transaction_committed=False)
    try:
        live = architecture_snapshot(uc)
        if (live != plan['trap_architecture']
                or uc.reg_read(arm.UC_ARM_REG_PC) != plan['trap_pc']
                or uc.reg_read(arm.UC_ARM_REG_R0) != plan['handle']
                or bytes(uc.mem_read(plan['trap_pc'], 4)).hex() != plan['trap_raw_hex']):
            return fail('invalid_live_trap', transaction_committed=False)
    except Exception as error:  # noqa: BLE001 - refuse rather than trust an unreadable trap
        return fail('invalid_live_trap', transaction_committed=False, error=str(error))
    try:
        pre = boundary_snapshot(runner, uc, plan, 'pre_owner_release_trap')
    except Exception as error:  # noqa: BLE001 - observer precedes every model/CPU write
        return fail('owner_release_precommit_observation_failed', transaction_committed=False,
                    terminal=True, error=str(error))
    try:
        recovery_context = uc.context_save()
        if not isinstance(recovery_context, UcContext):
            raise TypeError('invalid recovery context')
        undo = _snapshot_model(kernel, plan, runner)
        if architecture_snapshot(uc) != pre['cpu_architecture']:
            raise RuntimeError('live CPU changed during recovery capture')
    except Exception as error:  # noqa: BLE001 - nothing was written yet
        return fail('owner_release_recovery_capture_failed', transaction_committed=False,
                    terminal=True, restoration_confirmed=False, error=str(error))
    owner, backing, manager = plan['owner'], plan['backing'], plan['manager']
    owner_id = plan['owner_thread_id']
    stage = 'model'
    try:
        # Mutex::Release source order (mutex.cpp:91-99): decrement lock_count first,
        # and only at 0 erase the held reference, run UpdatePriority, clear the
        # holding thread, then call the (empty) WakeupAllWaitingThreads and request
        # PrepareReschedule. No wake and no preemption of the Running current owner.
        backing.recursion = 0
        _checkpoint('model_clear_recursion')
        owner.held_mutexes.remove(backing)  # existing container, in place
        _checkpoint('model_release_owner_hold')
        # Thread::UpdatePriority over the now-empty held/pending set keeps the
        # owner's effective priority at its nominal value (mutex priority stays 63).
        manager.priorities[owner_id] = plan['owner_effective_after']
        _checkpoint('model_priority_unchanged')
        backing.holding_owner = None
        _checkpoint('model_clear_holding_owner')
        # Zero waiting threads => WakeupAllWaitingThreads performs zero iterations
        # (no Acquire/callback/RemoveWaitingThread/wake); the reschedule selects the
        # still-Running current owner. Nothing is written at this stage.
        _checkpoint('model_empty_wakeup_noop')
        stage = 'cpu_return'
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, plan['next_pc'])
        _checkpoint('cpu_return_write')
        actual_cpu = architecture_snapshot(uc)
        if actual_cpu != _cpu_expected(pre['cpu_architecture'], plan):
            raise RuntimeError('owner release CPU readback mismatch')
        _checkpoint('cpu_readback')
        stage = 'post_observe'
        post = boundary_snapshot(runner, uc, plan, 'post_owner_release_before_guest')
        checks = boundary_checks(pre, post, plan)
        if not all(value for key, value in checks.items() if key != 'stable_components'):
            raise RuntimeError('owner release boundary invariant failed: ' + str(checks))
        _checkpoint('post_observe')
        stage = 'record'
        record = _build_record(plan, pre, post, checks, actual_cpu)
        if len(runner.release_transactions) >= HISTORY_CAPACITY:
            raise RuntimeError('owner release evidence capacity exceeded')
        _checkpoint('record')
        runner.release_transactions.append(record)
        # Linearization point: AFTER the record append and BEFORE any guest
        # instruction, re-freeze the full CPU and boundary independently and
        # re-check every container identity. Only diagnostic record data may
        # differ from the verified post boundary.
        stage = 'linearization'
        final_cpu = architecture_snapshot(uc)
        if final_cpu != post['cpu_architecture']:
            raise RuntimeError('owner release post-record CPU changed')
        final_boundary = boundary_snapshot(runner, uc, plan, 'post_record_before_guest')
        if not _boundary_equal(post, final_boundary):
            raise RuntimeError('owner release post-record boundary changed')
        if not _containers_intact(manager, runner, undo):
            raise RuntimeError('owner release post-record container identity changed')
        _checkpoint('post_record_linearization')
        _register_observer(runner, record, plan, uc)
        record['history']['linearization'] = {
            'post_record_boundary_verified': True,
            'post_record_cpu_verified': True,
            'container_identities_verified': True,
            'record_appended_before_verification_withdrawable': True}
        return {'ok': True, 'kind': KIND, 'recorded': True, 'guest_resumed': False,
                'context_switched': False, 'selected_thread_id': owner_id,
                'history': record['history'], 'boundary_pre': pre, 'boundary_post': post,
                'boundary_checks': checks, 'transaction_committed': True}
    except Exception as error:  # noqa: BLE001 - unified rollback for every failure stage
        restore = _restore_model(kernel, plan, runner, undo)
        model_restored = bool(restore['model'])
        record_restored = bool(restore['records'])
        containers_restored = bool(restore['containers'])
        cpu_verified = False
        cpu_state = 'unknown'
        context_restore_attempted = False
        recovery_confirmed = False
        recovery_error = None
        recovery = None
        try:
            current_cpu = architecture_snapshot(uc)
        except Exception as snapshot_error:  # noqa: BLE001 - cannot attest the CPU
            current_cpu = None
            cpu_state = 'snapshot_unavailable'
            recovery_error = str(snapshot_error)
        if current_cpu is not None:
            if current_cpu == plan['trap_architecture']:
                cpu_verified = True
                cpu_state = 'verified_unchanged'
            else:
                cpu_state = 'restore_attempted'
                try:
                    try:
                        uc.context_restore(recovery_context)
                    finally:
                        context_restore_attempted = True
                        exclusive_boot.context_loaded(
                            manager, owner_id,
                            'owner release rollback context restore attempted; monitor clear unverified')
                    trap = plan['trap_architecture']
                    uc.cpr_write(15, 0, 13, 0, 3, 0, False, trap['tpidruro'])
                    uc.cpr_write(15, 0, 13, 0, 2, 0, False, trap['tpidrurw'])
                    uc.cpr_write(15, 0, 1, 0, 2, 0, False, trap['cpacr'])
                    uc.reg_write(arm.UC_ARM_REG_SPSR, trap['spsr'])
                    cpu_verified = architecture_snapshot(uc) == trap
                    cpu_state = 'verified_restored' if cpu_verified else 'readback_mismatch'
                except Exception as restore_error:  # noqa: BLE001 - CPU restore unconfirmed
                    cpu_verified = False
                    cpu_state = 'restore_failed'
                    recovery_error = str(restore_error)
        try:
            recovery = boundary_snapshot(runner, uc, plan, 'post_rollback_recovery')
            recovery_confirmed = _recovery_confirmed(pre, recovery, context_restore_attempted)
        except Exception as boundary_error:  # noqa: BLE001 - recovery boundary unavailable
            recovery_confirmed = False
            recovery_error = recovery_error or str(boundary_error)
        restored = (model_restored and record_restored and containers_restored
                    and cpu_verified and recovery_confirmed)
        return fail('owner_release_transaction_rolled_back' if restored
                    else 'owner_release_transaction_rollback_failed',
                    stage=stage, error=str(error), terminal=True,
                    restoration_confirmed=restored,
                    transaction_committed=False if restored else None,
                    model_restored=model_restored, cpu_restored=cpu_verified,
                    records_restored=record_restored, containers_restored=containers_restored,
                    cpu_state=cpu_state, recovery_confirmed=recovery_confirmed,
                    recovery_error=recovery_error,
                    context_restore_attempted=context_restore_attempted,
                    exclusive_monitor_clear_verified=False,
                    boundary_pre=pre, boundary_post_after_rollback=recovery)
