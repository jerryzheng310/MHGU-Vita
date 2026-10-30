"""Stopped-engine transaction for the unlocked-contended APT service-mutex reacquire.

``request`` runs inside the real ARM SVC 0x24 code hook: it validates the live
trap and the exact admitted model state, stages the plan and stops the engine
without writing one register.  ``apply_transition`` runs OUTSIDE ``emu_start``
and performs the atomic transaction on the SAME live Kernel3DS/ThreadManager/UC/
primary ThreadState/TLS slot:

1. re-validate the plan and the live trap against the staged architecture;
2. take the ``boundary_pre`` observation and an opaque recovery context;
3. stage the host-supplied ARM return ``R0 = 0`` and ``PC = trap + 4`` (host
   compatibility policy for the incomplete SVC), then read the FULL architecture
   back and require every other GP register/CPSR/SPSR/VFP/CPACR/TPIDRURO/TPIDRURW
   to be unchanged;
4. apply the source's ``lock_count == 0`` branch in the documented order:
   ``mutex.priority = current_priority (48)``, ``held_mutexes.add``,
   ``holding_thread = primary``, ``UpdatePriority`` (effective stays 48),
   **stage** the ``PrepareReschedule`` request (observing that nothing else is
   Ready, so the current Running primary remains selected), then ``lock_count++
   (0 -> 1)``;
5. take the ``boundary_post`` observation, verify the exact two-register CPU and
   three-field mutex/held deltas and that every other object/container/handle/TLS/
   memory/clock/context archive is unchanged;
6. append ONE bounded operation record (< 64KiB, at most 8 per run), read the
   actual fresh final boundary independently and store it in the deduplicated
   ``apt_mutex_reacquire_final_readback/1`` form with the full actual CPU;
7. register a strong bounded native observer for the first two instructions the
   real guest executes (``bx lr`` then the frozen-LR caller) **after** the commit.

Any failure before the commit is rolled back completely (model containers keep
their identity, the real CPU is restored and independently re-read) and the
outcome only reports ``transaction_committed=False`` when that rollback is
confirmed; an attempted ``context_restore`` always leaves the exclusive-monitor
guard conservatively untrusted via ``try/finally``.  An observer fault after the
commit is a real terminal stop with ``transaction_committed=True``: no rollback
and no extra guest step are invented.  No guest instruction runs inside the
transaction.
"""
from __future__ import annotations

import copy
import hashlib
import json
from weakref import WeakKeyDictionary

from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcContext

import apt_mutex_reacquire_3ds as model
import apt_mutex_reacquire_record as record_bound
import event_wait_retention
import exclusive_boot
import notification_boot
import thread_boot
from wait_n_block_3ds import GroupEventWaitState

KIND = model.KIND
RECORD_SCHEMA = record_bound.RECORD_SCHEMA
TRAP_RAW = bytes.fromhex(model.TRAP_RAW)
HISTORY_CAPACITY = record_bound.OPERATION_CAPACITY
OBSERVER_CAPACITY = 2
#: The explicit primary-cycle release profile performs SEVERAL completed
#: 48 -> 48 reacquires in one run (one per real release), so its bounded observer
#: registry is larger.  Every other profile keeps the accepted capacity of 2.
PRIMARY_CYCLE_OBSERVER_CAPACITY = 6


def observer_capacity(runner):
    """Bounded open-binding budget for this run's exact release profile."""
    if getattr(runner, 'mutex_release', 'none') == model.PRIMARY_CYCLE_RELEASE_PROFILE:
        return PRIMARY_CYCLE_OBSERVER_CAPACITY
    return OBSERVER_CAPACITY
_MANAGER_CONTAINERS = ('priorities', 'nominal_priorities', 'status', 'waits',
                       'backing_waiters', 'contexts', 'threads', 'exclusive')
_CONSERVED_KEYS = ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                   'resource_backing_sha256', 'physical_pool_sha256',
                   'mutex_registry_sha256', 'tid_allocator')


def architecture_snapshot(uc):
    """Full ARM11/VFPv2 projection plus SPSR, every read taken live from this UC."""
    record = thread_boot.snapshot(uc)
    record['spsr'] = uc.reg_read(arm.UC_ARM_REG_SPSR)
    return record


def _sha(data):
    return hashlib.sha256(bytes(data)).hexdigest()


def request(runner, uc, pc, raw, mode, size):
    """Validate the real SVC 0x24 trap and defer the transaction; never mutate the model."""
    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND, 'guest_resumed': False,
                'terminal': False, **extra}

    if getattr(runner, '_pending_mutex_reacquire', None) is not None:
        return no('mutex_reacquire_request_pending')
    kernel = getattr(runner, 'kernel', None)
    if kernel is None or not isinstance(uc, Uc):
        return no('missing_kernel')
    if mode != 'arm' or size != 4 or raw != TRAP_RAW:
        return no('unsupported_instruction')
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != pc or bytes(uc.mem_read(pc, 4)) != raw
                or uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20):
            return no('invalid_live_trap')
        next_raw = bytes(uc.mem_read(pc + 4, 4))
    except Exception as error:  # noqa: BLE001 - an unreadable trap is a refusal
        return no('invalid_live_trap', error=record_bound.bounded_error(error))
    if next_raw.hex() != model.CONTINUATION_RAW:
        return no('unsupported_continuation', next_raw_hex=next_raw.hex())
    handle = uc.reg_read(arm.UC_ARM_REG_R0)
    low, high = uc.reg_read(arm.UC_ARM_REG_R2), uc.reg_read(arm.UC_ARM_REG_R3)
    trap = {'pc': pc, 'raw_hex': raw.hex(), 'mode': mode, 'size': size,
            'next_raw_hex': next_raw.hex(),
            'architecture': architecture_snapshot(uc)}
    checked = model.prepare(kernel, handle, low, high, mode, size, trap,
                            release_profile=getattr(runner, 'mutex_release', 'none'))
    if not checked.get('ok'):
        return no(checked.get('reason', 'mutex_reacquire_prepare_failed'), detail=checked)
    model.bind_runtime(checked, uc, runner)
    runner._pending_mutex_reacquire = {'kind': KIND, 'plan': checked, 'uc': uc, 'pc': pc,
                                       'raw': raw.hex()}
    uc.emu_stop()
    return {'ok': True, 'kind': KIND, 'guest_resumed': False}


