"""Deferred APT mutex context transaction, with no restoration in the hook."""
import hashlib
from copy import deepcopy

import apt_contended_3ds as model
import exclusive_boot
import notification_boot
import thread_boot
from unicorn import arm_const as arm


def boundary_snapshot(runner, uc, plan, phase):
    """Freeze only bounded, cycle-free state at the live transaction boundary."""
    k, m = runner.kernel, plan['manager']
    shared = notification_boot.conserved_state(runner, uc)
    if shared.get('tls_readable_bytes') != k.thread_state.slot_size:
        raise RuntimeError('current TLS snapshot incomplete')
    stable_keys = ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                   'resource_backing_sha256', 'physical_pool_sha256', 'mutex_registry_sha256',
                   'tid_allocator')
    handles = k.handles
    entry = k.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry else None
    service = k.srv_service()
    registry = service.notification_registry if service else None
    peers = {}
    for tid, wait in m.waits.items():
        if tid == plan['waiter'].thread_id:
            continue
        ts = m.threads[tid]
        peers[str(tid)] = {'context_sha256': hashlib.sha256(bytes(m.contexts[tid])).hexdigest(),
                           'context_is_wait_context': m.contexts[tid] is wait.context,
                           'tls_opaque_sha256': hashlib.sha256(bytes(uc.mem_read(ts.slot_base, ts.slot_size))).hexdigest(),
                           'guest_known_mask_hex': bytes(ts.initialized).hex(),
                           'kernel_known_mask_hex': bytes(ts.kernel_written).hex(),
                           'wait': wait.as_record()}
    b = plan['backing']
    def port_record(port):
        return {'identity': id(port), 'backend_identity': id(port.server_backend),
                'active': port.active_sessions, 'open': port.open_sessions, 'maximum': port.max_sessions,
                'total_connections': port.total_connections, 'refused': port.refused_connections,
                'rollbacks': port.rollbacks,
                'sessions': [{'client_identity': id(client), 'server_identity': id(server),
                              'client_handle': client.handle, 'client_closed': client.closed,
                              'server_closed': server.closed} for client, server in port.sessions],
                'pending_server_identities': [id(server) for server in port.pending_sessions]}

    namespace = {'capacity': handles.capacity, 'created': handles.created, 'closed': handles.closed,
                 'open': handles.open_count, 'next_handle': handles._next_handle,
                 'objects': [{'handle': key, 'type': type(ref).__name__, 'identity': id(ref),
                              'closed': ref.closed, 'backing_identity': id(ref.backing) if getattr(ref, 'backing', None) is not None else None,
                              'backing_type': type(ref.backing).__name__ if getattr(ref, 'backing', None) is not None else None,
                              'backing_guest_refs': getattr(getattr(ref, 'backing', None), 'guest_refs', None),
                              'owner_pid': getattr(ref, 'owner_pid', None),
                              'server_session_identity': id(ref.server_session) if getattr(ref, 'server_session', None) is not None else None}
                             for key, ref in sorted(handles.objects.items())],
                 'named_ports': {name: port_record(port) for name, port in sorted(k.named_ports.items())},
                 'service_ports': {name: port_record(item.transport)
                                   for name, item in sorted(k.service_registry.items())}}
    snapshot = {'phase': phase, 'source': 'live outside emu_start; opaque TLS hashes do not imply known bytes',
                'stable': {'conserved': {key: shared.get(key) for key in stable_keys},
                           'event_registry': k.event_registry.as_record() if k.event_registry else None,
                           'event_registry_next_id': k.event_registry.next_object_id if k.event_registry else None,
                           'mutex_registry_next_id': k.mutex_registry.next_object_id if k.mutex_registry else None,
                           'apt_application': backend.application.as_record() if backend and backend.application else None,
                           'apt_event_identities': ([id(backend.application.notification_event),
                                                     id(backend.application.parameter_event)]
                                                    if backend and backend.application else None),
                           'handles': namespace,
                           'sm_registry': registry.as_record() if registry else None,
                           'sm_semaphore_identities': ({str(pid): id(process.semaphore)
                                                       for pid, process in registry.records.items()}
                                                      if registry else None),
                           'blocked_peers': peers,
                           'mutex': {'identity': id(b), 'owner_thread_id': b.holding_owner.thread_id if b.holding_owner else None,
                                     'owner_identity': id(b.holding_owner) if b.holding_owner else None,
                                     'recursion': b.recursion, 'guest_refs': b.guest_refs,
                                     'service_owned': b.service_owned, 'destroyed': b.destroyed,
                                     'owner_held_contains_mutex': b in plan['owner'].held_mutexes}},
                'scheduler': {'current_id': m.current_id, 'kernel_thread_id': k.thread_state.thread_id,
                              'status': dict(m.status), 'priorities': dict(m.priorities),
                              'nominal_priorities': dict(m.nominal_priorities),
                              'wait_ids': sorted(m.waits), 'mutex_waiter_ids': [t.thread_id for t in b.waiters],
                              'mutex_relation_ids': sorted(m.backing_waiters.get(b, {})),
                              'waiter_pending_mutex': b in plan['waiter'].pending_mutexes,
                              'waiter_context_published': (plan['waiter'].thread_id in m.waits and
                                  m.contexts.get(plan['waiter'].thread_id) is m.waits[plan['waiter'].thread_id].context),
                              'waiter_result_ready': (m.waits[plan['waiter'].thread_id].result_ready
                                                      if plan['waiter'].thread_id in m.waits else None),
                              'mutex_priority': b.priority}}
    return deepcopy(snapshot)


