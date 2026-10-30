"""Deferred zero-ready WaitSynchronizationN block with real Ready-main context restore.

Private to tests/integration calls: ``request`` must run inside the real ARM SVC 0x25
code hook (it only validates and stops the engine), and ``apply_transition`` must run
outside ``emu_start``.  Nothing here is wired to the production CLI/Runner dispatch.

The transaction blocks the current child on three distinct, all-unsignaled event
backings, publishes one plural ``GroupEventWaitState`` per backing (same instance,
real member indices), restores the *actual* sealed Ready-main context (the context
staged at main's own SVC14 return, not a creation archive), switches the schedule to
main and consumes (deactivates) the Ready binding.  No SVC Result/out index is
written, no event is consumed, no timer is scheduled, no wake is implemented, and no
guest instruction runs inside the transaction.
"""
from __future__ import annotations

import copy
import hashlib
import json
from collections import Counter, deque
from weakref import WeakKeyDictionary

from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcContext

import event_wait_retention
import exclusive_boot
import notification_boot
import ready_context_binding
import thread_boot
import threading_3ds
import wait_n_block_3ds
import wait_n_block_record as record_bound

KIND = 'wait_n_block_zero_ready'
RECORD_SCHEMA = record_bound.RECORD_SCHEMA
TRAP_RAW = wait_n_block_3ds.TRAP_RAW
HISTORY_CAPACITY = 8
OBSERVER_CAPACITY = 2
_MANAGER_CONTAINERS = ('priorities', 'nominal_priorities', 'status', 'waits', 'backing_waiters',
                       'contexts', 'threads', 'exclusive')
_CONSERVED_KEYS = ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                   'resource_backing_sha256', 'physical_pool_sha256', 'mutex_registry_sha256',
                   'tid_allocator')


def architecture_snapshot(uc):
    """Full ARM11/VFPv2 projection plus SPSR, every read taken live from this UC."""
    record = thread_boot.snapshot(uc)
    record['spsr'] = uc.reg_read(arm.UC_ARM_REG_SPSR)
    return record


def _sha(data):
    return hashlib.sha256(bytes(data)).hexdigest()


def _plain(value):
    return ready_context_binding._plain(value)


def request(runner, uc, pc, raw, mode, size):
    """Validate the real SVC 0x25 trap and defer the transaction; never mutate the model."""
    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'guest_resumed': False, 'terminal': False, **extra}

    if getattr(runner, '_pending_wait_n_block', None) is not None:
        return no('wait_n_block_request_pending')
    kernel = getattr(runner, 'kernel', None)
    if kernel is None or not isinstance(uc, Uc):
        return no('missing_kernel')
    if mode != 'arm' or size != 4 or raw != TRAP_RAW:
        return no('unsupported_instruction')
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != pc or bytes(uc.mem_read(pc, 4)) != raw
                or uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20):
            return no('invalid_live_trap')
    except Exception as error:  # noqa: BLE001 - an unreadable trap is a refusal
        return no('invalid_live_trap', error=str(error))
    checked = wait_n_block_3ds.prepare(runner, uc)
    if not checked.get('ok'):
        return no(checked.get('reason', 'wait_n_block_prepare_failed'))
    plan = checked['plan']
    if plan.trap_pc != pc:
        return no('invalid_live_trap')
    runner._pending_wait_n_block = {'kind': KIND, 'plan': plan, 'uc': uc, 'pc': pc,
                                    'raw': raw.hex()}
    uc.emu_stop()
    return {'ok': True, 'kind': KIND, 'guest_resumed': False}


def _snapshot_state(runner, uc, plan):
    """Capture live containers/observations AND their contents for identity-preserving undo."""
    kernel = runner.kernel
    manager = kernel.thread_manager
    containers = {}
    for name in _MANAGER_CONTAINERS:
        container = getattr(manager, name)
        containers[name] = (container, dict(container))
    inner = {}
    for backing, waiters in manager.backing_waiters.items():
        inner[id(backing)] = (backing, waiters, dict(waiters))
    transitions = manager.wait_transitions
    candidates = {tid: (value, list(value))
                  for tid, value in manager.call_candidates_by_thread.items()}
    caller_events = {tid: (value, list(value))
                     for tid, value in manager.caller_events_by_thread.items()}
    scope = runner.watch_scope
    events = runner.events
    call_candidates = runner.call_candidates
    records = getattr(runner, 'wait_n_block_transactions', None)
    return {
        'containers': containers, 'inner': inner,
        'wait_transitions': (transitions, list(transitions)),
        'candidates': candidates, 'caller_events': caller_events,
        'scope': {'active': (scope.active, list(scope.active)),
                  'owner_thread_id': scope.owner_thread_id,
                  'created': scope.created, 'retired': scope.retired,
                  'max_active': scope.max_active,
                  'close_reasons': Counter(scope.close_reasons),
                  'deferred_after': dict(scope.deferred_after),
                  'flags': [(watch, watch.get('closed'), watch.get('closed_reason'))
                            for watch in scope.active]},
        'events': (events, list(events)),
        'call_candidates': (call_candidates, list(call_candidates)),
        'records': (records, None if records is None else list(records)),
        'current_id': manager.current_id, 'thread_state': kernel.thread_state,
        'exclusive_generation': manager.exclusive_generation,
        'exclusive_pending': manager.exclusive_pending,
        'binding': ready_context_binding.checkpoint(manager),
        'retentions': {id(backing): event_wait_retention.count(backing)
                       for backing in plan.backings},
    }