def _snapshot_state(runner, plan, uc):
    """Capture live containers/observations AND their contents for identity-preserving undo."""
    kernel = plan['bindings']['kernel']
    manager = plan['manager']
    containers = {}
    for name in _MANAGER_CONTAINERS:
        container = getattr(manager, name)
        containers[name] = (container, dict(container))
    inner = {}
    for backing, waiters in manager.backing_waiters.items():
        inner[id(backing)] = (backing, waiters, dict(waiters))
    records = getattr(runner, 'apt_mutex_reacquire_operations', None)
    observers = _OBSERVERS.get(runner)
    root_slots = [(runner, 'kernel', plan['bindings']['kernel'])]

    def capture(owner, attr):
        root_slots.append((owner, attr, getattr(owner, attr, None)))

    capture(kernel, 'handles')
    capture(kernel, 'thread_manager')
    capture(kernel, 'service_registry')
    handles = kernel.handles
    if handles is not None:
        capture(handles, 'objects')
        capture(handles, '_next_handle')
        capture(handles, 'created')
        capture(handles, 'closed')
    entry = kernel.service_registry.get('APT:A')
    transport = getattr(entry, 'transport', None)
    if transport is not None:
        capture(transport, 'server_backend')
    return {
        'containers': containers, 'inner': inner, 'root_slots': root_slots,
        'records': (records, None if records is None else list(records)),
        'observers': (observers, None if observers is None else list(observers)),
        'current_id': manager.current_id, 'thread_state': kernel.thread_state,
        'exclusive_generation': manager.exclusive_generation,
        'exclusive_pending': manager.exclusive_pending,
        'backing': (plan['backing'], plan['backing'].holding_owner,
                    plan['backing'].recursion, plan['backing'].priority),
        'held': (plan['thread'].held_mutexes, set(plan['thread'].held_mutexes)),
        'pending': (plan['thread'].pending_mutexes, set(plan['thread'].pending_mutexes)),
        'events': (runner.events, list(runner.events)),
        'watch_owner': runner.watch_scope.owner_thread_id,
        'watch_active': len(runner.watch_scope.active),
    }


def _restore_state(runner, plan, undo):
    """Restore the live graph/roots; returns ``(restored, bounded_error)`` and never raises."""
    kernel = plan['bindings']['kernel']
    manager = plan['manager']
    try:
        backing, owner, recursion, priority = undo['backing']
        backing.holding_owner, backing.recursion, backing.priority = owner, recursion, priority
        held, held_contents = undo['held']
        if plan['thread'].held_mutexes is not held:
            plan['thread'].held_mutexes = held
        held.clear()
        held.update(held_contents)
        pending, pending_contents = undo['pending']
        if plan['thread'].pending_mutexes is not pending:
            plan['thread'].pending_mutexes = pending
        pending.clear()
        pending.update(pending_contents)
        for name in _MANAGER_CONTAINERS:
            container, contents = undo['containers'][name]
            if getattr(manager, name) is not container:
                setattr(manager, name, container)
            container.clear()
            container.update(contents)
        for backing_key, waiters, contents in undo['inner'].values():
            if manager.backing_waiters.get(backing_key) is not waiters:
                manager.backing_waiters[backing_key] = waiters
            waiters.clear()
            waiters.update(contents)
        records, record_contents = undo['records']
        if records is None:
            if hasattr(runner, 'apt_mutex_reacquire_operations'):
                del runner.apt_mutex_reacquire_operations
        else:
            if getattr(runner, 'apt_mutex_reacquire_operations', None) is not records:
                runner.apt_mutex_reacquire_operations = records
            records.clear()
            records.extend(record_contents)
        observers, observer_contents = undo['observers']
        if observers is None:
            _OBSERVERS.pop(runner, None)
        else:
            if _OBSERVERS.get(runner) is not observers:
                _OBSERVERS[runner] = observers
            observers[:] = observer_contents
        manager.current_id = undo['current_id']
        kernel.thread_state = undo['thread_state']
        manager.exclusive_generation = undo['exclusive_generation']
        manager.exclusive_pending = undo['exclusive_pending']
        events, event_contents = undo['events']
        if runner.events is not events:
            runner.events = events
        events.clear()
        events.extend(event_contents)
        runner.watch_scope.owner_thread_id = undo['watch_owner']
        for owner, attr, original in undo['root_slots']:
            if getattr(owner, attr, None) is not original:
                setattr(owner, attr, original)
    except Exception as error:  # noqa: BLE001 - restoration cannot be attested
        return False, record_bound.bounded_error(error)
    try:
        restored = _restore_state_checks(runner, plan, undo)
    except Exception as error:  # noqa: BLE001 - a verification error is NOT a restore
        return False, 'verification=' + record_bound.bounded_error(error)
    return restored, (None if restored else 'verification_mismatch')