def boundary_checks(pre, post, plan):
    """Check stable fields and the exact supported scheduler/mutex delta."""
    a, b = pre['scheduler'], post['scheduler']
    tid, oid = plan['waiter'].thread_id, plan['owner'].thread_id
    statuses, priorities = dict(a['status']), dict(a['priorities'])
    statuses.update({tid: 'WaitSynchAny', oid: 'Running'})
    priorities[oid] = plan['owner_effective_after']
    expected = {**a, 'current_id': oid, 'kernel_thread_id': oid, 'status': statuses,
                'priorities': priorities, 'wait_ids': sorted(a['wait_ids'] + [tid]),
                'mutex_waiter_ids': [tid], 'mutex_relation_ids': [tid], 'waiter_pending_mutex': True,
                'waiter_context_published': True, 'waiter_result_ready': False,
                'mutex_priority': plan['mutex_priority_after']}
    return {'stable_fields_equal': pre['stable'] == post['stable'],
            'scheduler_exact_supported_delta': b == expected,
            'preconditions': (a['current_id'] == tid and a['kernel_thread_id'] == tid
                              and a['status'][tid] == 'Running' and a['status'][oid] == 'Ready'
                              and a['priorities'][oid] == plan['owner_effective_before']
                              and a['mutex_priority'] == plan['mutex_priority_before']
                              and not a['mutex_waiter_ids'] and not a['mutex_relation_ids']
                              and not a['waiter_pending_mutex'] and not a['waiter_context_published']
                              and a['waiter_result_ready'] is None and tid not in a['wait_ids']),
            'stable_components': {key: pre['stable'][key] == post['stable'][key] for key in pre['stable']}}


def request(runner, uc, pc, raw, mode, size):
    """Hook phase: validate and stop; never write architectural state."""
    handle = uc.reg_read(arm.UC_ARM_REG_R0)
    low, high = uc.reg_read(arm.UC_ARM_REG_R2), uc.reg_read(arm.UC_ARM_REG_R3)
    plan = model.prepare(runner.kernel, handle, low, high, mode, size)
    if not plan['ok']:
        runner.stop('contended_wait_failclosed', {'pc': pc, **plan})
        uc.emu_stop()
        return plan
    if (raw != bytes.fromhex('240000ef') or pc != uc.reg_read(arm.UC_ARM_REG_PC)
            or bytes(uc.mem_read(pc, 4)) != raw):
        refused = {'ok': False, 'reason': 'not_arm_svc24_trap', 'result_ready': False}
        runner.stop('contended_wait_failclosed', {'pc': pc, **refused})
        uc.emu_stop()
        return refused
    runner.pending_apt_contention = {'plan': plan, 'pc': pc, 'raw': raw.hex()}
    uc.emu_stop()
    return {'ok': True, 'result_ready': False}