def _restore_state(runner, plan, undo):
    kernel = runner.kernel
    manager = kernel.thread_manager
    try:
        for name in _MANAGER_CONTAINERS:
            container, contents = undo['containers'][name]
            if getattr(manager, name) is not container:
                setattr(manager, name, container)
            container.clear()
            container.update(contents)
        for backing, waiters, contents in undo['inner'].values():
            if manager.backing_waiters.get(backing) is not waiters:
                manager.backing_waiters[backing] = waiters
            waiters.clear()
            waiters.update(contents)
        transitions, transition_contents = undo['wait_transitions']
        if manager.wait_transitions is not transitions:
            manager.wait_transitions = transitions
        transitions[:] = transition_contents
        for tid, (value, contents) in undo['candidates'].items():
            if manager.call_candidates_by_thread.get(tid) is not value:
                manager.call_candidates_by_thread[tid] = value
            value[:] = contents
        for tid in list(manager.call_candidates_by_thread):
            if tid not in undo['candidates']:
                del manager.call_candidates_by_thread[tid]
        for tid, (value, contents) in undo['caller_events'].items():
            if manager.caller_events_by_thread.get(tid) is not value:
                manager.caller_events_by_thread[tid] = value
            value[:] = contents
        for tid in list(manager.caller_events_by_thread):
            if tid not in undo['caller_events']:
                del manager.caller_events_by_thread[tid]
        scope = runner.watch_scope
        active, active_contents = undo['scope']['active']
        if scope.active is not active:
            scope.active = active
        active[:] = active_contents
        scope.owner_thread_id = undo['scope']['owner_thread_id']
        scope.created = undo['scope']['created']
        scope.retired = undo['scope']['retired']
        scope.max_active = undo['scope']['max_active']
        scope.close_reasons = Counter(undo['scope']['close_reasons'])
        scope.deferred_after = dict(undo['scope']['deferred_after'])
        for watch, closed, reason in undo['scope']['flags']:
            watch['closed'] = closed
            watch['closed_reason'] = reason
        events, event_contents = undo['events']
        events.clear()
        events.extend(event_contents)
        call_candidates, candidate_contents = undo['call_candidates']
        if runner.call_candidates is not call_candidates:
            runner.call_candidates = call_candidates
        call_candidates.clear()
        call_candidates.extend(candidate_contents)
        records, record_contents = undo['records']
        if records is None:
            if hasattr(runner, 'wait_n_block_transactions'):
                del runner.wait_n_block_transactions
        else:
            if getattr(runner, 'wait_n_block_transactions', None) is not records:
                runner.wait_n_block_transactions = records
            records.clear()
            records.extend(record_contents)
        manager.current_id = undo['current_id']
        kernel.thread_state = undo['thread_state']
        manager.exclusive_generation = undo['exclusive_generation']
        manager.exclusive_pending = undo['exclusive_pending']
        for backing, count in ((b, undo['retentions'][id(b)]) for b in plan.backings):
            event_wait_retention.restore(backing, count)
        ready_context_binding.rollback(undo['binding'])
    except Exception:  # noqa: BLE001 - restoration cannot be attested
        return False
    checks = {
        'containers': all(getattr(manager, name) is undo['containers'][name][0]
                          and getattr(manager, name) == undo['containers'][name][1]
                          for name in _MANAGER_CONTAINERS),
        'inner': all(manager.backing_waiters.get(backing) is waiters and waiters == contents
                     for backing, waiters, contents in undo['inner'].values()),
        'records': (undo['records'][0] is None
                    or (getattr(runner, 'wait_n_block_transactions', None) is undo['records'][0]
                        and runner.wait_n_block_transactions == undo['records'][1])),
        'observations': (runner.watch_scope.active is undo['scope']['active'][0]
                         and runner.watch_scope.active == undo['scope']['active'][1]
                         and runner.watch_scope.owner_thread_id == undo['scope']['owner_thread_id']
                         and all(watch.get('closed') == closed and watch.get('closed_reason') == reason
                                 for watch, closed, reason in undo['scope']['flags'])
                         and list(runner.events) == undo['events'][1]
                         and runner.call_candidates is undo['call_candidates'][0]
                         and list(runner.call_candidates) == undo['call_candidates'][1]),
        'scheduler': (manager.current_id == undo['current_id']
                      and kernel.thread_state is undo['thread_state']
                      and manager.exclusive_generation == undo['exclusive_generation']
                      and manager.exclusive_pending == undo['exclusive_pending']),
        'binding': ready_context_binding.checkpoint(manager) == undo['binding'],
        'retentions': all(event_wait_retention.count(b) == undo['retentions'][id(b)]
                          for b in plan.backings),
        'transitions': (manager.wait_transitions is undo['wait_transitions'][0]
                        and manager.wait_transitions == undo['wait_transitions'][1]),
    }
    return all(checks.values())


def _sm_record(registry):
    if registry is None:
        return None
    record = registry.as_record()
    return {'sha256': _sha(json.dumps(record, sort_keys=True).encode()),
            'policy': record.get('policy'), 'records': [
                {'pid': item.get('pid'), 'notification_enabled': item.get('notification_enabled'),
                 'queue_count': item.get('queue_count'), 'subscribed_count': item.get('subscribed_count'),
                 'notification_semaphore': {key: (item.get('notification_semaphore') or {}).get(key)
                                            for key in ('object_id', 'count', 'maximum_count',
                                                        'signalled', 'service_owned', 'guest_refs')}}
                for item in record.get('records') or ()]}


def _mutex_record(backing):
    if backing is None:
        return None
    return {'identity': id(backing),
            'holding_owner': (backing.holding_owner.thread_id
                              if backing.holding_owner is not None else None),
            'recursion': backing.recursion, 'priority': backing.priority,
            'guest_refs': backing.guest_refs, 'destroyed': backing.destroyed}