def _restore_state_checks(runner, plan, undo):
    kernel = plan['bindings']['kernel']
    manager = plan['manager']
    backing, owner, recursion, priority = undo['backing']
    checks = {
        'containers': all(getattr(manager, name) is undo['containers'][name][0]
                          and getattr(manager, name) == undo['containers'][name][1]
                          for name in _MANAGER_CONTAINERS),
        'inner': all(manager.backing_waiters.get(backing_key) is waiters and waiters == contents
                     for backing_key, waiters, contents in undo['inner'].values()),
        'records': (undo['records'][0] is None
                    or (getattr(runner, 'apt_mutex_reacquire_operations', None) is undo['records'][0]
                        and runner.apt_mutex_reacquire_operations == undo['records'][1])),
        'mutex': (backing.holding_owner is owner and backing.recursion == recursion
                  and backing.priority == priority),
        'held': (plan['thread'].held_mutexes is undo['held'][0]
                 and plan['thread'].held_mutexes == undo['held'][1]
                 and plan['thread'].pending_mutexes is undo['pending'][0]
                 and plan['thread'].pending_mutexes == undo['pending'][1]),
        'scheduler': (manager.current_id == undo['current_id']
                      and kernel.thread_state is undo['thread_state']
                      and manager.exclusive_generation == undo['exclusive_generation']
                      and manager.exclusive_pending == undo['exclusive_pending']),
        'events': list(runner.events) == undo['events'][1],
        'observers': (_OBSERVERS.get(runner) is None if undo['observers'][0] is None
                      else (_OBSERVERS.get(runner) is undo['observers'][0]
                            and list(_OBSERVERS.get(runner, ())) == undo['observers'][1])),
        'root_slots': all(getattr(owner, attr, None) is original
                          for owner, attr, original in undo['root_slots']),
        'kernel_identity': (runner.kernel is plan['bindings']['kernel']
                            and kernel.thread_manager is plan['manager']),
    }
    return all(checks.values())


def _mutex_record(backing):
    return {'identity': id(backing), 'object_key': 'service:APT_U:Lock',
            'owner_thread_id': (backing.holding_owner.thread_id
                                if backing.holding_owner is not None else None),
            'owner_identity': (id(backing.holding_owner)
                               if backing.holding_owner is not None else None),
            'recursion': backing.recursion, 'priority': backing.priority,
            'guest_refs': backing.guest_refs, 'service_owned': backing.service_owned,
            'destroyed': backing.destroyed, 'waiters': len(backing.waiters),
            'owner_held_contains_mutex': (backing.holding_owner is not None
                                          and backing in backing.holding_owner.held_mutexes)}


def _sm_record(registry):
    if registry is None:
        return None
    record = registry.as_record()
    return {'sha256': _sha(json.dumps(record, sort_keys=True).encode()),
            'records': [{'pid': item.get('pid'),
                         'notification_enabled': item.get('notification_enabled'),
                         'queue_count': item.get('queue_count'),
                         'subscribed_count': item.get('subscribed_count'),
                         'notification_semaphore': {key: (item.get('notification_semaphore') or {}).get(key)
                                                    for key in ('object_id', 'count', 'maximum_count',
                                                                'signalled', 'service_owned', 'guest_refs')}}
                        for item in record.get('records') or ()]}


def _peer_record(runner, uc, manager, plan):
    peers = {}
    for tid, thread in manager.threads.items():
        peers[str(tid)] = {
            'thread_identity': id(thread), 'priority': manager.priorities[tid],
            'nominal_priority': manager.nominal_priorities[tid],
            'status': manager.status.get(tid), 'slot_base': thread.slot_base,
            'slot_index': thread.slot_index, 'slot_size': thread.slot_size,
            'tls_opaque_sha256': _sha(uc.mem_read(thread.slot_base, thread.slot_size)),
            'held_identities': sorted(id(item) for item in thread.held_mutexes),
            'pending_identities': sorted(id(item) for item in thread.pending_mutexes),
            'wait_identity': (id(manager.waits[tid]) if tid in manager.waits else None),
        }
    return peers


def _group_retentions(manager, plan):
    """Retentions from the ACTUAL validated group wait state, never from diagnostic JSON.

    The peer tids/backings come from the private strong-root bindings (real
    ``ThreadManager.waits`` keys and real ``GroupEventWaitState`` objects); the
    serialized ``plan['peers']`` diagnostic view is never parsed back into a model
    lookup.
    """
    bindings = plan.get('bindings') if isinstance(plan, dict) else None
    peers = bindings.get('peers') if isinstance(bindings, dict) else None
    if not isinstance(peers, dict) or not peers:
        raise RuntimeError('reacquire plan has no strong peer bindings')
    retentions = {}
    for tid, peer in peers.items():
        if type(tid) is not int:
            raise RuntimeError('strong peer tid is not an integer')
        state = peer.get('wait')
        if not isinstance(state, GroupEventWaitState):
            continue
        if manager.waits.get(tid) is not state:
            raise RuntimeError('group wait is not the live ThreadManager wait')
        for index, backing in enumerate(state.backings):
            retentions[str(index)] = event_wait_retention.count(backing)
    if not retentions:
        raise RuntimeError('no validated group wait in the strong bindings')
    return retentions


def boundary_snapshot(runner, uc, plan):
    """Bounded, cycle-free live boundary; only primitives, ids and hashes."""
    kernel = runner.kernel
    manager = kernel.thread_manager
    shared = notification_boot.conserved_state(runner, uc)
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    semaphore = None
    if registry is not None and kernel.process_identity is not None:
        process_record = registry.records.get(kernel.process_identity.pid)
        semaphore = process_record.semaphore if process_record is not None else None
    handles = kernel.handles
    scope = runner.watch_scope
    return {
        'stable': {
            'conserved': {key: shared.get(key) for key in _CONSERVED_KEYS},
            'handles': {'created': handles.created, 'closed': handles.closed,
                        'open': handles.open_count, 'next_handle': handles._next_handle,
                        'objects': [{'handle': key, 'type': type(ref).__name__,
                                     'identity': id(ref), 'closed': ref.closed,
                                     'backing_identity': (id(ref.backing)
                                                          if getattr(ref, 'backing', None) is not None
                                                          else None)}
                                    for key, ref in sorted(handles.objects.items())]},
            'sm_registry': _sm_record(registry),
            'sm_semaphore_identity': id(semaphore) if semaphore is not None else None,
            'peers': _peer_record(runner, uc, manager, plan),
            'guest_memory': {'thread_tls_sha256': {str(tid): _sha(uc.mem_read(thread.slot_base,
                                                                             thread.slot_size))
                                                   for tid, thread in manager.threads.items()}},
            'archives': {str(tid): _sha(context) for tid, context in
                         manager.creation_context_archives_by_child.items()},
            'mutex': _mutex_record(plan['backing']),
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
            'retentions': _group_retentions(manager, plan),
            'candidate_threads': sorted(manager.call_candidates_by_thread),
        },
        'observations': {
            'records': len(getattr(runner, 'apt_mutex_reacquire_operations', ())),
            'handled_svcs': len(runner.handled_svcs),
            'count': runner.count,
            'events': len(runner.events),
            'watch_owner': scope.owner_thread_id,
            'watch_active': len(scope.active),
            'exclusive_generation': manager.exclusive_generation,
            'exclusive_thread': manager.exclusive.get('thread_id'),
            'exclusive_trusted': manager.exclusive.get('trusted'),
            'exclusive_reason': manager.exclusive.get('reason'),
        },
        'cpu_architecture': architecture_snapshot(uc),
    }