def apply_transition(runner, uc):
    """Outside emu_start, commit graph and restore exactly this child's parent epoch."""
    pending = getattr(runner, 'pending_apt_contention', None)
    runner.pending_apt_contention = None
    if not pending:
        return {'ok': False, 'reason': 'missing_pending', 'result_ready': False}
    k, plan = runner.kernel, pending['plan']
    m, waiter, owner, backing = (plan[x] for x in ('manager', 'waiter', 'owner', 'backing'))
    tid, oid = waiter.thread_id, owner.thread_id
    before = (dict(m.waits), dict(m.backing_waiters), dict(m.contexts), dict(m.status),
              dict(m.priorities), list(m.mutex_reschedules), backing.waiters,
              set(waiter.pending_mutexes), backing.priority, m.current_id, k.thread_state)
    child = None
    child_arch = None
    stage = 'save_child'
    try:
        child_arch = thread_boot.snapshot(uc)
        child = uc.context_save()  # obtained here, from this UC, never supplied by caller
        regs = child_arch['gpr']
        if (regs['pc'] != pending['pc'] or regs['r0'] != plan['handle']
                or regs['r2'] != 0xffffffff or regs['r3'] != 0xffffffff
                or child_arch['tpidruro'] != waiter.slot_base):
            raise RuntimeError('child trap state changed')
        epochs = [t for t in m.transitions if t['to_thread_id'] == tid]
        if len(epochs) != 1 or m.creation_context_archives_by_child.get(tid) is not plan['owner_context']:
            raise RuntimeError('missing child creation epoch')
        expected = epochs[0]['parent_saved_context']['architecture']
        expected_parent_architecture = deepcopy(expected)
        try:
            pre_observation = boundary_snapshot(runner, uc, plan, 'pre_commit_child_trap_saved')
        except Exception as error:  # noqa: BLE001 - read-only failure; CPU/model untouched
            failure = {'ok': False, 'reason': 'contended_precommit_observation_failed',
                       'error': str(error), 'terminal': True, 'transaction_committed': False,
                       'result_ready': False, 'cpu_and_model_untouched': True}
            runner.stop(failure['reason'], failure)
            return failure
        stage = 'commit_model'
        committed = model.commit(k, plan, uc, child, pending['pc'])
        if not committed['ok']:
            raise RuntimeError('model commit refused: ' + committed['reason'])
        stage = 'restore_parent'
        try:
            uc.context_restore(plan['owner_context'])
        finally:
            exclusive_boot.context_loaded(m, oid, 'parent restore attempted; monitor clear unverified')
        uc.cpr_write(15, 0, 13, 0, 3, 0, False, owner.slot_base)
        actual_parent_architecture = thread_boot.snapshot(uc)
        if actual_parent_architecture != expected:
            raise RuntimeError('parent architecture does not match child creation epoch')
        m.status[oid] = 'Running'
        m.current_id = oid
        k.thread_state = owner
        committed['decision']['context_loaded'] = True
        committed['decision']['expected_parent_architecture'] = expected_parent_architecture
        committed['decision']['actual_parent_architecture'] = actual_parent_architecture
        committed['decision']['parent_architecture_equal'] = True
        committed['decision']['boundary_pre'] = pre_observation
        try:
            post_observation = boundary_snapshot(runner, uc, plan, 'post_commit_owner_loaded_before_guest')
            checks = boundary_checks(pre_observation, post_observation, plan)
            committed['decision']['boundary_post'] = post_observation
            committed['decision']['boundary_checks'] = checks
            if not all(checks.values()):
                raise RuntimeError('boundary invariants failed')
        except Exception as error:  # noqa: BLE001 - transaction already committed; do not roll back
            failure = {'ok': False, 'reason': 'contended_postcommit_observation_failed',
                       'error': str(error), 'terminal': True, 'transaction_committed': True,
                       'owner_context_loaded': True, 'child_wait_published': True,
                       'current_thread_id': m.current_id, 'result_ready': False}
            runner.stop(failure['reason'], failure)
            return failure
        return {'ok': True, 'wait': committed['wait'], 'selected_owner': owner,
                'result_ready': False, 'context_loaded': True, 'guest_resumed': False,
                'parent_architecture': expected, 'epoch_child_id': tid}
    except Exception as error:  # noqa: BLE001 - terminal rollback on any backend/model failure
        model_restored = False
        try:
            for target, saved in zip((m.waits, m.backing_waiters, m.contexts, m.status, m.priorities), before[:5]):
                target.clear()
                target.update(saved)
            m.mutex_reschedules[:] = before[5]
            backing.waiters = before[6]
            waiter.pending_mutexes.clear()
            waiter.pending_mutexes.update(before[7])
            backing.priority, m.current_id, k.thread_state = before[8:11]
            model_restored = (m.waits == before[0] and m.backing_waiters == before[1]
                              and m.contexts == before[2] and m.status == before[3]
                              and m.priorities == before[4] and m.mutex_reschedules == before[5]
                              and backing.waiters is before[6] and waiter.pending_mutexes == before[7]
                              and backing.priority == before[8] and m.current_id == before[9]
                              and k.thread_state is before[10])
        except Exception:  # noqa: BLE001 - unable to attest restoration
            model_restored = False
        cpu_restored = False
        if child is not None:
            try:
                try:
                    uc.context_restore(child)
                finally:
                    exclusive_boot.context_loaded(m, tid, 'child rollback attempted; monitor clear unverified')
                if child_arch is not None:
                    uc.cpr_write(15, 0, 13, 0, 3, 0, False, child_arch['tpidruro'])
                    uc.cpr_write(15, 0, 13, 0, 2, 0, False, child_arch['tpidrurw'])
                cpu_restored = thread_boot.snapshot(uc) == child_arch
            except Exception:  # noqa: BLE001 - unable to attest backend rollback
                cpu_restored = False
        restored = model_restored and cpu_restored
        failure = {'ok': False, 'reason': ('contended_context_failed' if restored
                                           else 'contended_context_rollback_failed'),
                   'stage': stage, 'error': str(error), 'restoration_confirmed': restored,
                   'result_ready': False, 'terminal': True}
        runner.stop(failure['reason'], failure)
        return failure