def _peer_record(runner, uc, manager, plan):
    peers = {}
    for tid, thread in manager.threads.items():
        full_masks = (thread is plan.thread or thread is manager.primary
                      or thread.thread_id in manager.waits)
        peers[str(tid)] = {
            'thread_identity': id(thread),
            'priority': manager.priorities[tid], 'nominal_priority': manager.nominal_priorities[tid],
            'tls_opaque_sha256': _sha(uc.mem_read(thread.slot_base, thread.slot_size)),
            'guest_known_mask_hex': (bytes(thread.initialized).hex() if full_masks else None),
            'guest_known_mask_sha256': _sha(bytes(thread.initialized)),
            'kernel_known_mask_hex': (bytes(thread.kernel_written).hex() if full_masks else None),
            'kernel_known_mask_sha256': _sha(bytes(thread.kernel_written)),
            'held_identities': sorted(id(item) for item in thread.held_mutexes),
            'pending_identities': sorted(id(item) for item in thread.pending_mutexes),
        }
    return peers


def boundary_snapshot(runner, uc, plan):
    """Bounded, cycle-free live boundary; only primitives, ids and hashes."""
    kernel = runner.kernel
    manager = kernel.thread_manager
    child, main = plan.thread, manager.primary
    shared = notification_boot.conserved_state(runner, uc)
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    application = backend.application if backend is not None else None
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    semaphore = None
    if registry is not None and kernel.process_identity is not None:
        record = registry.records.get(kernel.process_identity.pid)
        semaphore = record.semaphore if record is not None else None
    handles = kernel.handles
    scope = runner.watch_scope
    return {
        'stable': {
            'conserved': {key: shared.get(key) for key in _CONSERVED_KEYS},
            'event_registry': copy.deepcopy(kernel.event_registry.as_record()) if kernel.event_registry else None,
            'event_registry_next_id': kernel.event_registry.next_object_id if kernel.event_registry else None,
            'apt_application': copy.deepcopy(application.as_record()) if application is not None else None,
            'apt_event_identities': ([id(application.notification_event), id(application.parameter_event)]
                                     if application is not None else None),
            'handles': {'created': handles.created, 'closed': handles.closed,
                        'open': handles.open_count, 'next_handle': handles._next_handle,
                        'objects': [{'handle': key, 'type': type(ref).__name__, 'identity': id(ref),
                                     'closed': ref.closed,
                                     'backing_identity': (id(ref.backing)
                                                          if getattr(ref, 'backing', None) is not None else None)}
                                    for key, ref in sorted(handles.objects.items())]},
            'sm_registry': _sm_record(registry),
            'sm_semaphore_identity': id(semaphore) if semaphore is not None else None,
            'peers': _peer_record(runner, uc, manager, plan),
            'guest_memory': {'thread_tls_sha256': {str(tid): _sha(uc.mem_read(thread.slot_base,
                                                                             thread.slot_size))
                                                   for tid, thread in manager.threads.items()},
                             'child_slot_sha256': _sha(uc.mem_read(child.slot_base, child.slot_size)),
                             'main_slot_sha256': _sha(uc.mem_read(main.slot_base, main.slot_size))},
            'archives': {str(tid): _sha(context) for tid, context in
                         manager.creation_context_archives_by_child.items()},
            'mutex': _mutex_record(backend.lock if backend is not None else None),
        },
        'scheduler': {
            'current_id': manager.current_id,
            'kernel_thread_id': kernel.thread_state.thread_id,
            'kernel_thread_identity': id(kernel.thread_state),
            'status': dict(manager.status),
            'priorities': dict(manager.priorities),
            'nominal_priorities': dict(manager.nominal_priorities),
            'waits': {str(tid): getattr(wait, 'wait_kind', 'single_backing')
                      for tid, wait in manager.waits.items()},
            'contexts': {str(tid): id(context) for tid, context in manager.contexts.items()},
            'context_sha': {str(tid): _sha(context) for tid, context in manager.contexts.items()
                            if context is not None},
            'memberships': {f'{id(backing)}:{tid}': threading_3ds.wait_member_index(wait, backing)
                            for backing, waiters in manager.backing_waiters.items()
                            for tid, wait in waiters.items()},
            'retentions': {str(index): event_wait_retention.count(backing)
                           for index, backing in enumerate(plan.backings)},
            'binding': ({'present': True, 'epoch': plan.binding.epoch}
                        if ready_context_binding.lookup(kernel, uc, manager, main).get('ok')
                        else {'present': False, 'epoch': None}),
            'candidate_threads': sorted(manager.call_candidates_by_thread),
        },
        'observations': {
            'records': len(getattr(runner, 'wait_n_block_transactions', ())),
            'handled_svcs': len(runner.handled_svcs),
            'count': runner.count,
            'events': len(runner.events),
            'call_candidates': list(runner.call_candidates),
            'watch_owner': scope.owner_thread_id,
            'watch_active': len(scope.active),
            'watch_created': scope.created,
            'watch_retired': scope.retired,
            'watch_close_reasons': dict(scope.close_reasons),
            'exclusive_generation': manager.exclusive_generation,
            'exclusive_thread': manager.exclusive.get('thread_id'),
            'exclusive_trusted': manager.exclusive.get('trusted'),
            'exclusive_reason': manager.exclusive.get('reason'),
        },
        'cpu_architecture': architecture_snapshot(uc),
    }


def _memberships(plan, state):
    return {f'{id(backing)}:{plan.thread.thread_id}': index
            for index, backing in enumerate(plan.backings)}