def boundary_checks(pre, post, plan, roots_ok):
    """Exact CPU/mutex/held delta checks plus unchanged everything else (strong roots)."""
    primary_id = plan['thread'].thread_id
    expected_arch = copy.deepcopy(pre['cpu_architecture'])
    expected_arch['gpr']['r0'] = 0
    expected_arch['gpr']['pc'] = plan['next_pc']
    stable_keys = [key for key in pre['stable'] if key not in ('mutex', 'peers')]
    components = {key: pre['stable'][key] == post['stable'][key] for key in stable_keys}
    before_mutex, after_mutex = pre['stable']['mutex'], post['stable']['mutex']
    mutex_delta = (after_mutex['identity'] == before_mutex['identity']
                   and after_mutex['object_key'] == before_mutex['object_key']
                   and before_mutex['owner_thread_id'] is None
                   and before_mutex['owner_identity'] is None
                   and after_mutex['owner_thread_id'] == primary_id
                   and after_mutex['owner_identity'] == id(plan['thread'])
                   and (before_mutex['recursion'], after_mutex['recursion']) == (0, 1)
                   and (before_mutex['priority'], after_mutex['priority'])
                   == (plan['mutex_priority_before'], plan['mutex_priority_after'])
                   and after_mutex['guest_refs'] == before_mutex['guest_refs'] == plan['guest_refs']
                   and after_mutex['service_owned'] is True and after_mutex['destroyed'] is False
                   and after_mutex['waiters'] == 0 and after_mutex['owner_held_contains_mutex'] is True)
    before_peers, after_peers = pre['stable']['peers'], post['stable']['peers']
    primary = str(primary_id)
    others_equal = all(after_peers[tid] == before_peers[tid] for tid in before_peers
                       if tid != primary)
    primary_held = (before_peers[primary]['held_identities'] == []
                    and after_peers[primary]['held_identities'] == [id(plan['backing'])])
    primary_other_fields = ({key: value for key, value in after_peers[primary].items()
                             if key != 'held_identities'}
                            == {key: value for key, value in before_peers[primary].items()
                                if key != 'held_identities'})
    preconditions = (before_mutex['owner_thread_id'] is None
                     and before_mutex['recursion'] == 0
                     and before_mutex['priority'] == plan['mutex_priority_before']
                     and before_mutex['waiters'] == 0
                     and before_peers[primary]['held_identities'] == []
                     and pre['cpu_architecture'] == plan['trap_architecture'])
    return {'stable_components': components,
            'stable_fields_equal': all(components.values()),
            'preconditions': preconditions,
            'mutex_exact_reacquire_delta': mutex_delta,
            'peer_exact_held_delta': others_equal and primary_held and primary_other_fields,
            'scheduler_unchanged': post['scheduler'] == pre['scheduler'],
            'observations_unchanged': post['observations'] == pre['observations'],
            'cpu_exact_two_register_delta': post['cpu_architecture'] == expected_arch,
            'strong_roots_intact': roots_ok is True}


def _operation_record(plan, pre, post, checks, operation_index):
    thread = plan['thread']
    return {
        'kind': KIND, 'record_schema': RECORD_SCHEMA, 'operation_index': operation_index,
        'handle': plan['handle'],
        'trap': copy.deepcopy(plan['record']['trap']),
        'mutation': {
            'mutex_priority': [plan['mutex_priority_before'], plan['mutex_priority_after']],
            'owner_thread_id': [None, thread.thread_id],
            'recursion': [plan['recursion_before'], plan['recursion_after']],
            'held_count': [0, 1],
            'effective_priority': [plan['effective_before'], plan['effective_after']],
            'guest_refs_unchanged': plan['guest_refs'],
            'guest_refs_are_not_owner_refs': True},
        'owner_thread': copy.deepcopy(plan['record']['owner_thread']),
        'priority_reschedule': copy.deepcopy(plan['decision']),
        'admission': copy.deepcopy(plan['record']['admission']),
        'source': plan['source'], 'source_order': list(plan['source_order']),
        'previous_release_provenance': plan['record']['previous_release_provenance'],
        'peers': copy.deepcopy(plan['peers']),
        'peer_wait_kinds': list(plan['record']['peer_wait_kinds']),
        'result': 0, 'svc_complete': True, 'host_compatibility_return': True,
        'wait_created': False, 'timer_created': False, 'wake_performed': False,
        'guest_memory_written': False, 'tls_bytes_written': False, 'context_switch': False,
        'guest_resumed_at_commit': False, 'handles_allocated': 0, 'quota_changed': False,
        'clock_advanced': False, 'events_consumed': False,
        'boundary_pre': pre, 'boundary_post': post, 'boundary_checks': checks,
        'observers': [{'thread_id': thread.thread_id,
                       'expected_initial_pc': plan['next_pc'],
                       'expected_initial_raw_hex': model.CONTINUATION_RAW,
                       'expected_initial_mode': 'arm',
                       'instructions': [], 'same_owner_verified': False,
                       'native_guest_executed_by_owner': False,
                       'native_execution_witness': 'not_witnessed',
                       'binding': ('strong live primary ThreadState + ThreadManager + this UC + '
                                   'live TPIDRURO')}],
    }