def boundary_checks(pre, post, plan, state):
    manager = plan.manager
    child = plan.thread
    child_id, main_id = child.thread_id, manager.primary.thread_id
    components = {key: pre['stable'][key] == post['stable'][key] for key in pre['stable']}
    a, z = pre['scheduler'], post['scheduler']
    expected = copy.deepcopy(a)
    expected['current_id'] = main_id
    expected['kernel_thread_id'] = main_id
    expected['kernel_thread_identity'] = id(manager.primary)
    expected['status'][child_id] = 'WaitSynchAny'
    expected['status'][main_id] = 'Running'
    expected['waits'][str(child_id)] = 'wait_n_multi_event'
    expected['contexts'][str(child_id)] = id(state.context)
    expected['context_sha'][str(child_id)] = _sha(state.context)
    expected['memberships'] = {**a['memberships'], **_memberships(plan, state)}
    expected['retentions'] = {str(index): 1 for index in range(len(plan.backings))}
    expected['binding'] = {'present': False, 'epoch': None}
    expected['candidate_threads'] = sorted(set(a['candidate_threads']) | {child_id})
    observations = pre['observations']
    expected_observations = copy.deepcopy(observations)
    expected_observations['watch_owner'] = main_id
    expected_observations['watch_active'] = 0
    expected_observations['exclusive_generation'] = observations['exclusive_generation'] + 1
    expected_observations['exclusive_thread'] = main_id
    expected_observations['exclusive_trusted'] = False
    expected_observations['exclusive_reason'] = (
        'wait_n block ready main restore attempted; monitor clear unverified')
    expected_observations['call_candidates'] = list(manager.call_candidates_by_thread.get(main_id, []))
    return {
        'stable_components': components,
        'stable_fields_equal': all(components.values()),
        'preconditions': (
            a['current_id'] == child_id and a['kernel_thread_id'] == child_id
            and a['kernel_thread_identity'] == id(child)
            and a['status'][child_id] == 'Running' and a['status'][main_id] == 'Ready'
            and str(child_id) not in a['waits']
            and all(kind == 'single_backing' for kind in a['waits'].values())
            and all(index is None or index == 0 for index in a['memberships'].values())
            and str(child_id) not in {key.rsplit(':', 1)[1] for key in a['memberships']}
            and a['retentions'] == {str(index): 0 for index in range(len(plan.backings))}
            and a['binding'] == {'present': True, 'epoch': plan.binding.epoch}),
        'scheduler_exact_block_delta': z == expected,
        'observations_exact_delta': post['observations'] == expected_observations,
        'child_context_is_transaction_saved': z['contexts'][str(child_id)] == id(state.context),
        'main_context_identity_unchanged': (post['scheduler']['contexts'][str(main_id)]
                                            == pre['scheduler']['contexts'][str(main_id)]),
        'main_ready_binding_consumed': z['binding'] == {'present': False, 'epoch': None},
        'hierarchy_exact': post['scheduler']['memberships'] == {**a['memberships'],
                                                                 **_memberships(plan, state)},
    }


def _record(plan, state, binding_record, pre, post, checks):
    child, main = plan.thread, plan.manager.primary
    return {
        'kind': KIND,
        'record_schema': RECORD_SCHEMA,
        'handles': list(plan.handles),
        'members': [{'member_index': index, 'handle': plan.handles[index],
                     'ref_type': plan.refs[index].type,
                     'backing': plan.backings[index].as_record(),
                     'retained': event_wait_retention.count(plan.backings[index])}
                    for index in range(len(plan.backings))],
        'group_wait_published': True,
        'group_wait_identity': id(state),
        'child': {'thread_id': child.thread_id, 'trap_pc': plan.trap_pc,
                  'deferred_resume_pc': plan.deferred_resume_pc,
                  'trap_architecture': copy.deepcopy(pre['cpu_architecture']),
                  'blocked_context_sha256': _sha(state.context),
                  'blocked_context_bytes': len(bytes(state.context)),
                  'saved_r0': state.context.reg_read(arm.UC_ARM_REG_R0),
                  'saved_pc': state.context.reg_read(arm.UC_ARM_REG_PC)},
        'ready_main': {'thread_id': main.thread_id,
                       'origin': 'apt_mutex_release_transfer',
                       'origin_epoch': plan.binding.epoch,
                       'origin_record': copy.deepcopy(binding_record),
                       'restored_architecture_is_binding': post['cpu_architecture'] == _plain(plan.binding.architecture),
                       'restored_architecture': copy.deepcopy(post['cpu_architecture']),
                       'creation_archive_pc': (None if not plan.manager.creation_context_archives_by_child
                                                else plan.manager.creation_context_archives_by_child
                                                [child.thread_id].reg_read(arm.UC_ARM_REG_PC))},
        'source_policy': wait_n_block_3ds.SOURCE_POLICY,
        'wake_policy': wait_n_block_3ds.WAKE_POLICY,
        'result_ready': False, 'svc_complete': False, 'timer_scheduled': False,
        'wake_implemented': False, 'guest_resumed_at_commit': False,
        'child_out_index_written': False, 'events_consumed': False,
        'pending_consumed': False, 'handles_allocated': 0, 'quota_changed': False, 'clock_advanced': False,
        'exclusive_monitor_clear_verified': False,
        'boundary_pre': pre, 'boundary_post': post,
        'boundary_checks': checks,
        'observers': [{'thread_id': main.thread_id,
                       'expected_initial_pc': _plain(plan.binding.architecture)['gpr']['pc'],
                       'instructions': [], 'same_owner_verified': False,
                       'native_guest_executed_by_owner': False,
                       'native_execution_witness': 'not_witnessed',
                       'binding': 'strong live main ThreadState + ThreadManager + this UC + live TPIDRURO'}],
    }


def _recovery_confirmed(pre, recovery, exclusive_delta):
    components = {}
    for key in pre['stable']:
        components[key] = pre['stable'][key] == recovery['stable'][key]
    observations = {}
    for key in pre['observations']:
        if key in ('exclusive_generation', 'exclusive_thread', 'exclusive_trusted',
                   'exclusive_reason') and exclusive_delta:
            observations[key] = True
        else:
            observations[key] = pre['observations'][key] == recovery['observations'][key]
    if exclusive_delta:
        observations['exclusive_guard_bumped'] = (
            recovery['observations']['exclusive_trusted'] is False
            and recovery['observations']['exclusive_generation']
            == pre['observations']['exclusive_generation'] + 1)
    return (all(components.values()) and all(observations.values())
            and pre['scheduler'] == recovery['scheduler']
            and pre['cpu_architecture'] == recovery['cpu_architecture'])


def _restore_cpu(uc, manager, plan, recovery, pre):
    """Restore the original child trap CPU and independently verify it; never guess."""
    if architecture_snapshot(uc) == pre['cpu_architecture']:
        return True, 'verified_unchanged', False, None
    attempted = False
    try:
        try:
            uc.context_restore(recovery)
        finally:
            attempted = True
            _force_unknown_guard(manager, plan.thread.thread_id,
                                 'wait_n block rollback context restore attempted; monitor clear unverified')
        trap = pre['cpu_architecture']
        uc.cpr_write(15, 0, 13, 0, 3, 0, False, trap['tpidruro'])
        uc.cpr_write(15, 0, 13, 0, 2, 0, False, trap['tpidrurw'])
        uc.cpr_write(15, 0, 1, 0, 2, 0, False, trap['cpacr'])
        uc.reg_write(arm.UC_ARM_REG_SPSR, trap['spsr'])
        return architecture_snapshot(uc) == trap, ('verified_restored' if architecture_snapshot(uc) == trap
                                                   else 'readback_mismatch'), attempted, None
    except Exception as restore_error:  # noqa: BLE001 - CPU restore unconfirmed
        return False, 'restore_failed', attempted, str(restore_error)


def _force_unknown_guard(manager, thread_id, reason):
    """Force the conservative unknown guard in the ORIGINAL exclusive container."""
    manager.exclusive_generation += 1
    guard = manager.exclusive
    guard.clear()
    guard.update({'thread_id': thread_id, 'generation': manager.exclusive_generation,
                  'trusted': False, 'reason': reason,
                  'backend_monitor_clear_verified': False})
    manager.exclusive_pending = None
    return guard


_BINDINGS = WeakKeyDictionary()


def _register_observer(runner, record, plan, uc):
    bindings = _BINDINGS.setdefault(runner, [])
    if len(bindings) >= OBSERVER_CAPACITY:
        raise RuntimeError('wait_n block observer registry capacity exceeded')
    main = plan.manager.primary
    arch = _plain(plan.binding.architecture)
    expected_pc = arch['gpr']['pc']
    bindings.append({'record': record, 'uc': uc, 'kernel': runner.kernel,
                     'manager': plan.manager, 'main': main,
                     'slot_base': main.slot_base, 'slot_index': main.slot_index,
                     'slot_size': main.slot_size, 'tls': main.slot_base,
                     'expected_pc': expected_pc, 'expected_mode': 'arm', 'size': 4,
                     'expected_raw': bytes(uc.mem_read(expected_pc, 4)),
                     'closed': False})


def binding_count(runner):
    try:
        return sum(1 for binding in _BINDINGS.get(runner, ()) if not binding['closed'])
    except TypeError:
        return 0


def _observer_projected_bytes(record, observer, instructions):
    """Prospective serialized size if ``instructions`` were appended; never mutates net."""
    original = observer['instructions']
    observer['instructions'] = instructions
    try:
        return record_bound.record_bytes(record)
    finally:
        observer['instructions'] = original


def _observer_capacity_stop(runner, binding, record, observer, stage, projected):
    """Post-commit growth refusal: committedTrue, record stays bounded and incomplete."""
    binding['closed'] = True
    detail = record_bound.observer_refusal(
        stage=stage, latched_bytes=record_bound.record_bytes(record),
        projected_bytes=projected)
    observer['capacity_refusal'] = detail
    observer['native_guest_executed_by_owner'] = False
    observer['native_execution_witness'] = 'incomplete_not_witnessed'
    runner.stop('wait_n_block_observer_record_capacity',
                {'terminal': True, 'transaction_committed': True,
                 'guest_continued': False, 'capacity_refusal': dict(detail)})