def _recovery_confirmed(pre, recovery, exclusive_delta, roots_ok):
    components = {key: pre['stable'][key] == recovery['stable'][key] for key in pre['stable']}
    observations = {}
    for key, value in pre['observations'].items():
        if key in ('exclusive_generation', 'exclusive_thread', 'exclusive_trusted',
                   'exclusive_reason') and exclusive_delta:
            observations[key] = True
        else:
            observations[key] = value == recovery['observations'][key]
    if exclusive_delta:
        observations['exclusive_guard_bumped'] = (
            recovery['observations']['exclusive_trusted'] is False
            and recovery['observations']['exclusive_generation']
            == pre['observations']['exclusive_generation'] + 1)
    return (all(components.values()) and all(observations.values())
            and roots_ok is True
            and pre['scheduler'] == recovery['scheduler']
            and pre['cpu_architecture'] == recovery['cpu_architecture'])


def _root_failures(kernel, uc, plan, runner):
    """Strong-root identity/value failures against the private staged bindings."""
    try:
        live = model.roots(kernel, uc, ref=plan.get('ref'), backing=plan.get('backing'),
                           runner=runner)
        return model.root_mismatches(plan.get('bindings'), live)
    except Exception as error:  # noqa: BLE001 - unreadable roots are not intact
        return ['roots_read=' + record_bound.bounded_error(error)]


def _recovery_detail(errors):
    if not errors:
        return None
    return record_bound.bounded_text('; '.join(errors))


def _restore_cpu(uc, manager, plan, recovery, pre):
    """Restore/verify the CPU inside a fully protected recovery stage (never raises).

    A read failure before/after the restore attempt is UNCONFIRMED (it can never
    yield True); only a fresh, complete architecture readback equal to the
    pre-trap scene returns True.  Any ``context_restore`` attempt is recorded in
    ``finally`` and leaves the exclusive-monitor guard conservatively untrusted.
    """
    trap = pre.get('cpu_architecture') if isinstance(pre, dict) else None
    if not isinstance(trap, dict):
        return False, 'trap_snapshot_unavailable', False, 'boundary_pre has no cpu_architecture'
    errors = []
    try:
        if architecture_snapshot(uc) == trap:
            return True, 'verified_unchanged', False, None
    except Exception as error:  # noqa: BLE001 - unreadable scene is unconfirmed, not a no-op
        errors.append('read_before=' + record_bound.bounded_error(error))
    try:
        # The only registers this transaction writes are R0 and PC.
        uc.reg_write(arm.UC_ARM_REG_R0, trap['gpr']['r0'])
        uc.reg_write(arm.UC_ARM_REG_PC, trap['gpr']['pc'])
    except Exception as error:  # noqa: BLE001 - keep trying the opaque restore
        errors.append('register_restore=' + record_bound.bounded_error(error))
    try:
        if architecture_snapshot(uc) == trap:
            return True, 'verified_register_restore', False, None
    except Exception as error:  # noqa: BLE001
        errors.append('read_after_registers=' + record_bound.bounded_error(error))
    attempted = False
    try:
        try:
            uc.context_restore(recovery)
        finally:
            attempted = True
            exclusive_boot.context_loaded(
                manager, plan['thread'].thread_id,
                'apt mutex reacquire rollback context restore attempted; monitor clear unverified')
        for restore in (lambda: uc.cpr_write(15, 0, 13, 0, 3, 0, False, trap['tpidruro']),
                        lambda: uc.cpr_write(15, 0, 13, 0, 2, 0, False, trap['tpidrurw']),
                        lambda: uc.cpr_write(15, 0, 1, 0, 2, 0, False, trap['cpacr']),
                        lambda: uc.reg_write(arm.UC_ARM_REG_SPSR, trap['spsr'])):
            try:
                restore()
            except Exception as error:  # noqa: BLE001 - continue restoring the rest
                errors.append('cp15_restore=' + record_bound.bounded_error(error))
        try:
            restored = architecture_snapshot(uc) == trap
        except Exception as error:  # noqa: BLE001 - unreadable readback is never True
            errors.append('read_after_context=' + record_bound.bounded_error(error))
            restored = False
        return (restored, 'verified_restored' if restored else 'readback_mismatch',
                attempted, _recovery_detail(errors))
    except Exception as restore_error:  # noqa: BLE001 - CPU restore unconfirmed
        errors.append('context_restore=' + record_bound.bounded_error(restore_error))
        try:
            restored = architecture_snapshot(uc) == trap
        except Exception as read_error:  # noqa: BLE001
            errors.append('read_after_context=' + record_bound.bounded_error(read_error))
            restored = False
        return (restored, 'verified_after_partial_restore' if restored else 'restore_failed',
                attempted, _recovery_detail(errors))


_OBSERVERS = WeakKeyDictionary()


def _register_observer(runner, record, plan, uc):
    bindings = _OBSERVERS.setdefault(runner, [])
    if len(bindings) >= observer_capacity(runner):
        raise RuntimeError('reacquire observer registry capacity exceeded')
    expected_raw = bytes(uc.mem_read(plan['next_pc'], 4))
    if expected_raw.hex() != model.CONTINUATION_RAW:
        raise RuntimeError('continuation instruction is not the admitted ARM bx lr')
    before = thread_boot.snapshot(uc)
    bindings.append({'record': record, 'uc': uc, 'kernel': runner.kernel,
                     'manager': plan['manager'], 'thread': plan['thread'],
                     'slot_base': plan['thread'].slot_base,
                     'slot_index': plan['thread'].slot_index,
                     'slot_size': plan['thread'].slot_size, 'tls': plan['thread'].slot_base,
                     'expected_pc': plan['next_pc'], 'expected_raw': expected_raw,
                     'expected_mode': 'arm', 'size': 4, 'closed': False,
                     'frozen_lr': before['gpr']['lr']})