def observe(runner, uc, pc, size):
    """Strong-identity native observation of the resumed main thread (post-commit).

    The binding freezes the actual Kernel/ThreadManager/main ThreadState/UC, the TLS
    slot geometry, TPIDRURO, and the expected first instruction bytes.  Any identity
    loss (including a same-object slot+CP15 rewrite, a foreign/other current thread,
    or a missing kernel) is a real post-commit stop with transaction_committed=True;
    no rollback is invented and the guest does not continue.
    """
    bindings = _BINDINGS.get(runner)
    if not bindings:
        return
    kernel = runner.kernel
    manager = kernel.thread_manager if kernel is not None else None
    for binding in bindings:
        if binding['closed']:
            continue
        record = binding['record']
        if all(item is not record for item in getattr(runner, 'wait_n_block_transactions', ())):
            binding['closed'] = True
            continue
        observer = record['observers'][0]
        try:
            if kernel is None or binding['kernel'] is not kernel:
                raise RuntimeError('kernel_identity_lost')
            if manager is None:
                raise RuntimeError('manager_identity_lost')
            if binding['uc'] is not uc or binding['manager'] is not manager:
                raise RuntimeError('uc_or_manager_identity_changed')
            main = binding['main']
            if (kernel.thread_state is not main or not manager.owns(main)
                    or manager.current_id != main.thread_id):
                raise RuntimeError('main_not_current')
            if (main.slot_base != binding['slot_base'] or main.slot_index != binding['slot_index']
                    or main.slot_size != binding['slot_size']):
                raise RuntimeError('main_slot_geometry_changed')
            live_tpidruro = uc.cpr_read(15, 0, 13, 0, 3, 0, False)
            if live_tpidruro != binding['tls']:
                raise RuntimeError('live_tpidruro_mismatch')
            mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
            instructions = observer['instructions']
            if not instructions:
                if (pc != binding['expected_pc'] or mode != binding['expected_mode']
                        or size != binding['size']):
                    raise RuntimeError('next_hook_pc_or_mode_mismatch')
                if bytes(uc.mem_read(pc, size)) != binding['expected_raw']:
                    raise RuntimeError('expected_instruction_bytes_changed')
                before = thread_boot.snapshot(uc)
                frozen_lr = before['gpr']['lr']
                entry = {'pc': pc, 'raw_hex': binding['expected_raw'].hex(),
                         'thread_id': main.thread_id, 'mode': mode, 'size': size,
                         'hook_count': runner.count, 'before': before,
                         'frozen_lr': frozen_lr,
                         'frozen_next_pc': frozen_lr & 0xFFFFFFFE,
                         'frozen_next_mode': 'thumb' if frozen_lr & 1 else 'arm',
                         'owner_verified': True}
                # The record is already committed; a hook append that would cross
                # the 64KiB bound must be refused prospectively, BEFORE it grows
                # the record, and never turned into a rollback or a native witness.
                projected = _observer_projected_bytes(record, observer, [entry])
                if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
                    _observer_capacity_stop(runner, binding, record, observer,
                                            'first_hook', projected)
                    return
                instructions.append(entry)
            elif len(instructions) == 1 and 'next_readback' not in instructions[-1]:
                if pc == instructions[0]['pc'] and runner.count == instructions[0]['hook_count']:
                    # A second observer hook fired for the SAME instruction (the
                    # production hook and a test hook can both be installed).  It
                    # is not the next instruction and proves nothing new.
                    return
                # BX LR does not modify LR: the expected target/mode is frozen
                # from the FIRST hook's real before-snapshot.  Using the post
                # readback LR here would let a self-consistent wrong return state
                # (LR rewritten together with PC) masquerade as the BX witness.
                frozen_lr = instructions[0].get('frozen_lr')
                if frozen_lr is None:
                    raise RuntimeError('first_hook_frozen_lr_missing')
                readback = thread_boot.snapshot(uc)
                if readback['gpr']['lr'] != frozen_lr:
                    raise RuntimeError('second_hook_lr_changed')
                expected_pc = frozen_lr & 0xFFFFFFFE
                expected_mode = 'thumb' if frozen_lr & 1 else 'arm'
                if pc != expected_pc or mode != expected_mode:
                    raise RuntimeError('second_hook_lr_target_or_mode_mismatch')
                if readback['tpidruro'] != binding['tls']:
                    raise RuntimeError('second_hook_tpidruro_mismatch')
                if runner.count <= instructions[0]['hook_count']:
                    raise RuntimeError('hook_counter_not_increasing')
                patch = {'next_readback': readback, 'next_pc': pc, 'next_mode': mode}
                entry = {'pc': pc, 'raw_hex': bytes(uc.mem_read(pc, size)).hex(),
                         'thread_id': main.thread_id, 'mode': mode, 'size': size,
                         'hook_count': runner.count, 'before': readback,
                         'owner_verified': True}
                candidate = copy.deepcopy(instructions)
                candidate[-1].update(patch)
                candidate.append(entry)
                projected = _observer_projected_bytes(record, observer, candidate)
                if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
                    _observer_capacity_stop(runner, binding, record, observer,
                                            'second_hook', projected)
                    return
                instructions[-1].update(patch)
                instructions.append(entry)
                binding['closed'] = True
            observer['same_owner_verified'] = True
            witnessed = bool(instructions) and 'next_readback' in instructions[0]
            observer['native_guest_executed_by_owner'] = witnessed
            observer['native_execution_witness'] = ('next_readback_confirmed' if witnessed
                                                    else 'incomplete_not_witnessed')
        except Exception as error:  # noqa: BLE001 - committed transaction; never invent evidence
            # Post-commit metadata only: the text is a JSON BYTE-bounded budget
            # (<= 400 B incl. quotes/escapes, never a bare str(error)) and the
            # append is checked prospectively against the 64KiB cap.  The witness
            # stays incomplete; no native proof and no rollback claim is added.
            binding['closed'] = True
            observer['native_execution_witness'] = 'incomplete_not_witnessed'
            text = record_bound.bounded_error(error)
            recorded = record_bound.error_metadata_fits(record, text)
            if recorded:
                observer['identity_failure'] = text
            runner.stop('wait_n_block_observer_identity_mismatch',
                        {'terminal': True, 'transaction_committed': True, 'error': text,
                         'identity_failure_recorded': recorded, 'guest_continued': False})
            return


def apply_transition(runner, uc):
    """Stopped-engine transaction: validate, block child, restore main, consume, or roll back."""
    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND, 'guest_resumed': False,
                'terminal': True, **extra}

    pending = getattr(runner, '_pending_wait_n_block', None)
    runner._pending_wait_n_block = None
    if (not isinstance(pending, dict) or pending.get('kind') != KIND
            or pending.get('uc') is not uc or pending.get('raw') != TRAP_RAW.hex()):
        return fail('invalid_wait_n_block_plan', transaction_committed=False)
    kernel = runner.kernel
    plan = pending['plan']
    try:
        fresh = wait_n_block_3ds.prepare(runner, uc)
    except Exception:  # noqa: BLE001 - malformed live graph is a refusal
        fresh = {'ok': False}
    if not fresh.get('ok'):
        return fail('stale_plan', transaction_committed=False, detail=fresh.get('reason'))
    new = fresh['plan']
    if (not isinstance(new, wait_n_block_3ds.WaitNBlockPlan)
            or not isinstance(plan, wait_n_block_3ds.WaitNBlockPlan)):
        return fail('stale_plan', transaction_committed=False)
    same = (new.thread is plan.thread and new.binding is plan.binding
            and new.backings == plan.backings and new.refs == plan.refs
            and all(a is b for a, b in zip(new.backings, plan.backings, strict=True))
            and all(a is b for a, b in zip(new.refs, plan.refs, strict=True))
            and new.handles == plan.handles and new.address == plan.address
            and new.trap_pc == plan.trap_pc and new.binding.epoch == plan.binding.epoch
            and new.trap_architecture == plan.trap_architecture)
    if not same or plan.manager is not kernel.thread_manager:
        return fail('stale_plan', transaction_committed=False)
    try:
        live = architecture_snapshot(uc)
        if (live != plan.trap_architecture or uc.reg_read(arm.UC_ARM_REG_PC) != plan.trap_pc
                or uc.reg_read(arm.UC_ARM_REG_R0) != 0xFFFFFFFF
                or uc.reg_read(arm.UC_ARM_REG_R4) != 0xFFFFFFFF
                or bytes(uc.mem_read(plan.trap_pc, 4)) != TRAP_RAW):
            return fail('invalid_live_trap', transaction_committed=False)
    except Exception as error:  # noqa: BLE001
        return fail('invalid_live_trap', transaction_committed=False, error=str(error))
    try:
        pre = boundary_snapshot(runner, uc, plan)
    except Exception as error:  # noqa: BLE001 - observation precedes any model/CPU write
        return fail('wait_n_block_precommit_observation_failed', transaction_committed=False,
                    terminal=True, error=str(error))
    manager = kernel.thread_manager
    if manager is None:
        return fail('missing_thread_manager', transaction_committed=False)
    main = manager.primary
    binding = plan.binding
    try:
        recovery = uc.context_save()
        blocked_context = uc.context_save()
        if not isinstance(recovery, UcContext) or not isinstance(blocked_context, UcContext):
            raise TypeError('invalid saved context')
        undo = _snapshot_state(runner, uc, plan)
        if architecture_snapshot(uc) != pre['cpu_architecture']:
            raise RuntimeError('live CPU changed during recovery capture')
    except Exception as error:  # noqa: BLE001 - nothing was written yet
        return fail('wait_n_block_recovery_capture_failed', transaction_committed=False,
                    restoration_confirmed=False, error=str(error))
    state = wait_n_block_3ds.GroupEventWaitState(
        plan.thread, plan.refs, plan.backings, plan.handles, blocked_context, plan.trap_pc)
    ready_load_attempted = False
    stage = 'save_context'
    try:
        if (architecture_snapshot(uc) != plan.trap_architecture
                or architecture_snapshot(uc) != pre['cpu_architecture']):
            raise RuntimeError('transaction-saved child context is not the live trap')
        _checkpoint('save_context')
        stage = 'retain'
        for backing in plan.backings:
            event_wait_retention.retain(backing)
        _checkpoint('retain')
        stage = 'members'
        for backing in plan.backings:
            if manager.backing_waiters.get(backing, {}).get(plan.thread.thread_id) is not None:
                raise RuntimeError('child already waits on a backing')
        manager.contexts[plan.thread.thread_id] = blocked_context
        manager.waits[plan.thread.thread_id] = state
        for index, backing in enumerate(plan.backings):
            manager.backing_waiters.setdefault(backing, {})[plan.thread.thread_id] = state
            if state.member_index(backing) != index:
                raise RuntimeError('member index mismatch')
            _checkpoint('member_' + str(index))
        state.published = True
        _checkpoint('members')
        stage = 'ready_restore'
        ready_load_attempted = True
        try:
            uc.context_restore(binding.context)
        finally:
            exclusive_boot.context_loaded(
                manager, main.thread_id,
                'wait_n block ready main restore attempted; monitor clear unverified')
        _checkpoint('ready_restore')
        stage = 'cpr'
        arch = binding.architecture
        uc.cpr_write(15, 0, 13, 0, 3, 0, False, arch['tpidruro'])
        uc.cpr_write(15, 0, 13, 0, 2, 0, False, arch['tpidrurw'])
        uc.cpr_write(15, 0, 1, 0, 2, 0, False, arch['cpacr'])
        uc.reg_write(arm.UC_ARM_REG_SPSR, arch['spsr'])
        _checkpoint('cpr')
        stage = 'ready_readback'
        actual = architecture_snapshot(uc)
        if actual != _plain(arch):
            raise RuntimeError('ready main full architecture readback mismatch')
        _checkpoint('ready_readback')
        stage = 'scheduler'
        manager.status[plan.thread.thread_id] = 'WaitSynchAny'
        manager.status[main.thread_id] = 'Running'
        manager.call_candidates_by_thread[plan.thread.thread_id] = list(runner.call_candidates)
        manager.current_id = main.thread_id
        kernel.thread_state = main
        for watch in tuple(runner.watch_scope.active):
            runner.watch_scope.close(watch, 'owner_descheduled')
        runner.watch_scope.active = []
        runner.watch_scope.owner_thread_id = main.thread_id
        runner.call_candidates = deque(manager.call_candidates_by_thread.get(main.thread_id, []),
                                       maxlen=runner.events.maxlen)
        _checkpoint('scheduler')
        stage = 'consume'
        consumed = ready_context_binding.consume(kernel, uc, manager, main, binding, binding.context)
        if not consumed.get('ok'):
            raise RuntimeError('ready binding consume refused: ' + str(consumed.get('reason')))
        _checkpoint('consume')
        stage = 'post_observe'
        post = boundary_snapshot(runner, uc, plan)
        checks = boundary_checks(pre, post, plan, state)
        if not all(value for key, value in checks.items() if key != 'stable_components'):
            raise RuntimeError('wait_n block boundary invariant failed')
        _checkpoint('post_observe')
        stage = 'record'
        records = getattr(runner, 'wait_n_block_transactions', None)
        if records is None:
            runner.wait_n_block_transactions = records = []
        if len(records) >= HISTORY_CAPACITY:
            raise RuntimeError('wait_n block record capacity exceeded')
        record = _record(plan, state, consumed['record'], pre, post, checks)
        _checkpoint('record')
        records.append(record)
        stage = 'linearization'
        final_cpu = architecture_snapshot(uc)
        if final_cpu != post['cpu_architecture']:
            raise RuntimeError('post-record CPU changed')
        final = boundary_snapshot(runner, uc, plan)
        final_observations = dict(final['observations'])
        final_observations['records'] = final_observations['records'] - 1
        if (any(post[key] != final[key] for key in ('stable', 'scheduler', 'cpu_architecture'))
                or post['observations'] != final_observations):
            raise RuntimeError('post-record boundary changed')
        if not all(getattr(manager, name) is undo['containers'][name][0]
                   for name in _MANAGER_CONTAINERS if name != 'exclusive'):
            raise RuntimeError('post-record container identity changed')
        if ready_context_binding.lookup(kernel, uc, manager, main).get('ok'):
            raise RuntimeError('consumed binding is still active')
        for backing in plan.backings:
            if event_wait_retention.count(backing) != 1:
                raise RuntimeError('retention lost before linearization')
        # The fresh final read is real and independent, but stored transparently
        # deduplicated: post reference + exact records delta + the canonical
        # SHA256 of every ACTUAL fresh part and of the whole ACTUAL fresh read.
        record['boundary_final'] = record_bound.final_readback(
            final, post, appended_index=len(records) - 1, hook_count=runner.count)
        record['final_cpu'] = final_cpu
        record['linearization'] = {'post_record_boundary_verified': True,
                                   'post_record_cpu_verified': True,
                                   'container_identities_verified': True,
                                   'binding_consumed_verified': True,
                                   'record_appended_before_verification_withdrawable': True,
                                   'record_cap_bytes': record_bound.MAX_RECORD_BYTES,
                                   'observer_capacity_policy': (
                                       record_bound.OBSERVER_CAPACITY_POLICY)}
        _seal_record_size(record)
        if not record_bound.within_commit_bound(record):
            raise RuntimeError('wait_n block record exceeds the 64KiB bound '
                               f'(bytes={record_bound.record_bytes(record)} '
                               f'cap={record_bound.MAX_RECORD_BYTES} '
                               f'observer_headroom={record_bound.OBSERVER_HEADROOM_BYTES})')
        _checkpoint('linearization')
        _register_observer(runner, record, plan, uc)
        return {'ok': True, 'kind': KIND, 'guest_resumed': False, 'transaction_committed': True,
                'selected_thread_id': main.thread_id, 'record': record,
                'history': {'boundary_pre': pre, 'boundary_post': post,
                            'boundary_final': final, 'boundary_checks': checks}}
    except Exception as error:  # noqa: BLE001 - unified rollback for every failure stage
        model_restored = _restore_state(runner, plan, undo)
        cpu_verified, cpu_state, cpu_attempted, cpu_error = _restore_cpu(uc, manager, plan, recovery, pre)
        if ready_load_attempted and not cpu_attempted:
            # The ready context_restore was attempted (it may have thrown before
            # touching a register, or restored the same values): the monitor can
            # not be vouched for, and "CPU unchanged" is NOT evidence it was not.
            _force_unknown_guard(manager, manager.primary.thread_id,
                                 'wait_n block ready main restore attempted; monitor clear unverified')
        context_restore_attempted = bool(ready_load_attempted or cpu_attempted)
        try:
            recovery_boundary = boundary_snapshot(runner, uc, plan)
            recovery_confirmed = _recovery_confirmed(pre, recovery_boundary, context_restore_attempted)
        except Exception as boundary_error:  # noqa: BLE001
            recovery_boundary = None
            recovery_confirmed = False
            cpu_error = cpu_error or str(boundary_error)
        restored = bool(model_restored and cpu_verified and recovery_confirmed)
        return fail('wait_n_block_transaction_rolled_back' if restored
                    else 'wait_n_block_transaction_rollback_failed',
                    stage=stage, error=str(error), restoration_confirmed=restored,
                    transaction_committed=False if restored else None,
                    model_restored=model_restored, cpu_restored=cpu_verified,
                    cpu_state=cpu_state, cpu_error=cpu_error,
                    recovery_confirmed=recovery_confirmed,
                    ready_load_attempted=ready_load_attempted,
                    context_restore_attempted=context_restore_attempted,
                    exclusive_monitor_clear_verified=False,
                    boundary_pre=pre, boundary_post_after_rollback=recovery_boundary)


def _seal_record_size(record):
    """Record the honest serialized size at commit (converges; value is a small int)."""
    linearization = record.get('linearization')
    if not isinstance(linearization, dict):
        return None
    size = None
    for _ in range(4):
        measured = record_bound.record_bytes(record)
        if size == measured:
            break
        size = measured
        linearization['record_serialized_bytes_before_observers'] = size
    return size


def _checkpoint(stage):
    """Fault-injection boundary; never touches model or CPU."""