def binding_count(runner):
    try:
        return sum(1 for binding in _OBSERVERS.get(runner, ()) if not binding['closed'])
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
    runner.stop('apt_mutex_reacquire_observer_record_capacity',
                {'terminal': True, 'transaction_committed': True,
                 'guest_continued': False, 'capacity_refusal': dict(detail)})


def observe(runner, uc, pc, size):
    """Strong-identity native observation of the two instructions after the SVC24 return.

    The first allowed hook must be the actual ARM ``bx lr`` at ``trap + 4`` with the
    frozen source bytes.  It only proves the instruction is present, not executed:
    the witness stays ``incomplete_not_witnessed`` until the second hook lands on
    the caller frozen from the FIRST hook's real ``before`` LR (BX does not modify
    LR), with an increasing hook counter and unchanged LR.  Any identity loss or a
    prospective record growth is a real post-commit stop with
    ``transaction_committed=True``; no rollback is invented and no guest step is
    added.
    """
    bindings = _OBSERVERS.get(runner)
    if not bindings:
        return
    kernel = runner.kernel
    manager = kernel.thread_manager if kernel is not None else None
    for binding in bindings:
        if binding['closed']:
            continue
        record = binding['record']
        if all(item is not record for item in
               getattr(runner, 'apt_mutex_reacquire_operations', ())):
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
            thread = binding['thread']
            if (kernel.thread_state is not thread or not manager.owns(thread)
                    or manager.current_id != thread.thread_id):
                raise RuntimeError('primary_not_current')
            if (thread.slot_base != binding['slot_base']
                    or thread.slot_index != binding['slot_index']
                    or thread.slot_size != binding['slot_size']):
                raise RuntimeError('primary_slot_geometry_changed')
            live_tpidruro = uc.cpr_read(15, 0, 13, 0, 3, 0, False)
            if live_tpidruro != binding['tls']:
                raise RuntimeError('live_tpidruro_mismatch')
            mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
            instructions = observer['instructions']
            if not instructions:
                if pc != binding['expected_pc'] or mode != binding['expected_mode'] or size != 4:
                    raise RuntimeError('next_hook_pc_or_mode_mismatch')
                if bytes(uc.mem_read(pc, size)) != binding['expected_raw']:
                    raise RuntimeError('expected_instruction_bytes_changed')
                before = thread_boot.snapshot(uc)
                frozen_lr = before['gpr']['lr']
                entry = {'pc': pc, 'raw_hex': binding['expected_raw'].hex(),
                         'thread_id': thread.thread_id, 'mode': mode, 'size': size,
                         'hook_count': runner.count, 'before': before,
                         'frozen_lr': frozen_lr,
                         'frozen_next_pc': frozen_lr & 0xFFFFFFFE,
                         'frozen_next_mode': 'thumb' if frozen_lr & 1 else 'arm',
                         'owner_verified': True}
                projected = _observer_projected_bytes(record, observer, [entry])
                if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
                    _observer_capacity_stop(runner, binding, record, observer,
                                            'first_hook', projected)
                    return
                instructions.append(entry)
            elif len(instructions) == 1 and 'next_readback' not in instructions[-1]:
                if pc == instructions[0]['pc'] and runner.count == instructions[0]['hook_count']:
                    return  # same instruction observed twice; proves nothing new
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
                source = bytes(uc.mem_read(pc, size))
                patch = {'next_readback': readback, 'next_pc': pc, 'next_mode': mode}
                entry = {'pc': pc, 'raw_hex': source.hex(), 'thread_id': thread.thread_id,
                         'mode': mode, 'size': size, 'hook_count': runner.count,
                         'before': readback, 'source_bytes_exact': True,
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
            # The record is already committed.  The error text is bounded as a JSON
            # BYTE budget (<= 400 B including quotes/escapes) and the append is
            # checked prospectively against the 64KiB cap; the witness stays
            # incomplete and no native proof or rollback claim is produced.
            binding['closed'] = True
            observer['native_execution_witness'] = 'incomplete_not_witnessed'
            text = record_bound.bounded_error(error)
            recorded = record_bound.error_metadata_fits(record, text)
            if recorded:
                observer['identity_failure'] = text
            runner.stop('apt_mutex_reacquire_observer_identity_mismatch',
                        {'terminal': True, 'transaction_committed': True, 'error': text,
                         'identity_failure_recorded': recorded, 'guest_continued': False})
            return


def apply_transition(runner, uc):
    """Stopped-engine transaction: validate, write CPU+model, observe, record, or roll back."""
    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND, 'guest_resumed': False,
                'terminal': True, **extra}

    pending = getattr(runner, '_pending_mutex_reacquire', None)
    runner._pending_mutex_reacquire = None
    if (not isinstance(pending, dict) or pending.get('kind') != KIND
            or pending.get('uc') is not uc or pending.get('raw') != model.TRAP_RAW):
        return fail('invalid_mutex_reacquire_plan', transaction_committed=False)
    kernel = runner.kernel
    plan = pending['plan']
    if getattr(kernel, 'thread_manager', None) is not plan.get('manager'):
        return fail('stale_plan', transaction_committed=False)
    try:
        live_trap = {'pc': pending['pc'], 'raw_hex': model.TRAP_RAW, 'mode': 'arm', 'size': 4,
                     'next_raw_hex': bytes(uc.mem_read(pending['pc'] + 4, 4)).hex(),
                     'architecture': architecture_snapshot(uc)}
        fresh = model.prepare(kernel, uc.reg_read(arm.UC_ARM_REG_R0),
                              uc.reg_read(arm.UC_ARM_REG_R2), uc.reg_read(arm.UC_ARM_REG_R3),
                              'arm', 4, live_trap,
                              release_profile=getattr(runner, 'mutex_release', 'none'))
    except Exception as error:  # noqa: BLE001 - malformed live graph is a refusal
        return fail('stale_plan', transaction_committed=False,
                    error=record_bound.bounded_error(error))
    if not fresh.get('ok'):
        return fail('stale_plan', transaction_committed=False, detail=fresh.get('reason'))
    model.bind_runtime(fresh, uc, runner)
    # The staged plan must still denote THE SAME live objects: a same-valued clone
    # (kernel/namespace/backend/context/graph container) is stale, never rebound.
    root_failures = model.root_mismatches(plan.get('bindings'), fresh.get('bindings'))
    known_model_matches = fresh.get('known_model') == plan.get('known_model')
    if root_failures or not known_model_matches:
        return fail('stale_plan', transaction_committed=False,
                    binding_failures=root_failures[:8],
                    known_model_matches=known_model_matches)
    new = fresh
    same = (new['thread'] is plan['thread'] and new['manager'] is plan['manager']
            and new['backing'] is plan['backing'] and new['ref'] is plan['ref']
            and new['handle'] == plan['handle'] and new['trap_pc'] == plan['trap_pc']
            and new['trap_architecture'] == plan['trap_architecture']
            and new['effective_before'] == plan['effective_before']
            and new['mutex_priority_before'] == plan['mutex_priority_before'])
    if not same:
        return fail('stale_plan', transaction_committed=False)
    try:
        if (architecture_snapshot(uc) != plan['trap_architecture']
                or uc.reg_read(arm.UC_ARM_REG_PC) != plan['trap_pc']
                or uc.reg_read(arm.UC_ARM_REG_R0) != plan['handle']
                or uc.reg_read(arm.UC_ARM_REG_R2) != model.INFINITE_TIMEOUT
                or uc.reg_read(arm.UC_ARM_REG_R3) != model.INFINITE_TIMEOUT
                or bytes(uc.mem_read(plan['trap_pc'], 4)) != TRAP_RAW):
            return fail('invalid_live_trap', transaction_committed=False)
    except Exception as error:  # noqa: BLE001
        return fail('invalid_live_trap', transaction_committed=False,
                    error=record_bound.bounded_error(error))
    try:
        pre = boundary_snapshot(runner, uc, plan)
    except Exception as error:  # noqa: BLE001 - observation precedes any model/CPU write
        return fail('apt_mutex_reacquire_precommit_observation_failed',
                    transaction_committed=False, terminal=True,
                    error=record_bound.bounded_error(error))
    manager = plan['manager']
    backing, thread = plan['backing'], plan['thread']
    pre_root_failures = _root_failures(kernel, uc, plan, runner)
    if pre_root_failures:
        return fail('stale_plan', transaction_committed=False,
                    binding_failures=pre_root_failures[:8])
    try:
        recovery = uc.context_save()
        if not isinstance(recovery, UcContext):
            raise TypeError('invalid saved context')
        undo = _snapshot_state(runner, plan, uc)
        if architecture_snapshot(uc) != pre['cpu_architecture']:
            raise RuntimeError('live CPU changed during recovery capture')
    except Exception as error:  # noqa: BLE001 - nothing was written yet
        return fail('apt_mutex_reacquire_recovery_capture_failed',
                    transaction_committed=False, restoration_confirmed=False,
                    error=record_bound.bounded_error(error))
    stage = 'cpu_return'
    context_restore_attempted = False
    try:
        expected = copy.deepcopy(pre['cpu_architecture'])
        expected['gpr']['r0'] = 0
        expected['gpr']['pc'] = plan['next_pc']
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        _checkpoint('cpu_stage_r0')
        uc.reg_write(arm.UC_ARM_REG_PC, plan['next_pc'])
        _checkpoint('cpu_stage_pc')
        if architecture_snapshot(uc) != expected:
            raise RuntimeError('reacquire return architecture readback mismatch')
        _checkpoint('cpu_readback')
        stage = 'model'
        backing.priority = plan['mutex_priority_after']  # 63 -> current_priority 48
        _checkpoint('model_priority')
        thread.held_mutexes.add(backing)  # strong held reference
        _checkpoint('model_held')
        backing.holding_owner = thread  # actual ThreadState, never a numeric tid
        _checkpoint('model_owner')
        manager.priorities[thread.thread_id] = plan['effective_after']  # UpdatePriority: 48
        _checkpoint('model_effective')
        _checkpoint('reschedule_staged')  # PrepareReschedule request observed, no-op selection
        backing.recursion = plan['recursion_after']  # lock_count++ last
        _checkpoint('model_lock_count')
        stage = 'post_observe'
        post_root_failures = _root_failures(kernel, uc, plan, runner)
        post = boundary_snapshot(runner, uc, plan)
        checks = boundary_checks(pre, post, plan, not post_root_failures)
        if post_root_failures:
            raise RuntimeError('strong roots replaced during the transaction: '
                               + ','.join(post_root_failures[:8]))
        if not all(value for key, value in checks.items() if key != 'stable_components'):
            raise RuntimeError('reacquire boundary invariant failed: '
                               + str({key: value for key, value in checks.items() if value is not True}))
        if not checks['stable_fields_equal']:
            raise RuntimeError('reacquire touched a stable component')
        _checkpoint('post_observe')
        stage = 'record'
        operations = getattr(runner, 'apt_mutex_reacquire_operations', None)
        if operations is None:
            runner.apt_mutex_reacquire_operations = operations = []
        if len(operations) >= HISTORY_CAPACITY:
            raise RuntimeError('reacquire operation record capacity exceeded')
        record = _operation_record(plan, pre, post, checks, len(operations))
        _checkpoint('record')
        operations.append(record)
        stage = 'linearization'
        final_cpu = architecture_snapshot(uc)
        if final_cpu != post['cpu_architecture']:
            raise RuntimeError('post-record CPU changed')
        final_root_failures = _root_failures(kernel, uc, plan, runner)
        final = boundary_snapshot(runner, uc, plan)
        final_observations = dict(final['observations'])
        final_observations['records'] = final_observations['records'] - 1
        if (any(post[key] != final[key] for key in ('stable', 'scheduler', 'cpu_architecture'))
                or post['observations'] != final_observations):
            raise RuntimeError('post-record boundary changed')
        if final_root_failures:
            raise RuntimeError('strong roots changed after the record append: '
                               + ','.join(final_root_failures[:8]))
        if not all(getattr(manager, name) is undo['containers'][name][0]
                   for name in _MANAGER_CONTAINERS):
            raise RuntimeError('post-record container identity changed')
        record['boundary_final'] = record_bound.final_readback(
            final, post, appended_index=len(operations) - 1, hook_count=runner.count)
        record['final_cpu'] = final_cpu
        record['counts'] = {'operations_at_commit': len(operations),
                            'capacity': HISTORY_CAPACITY,
                            'handled_svcs_before': final['observations']['handled_svcs'],
                            'hook_count_at_commit': runner.count}
        record['linearization'] = {
            'post_record_boundary_verified': True, 'post_record_cpu_verified': True,
            'container_identities_verified': True,
            'strong_roots_verified': True,
            'observer_capacity_policy_verified': True,
            'record_appended_before_verification_withdrawable': True,
            'record_cap_bytes': record_bound.MAX_RECORD_BYTES,
            'observer_capacity_policy': record_bound.OBSERVER_CAPACITY_POLICY}
        _seal_record_size(record)
        if not record_bound.within_commit_bound(record):
            raise RuntimeError('reacquire operation record exceeds the 64KiB bound '
                               f'(bytes={record_bound.record_bytes(record)} '
                               f'cap={record_bound.MAX_RECORD_BYTES} '
                               f'observer_headroom={record_bound.OBSERVER_HEADROOM_BYTES})')
        _register_observer(runner, record, plan, uc)
        _checkpoint('linearization')
        return {'ok': True, 'kind': KIND, 'guest_resumed': False,
                'transaction_committed': True, 'selected_thread_id': thread.thread_id,
                'record': record, 'record_bytes': record_bound.record_bytes(record),
                'history': {'boundary_pre': pre, 'boundary_post': post,
                            'boundary_final': final, 'boundary_checks': checks}}
    except Exception as error:  # noqa: BLE001 - unified rollback for every failure stage
        # A recovery-stage read/verification error must NEVER escape (that would
        # erase the original failure and the honest `committed=None` verdict),
        # and it can never be reported as a restore: only a fresh, complete
        # readback of the original scene counts.
        bounded = record_bound.bounded_error(error)
        rollback_errors = []
        model_restored, state_error = False, None
        try:
            model_restored, state_error = _restore_state(runner, plan, undo)
        except Exception as rollback_error:  # noqa: BLE001 - rollback must not escape
            rollback_errors.append('restore_state=' + record_bound.bounded_error(rollback_error))
        if state_error:
            rollback_errors.append('restore_state_check=' + record_bound.bounded_error(state_error))
        cpu_verified, cpu_state, cpu_attempted, cpu_error = (
            False, 'restore_skipped', False, None)
        try:
            cpu_verified, cpu_state, cpu_attempted, cpu_error = _restore_cpu(
                uc, manager, plan, recovery, pre)
        except Exception as rollback_error:  # noqa: BLE001 - rollback must not escape
            rollback_errors.append('restore_cpu=' + record_bound.bounded_error(rollback_error))
            cpu_state = 'restore_exception'
        if cpu_error:
            rollback_errors.append('cpu=' + record_bound.bounded_error(cpu_error))
        context_restore_attempted = bool(cpu_attempted)
        recovery_boundary = None
        recovery_confirmed = False
        recovery_root_failures = []
        try:
            recovery_boundary = boundary_snapshot(runner, uc, plan)
            recovery_root_failures = _root_failures(kernel, uc, plan, runner)
            recovery_confirmed = _recovery_confirmed(
                pre, recovery_boundary, context_restore_attempted,
                not recovery_root_failures)
        except Exception as boundary_error:  # noqa: BLE001 - verification failure is not a restore
            rollback_errors.append('recovery_verify=' + record_bound.bounded_error(boundary_error))
            recovery_boundary = None
            recovery_confirmed = False
        if recovery_root_failures:
            rollback_errors.append('recovery_roots=' + ','.join(recovery_root_failures[:8]))
        restored = bool(model_restored and cpu_verified and recovery_confirmed)
        return fail('apt_mutex_reacquire_transaction_rolled_back' if restored
                    else 'apt_mutex_reacquire_transaction_rollback_failed',
                    stage=stage, error=bounded, original_error=bounded,
                    rollback_error=_recovery_detail(rollback_errors),
                    restoration_confirmed=restored,
                    transaction_committed=False if restored else None,
                    model_restored=model_restored, cpu_restored=cpu_verified,
                    cpu_state=cpu_state, cpu_error=cpu_error,
                    recovery_confirmed=recovery_confirmed,
                    recovery_roots_intact=not recovery_root_failures,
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


def record(runner):
    """Bounded report view of the committed reacquire operations (deduplicated cap)."""
    operations = list(getattr(runner, 'apt_mutex_reacquire_operations', ()))
    if not operations:
        return None
    return {'kind': KIND, 'operation_count': len(operations),
            'capacity': HISTORY_CAPACITY, 'record_schema': RECORD_SCHEMA,
            'record_cap_bytes': record_bound.MAX_RECORD_BYTES,
            'operations': operations,
            'limits': ('unlocked-contended reacquire of the single APT_U:Lock service mutex only; '
                       'no recursion, no waiter, no wake, no guest memory write, no context '
                       'switch; one bounded operation record per commit')}
