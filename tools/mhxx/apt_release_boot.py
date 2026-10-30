"""Opt-in deferred mutex release transaction.

request must run in an SVC hook; apply_transition must run outside emu_start.
No guest instruction executes within apply_transition.
"""
import hashlib

from unicorn import arm_const as arm
from unicorn.unicorn import UcContext

import apt_contended_boot
import apt_mutex_3ds
import apt_owner_primary_cycle_3ds
import apt_owner_primary_cycle_boot
import apt_owner_release_3ds
import apt_owner_release_boot
import apt_release_3ds
import apt_release_context
import exclusive_boot
import thread_boot

PROFILES = ('apt-single-waiter', 'apt-transfer-and-owner-release',
            apt_owner_primary_cycle_3ds.PROFILE)
TRANSFER_KIND = 'mutex_release_transfer'
OWNER_RELEASE_KIND = apt_owner_release_3ds.KIND
PRIMARY_CYCLE_KIND = apt_owner_primary_cycle_3ds.KIND


def _owner_trap(uc, pc, raw, mode, size):
    return {'pc': pc, 'raw_hex': raw.hex(), 'mode': mode, 'size': size,
            'architecture': apt_owner_release_boot.architecture_snapshot(uc)}


def request(runner, uc, pc, raw, mode, size):
    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'guest_resumed': False, **extra}
    if getattr(runner, '_pending_release_transaction', None) is not None:
        return no('release_request_pending')
    try:
        profile = getattr(runner, 'mutex_release', 'none')
        if (profile in PROFILES
                and (runner.kernel is None
                     or runner.kernel.threading != 'create-preempt-core0-page8'
                     or runner.kernel.mutex_waits
                     not in apt_mutex_3ds.CONTENDED_WAIT_PROFILES)):
            return no('release_profile_mismatch')
        if (mode != 'arm' or type(size) is not int or size != 4 or type(pc) is not int
                or pc < 0 or pc > 0xfffffffb or pc % 4 or raw != bytes.fromhex('140000ef')
                or bytes(uc.mem_read(pc, 4)) != raw or uc.reg_read(arm.UC_ARM_REG_PC) != pc
                or uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20):
            return no('invalid_release_trap')
        handle = uc.reg_read(arm.UC_ARM_REG_R0)
        plan = apt_release_3ds.prepare(runner.kernel, handle)
        trap = _owner_trap(uc, pc, raw, mode, size)
        if plan['ok']:
            pending = {'kind': TRANSFER_KIND, 'plan': plan, 'uc': uc, 'pc': pc}
        elif profile == 'apt-transfer-and-owner-release':
            owner_plan = apt_owner_release_3ds.prepare(runner.kernel, handle, trap)
            if not owner_plan['ok']:
                return no('invalid_release_plan',
                          transfer_reason=plan.get('reason'),
                          owner_release_reason=owner_plan.get('reason'))
            pending = {'kind': OWNER_RELEASE_KIND, 'plan': owner_plan, 'uc': uc, 'pc': pc}
        elif profile == apt_owner_primary_cycle_3ds.PROFILE:
            # Strict superset of the accepted owner profile: the OLD owner/no-waiter
            # planner runs first and unchanged; only this exact profile additionally
            # admits the primary/no-waiter/no-Ready-release shape below.
            owner_plan = apt_owner_release_3ds.prepare(runner.kernel, handle, trap)
            if owner_plan['ok']:
                pending = {'kind': OWNER_RELEASE_KIND, 'plan': owner_plan, 'uc': uc, 'pc': pc}
            else:
                cycle_plan = apt_owner_primary_cycle_3ds.prepare(runner.kernel, handle, trap)
                if not cycle_plan['ok']:
                    return no('invalid_release_plan',
                              transfer_reason=plan.get('reason'),
                              owner_release_reason=owner_plan.get('reason'),
                              primary_cycle_reason=cycle_plan.get('reason'))
                # Bind the live UC/runner and the EXACT configured profile into the
                # private roots; apply re-derives them and refuses any change.
                apt_owner_primary_cycle_3ds.bind_runtime(cycle_plan, uc, runner, profile)
                pending = {'kind': PRIMARY_CYCLE_KIND, 'plan': cycle_plan, 'uc': uc, 'pc': pc}
        else:
            return no('invalid_release_plan')
        runner._pending_release_transaction = pending
        uc.emu_stop()
        return {'ok': True, 'guest_resumed': False}
    except Exception:  # noqa: BLE001 - refuse any malformed trap or backend read
        runner._pending_release_transaction = None
        return no('release_request_failed')


def _restore(uc, manager, thread, context, architecture):
    try:
        uc.context_restore(context)
    finally:
        exclusive_boot.context_loaded(manager, thread.thread_id, 'release context load attempted; monitor clear unverified')
    getattr(uc, 'cpr_write')(15, 0, 13, 0, 3, 0, False, architecture['tpidruro'])  # noqa: B009
    getattr(uc, 'cpr_write')(15, 0, 13, 0, 2, 0, False, architecture['tpidrurw'])  # noqa: B009
    actual = thread_boot.snapshot(uc)
    if actual != architecture:
        raise RuntimeError('release context architecture mismatch')
    return actual


def _load_waiter(uc, manager, waiter, staged):
    return _restore(uc, manager, waiter, staged['waiter_context'], staged['waiter_staged'])


def _restore_owner(uc, manager, owner, recovery):
    try:
        _restore(uc, manager, owner, recovery['context'], recovery['architecture'])
        return True
    except Exception:  # noqa: BLE001 - caller must treat rollback as unconfirmed
        return False


def boundary_snapshot(runner, uc, plan, phase):
    """Independently observe live graph, opaque slot hashes and actual CPU at each boundary."""
    view = apt_contended_boot.boundary_snapshot(runner, uc, plan, phase)
    m, owner, waiter, b, wait = (plan[k] for k in ('manager', 'owner', 'waiter', 'backing', 'wait'))
    slots = {}
    for thread in (owner, waiter):
        slots[str(thread.thread_id)] = {
            'thread_identity': id(thread), 'slot_base': thread.slot_base,
            'tls_opaque_sha256': hashlib.sha256(bytes(uc.mem_read(thread.slot_base, thread.slot_size))).hexdigest(),
            'guest_known_mask_hex': bytes(thread.initialized).hex(),
            'kernel_known_mask_hex': bytes(thread.kernel_written).hex()}
    view['stable']['transfer_slots'] = slots
    view['mutex_relation'] = {
        'actual_holder_identity': id(b.holding_owner) if b.holding_owner is not None else None,
        'old_owner_held': b in owner.held_mutexes, 'waiter_held': b in waiter.held_mutexes,
        'waiter_pending': b in waiter.pending_mutexes,
        'wait_object_is_original': m.waits.get(waiter.thread_id) is wait,
        'backing_relation_is_original': m.backing_waiters.get(b, {}).get(waiter.thread_id) is wait,
        'waiter_context_is_original': m.contexts.get(waiter.thread_id) is wait.context,
        'owner_context_sha256': hashlib.sha256(bytes(m.contexts[owner.thread_id])).hexdigest(),
        'waiter_context_sha256': hashlib.sha256(bytes(m.contexts[waiter.thread_id])).hexdigest()}
    view['cpu_architecture'] = thread_boot.snapshot(uc)
    view['host_identity_scope'] = 'identities only correlate objects within this host execution'
    return view


def boundary_checks(pre, post, plan, history):
    """Release-specific delta and independent live-CPU checks; never reuse contention checks."""
    oid, wid = plan['owner'].thread_id, plan['waiter'].thread_id
    a, b = pre['scheduler'], post['scheduler']
    pre_mutex, post_mutex = pre['stable']['mutex'], post['stable']['mutex']
    fixed_mutex = ('identity', 'recursion', 'guest_refs', 'service_owned', 'destroyed')
    components = {key: pre['stable'][key] == post['stable'][key]
                  for key in pre['stable'] if key != 'mutex'}
    components.update({'mutex_' + key: pre_mutex[key] == post_mutex[key] for key in fixed_mutex})
    statuses, priorities = dict(a['status']), dict(a['priorities'])
    statuses.update({oid: 'Ready', wid: 'Running'})
    priorities.update({oid: plan['owner_effective_after'], wid: plan['waiter_effective_after']})
    expected = {**a, 'current_id': wid, 'kernel_thread_id': wid, 'status': statuses,
                'priorities': priorities, 'wait_ids': [tid for tid in a['wait_ids'] if tid != wid],
                'mutex_waiter_ids': [], 'mutex_relation_ids': [], 'waiter_pending_mutex': False,
                'waiter_context_published': False, 'waiter_result_ready': None,
                'mutex_priority': plan['mutex_priority_after']}
    old, new = pre['mutex_relation'], post['mutex_relation']
    preconditions = (a['current_id'] == oid and a['kernel_thread_id'] == oid
                     and a['status'][oid] == 'Running' and a['status'][wid] == 'WaitSynchAny'
                     and a['priorities'][oid] == plan['owner_effective_before']
                     and a['priorities'][wid] == plan['waiter_effective_before']
                     and a['nominal_priorities'][oid] == plan['owner_nominal']
                     and a['nominal_priorities'][wid] == plan['waiter_nominal']
                     and a['mutex_priority'] == plan['mutex_priority_before']
                     and a['waiter_result_ready'] is False and a['waiter_pending_mutex']
                     and a['waiter_context_published'] and a['mutex_waiter_ids'] == [wid]
                     and a['mutex_relation_ids'] == [wid] and wid in a['wait_ids'])
    graph = (pre_mutex['owner_identity'] == id(plan['owner'])
             and post_mutex['owner_identity'] == id(plan['waiter'])
             and pre_mutex['owner_thread_id'] == oid and post_mutex['owner_thread_id'] == wid
             and pre_mutex['recursion'] == post_mutex['recursion'] == 1
             and pre_mutex['owner_held_contains_mutex'] is True
             and post_mutex['owner_held_contains_mutex'] is False
             and old['actual_holder_identity'] == id(plan['owner'])
             and new['actual_holder_identity'] == id(plan['waiter'])
             and old['old_owner_held'] is True and old['waiter_held'] is False
             and old['waiter_pending'] is True and old['wait_object_is_original'] is True
             and old['backing_relation_is_original'] is True and old['waiter_context_is_original'] is True
             and new['old_owner_held'] is False and new['waiter_held'] is True
             and new['waiter_pending'] is False and new['wait_object_is_original'] is False
             and new['backing_relation_is_original'] is False and new['waiter_context_is_original'] is False)
    return {'stable_components': components, 'stable_fields_equal': all(components.values()),
            'preconditions': preconditions, 'scheduler_exact_release_delta': b == expected,
            'mutex_identity_and_transfer': graph,
            'pre_cpu_matches_live_trap': pre['cpu_architecture'] == history['owner_live_trap'],
            'post_cpu_matches_fresh_actual_load': post['cpu_architecture'] == history['waiter_actual_architecture'],
            'post_cpu_matches_staged_wake': post['cpu_architecture'] == history['waiter_staged_not_executed']}


def apply_transition(runner, uc):
    pending = getattr(runner, '_pending_release_transaction', None)
    runner._pending_release_transaction = None
    if isinstance(pending, dict) and pending.get('kind') == OWNER_RELEASE_KIND:
        return apt_owner_release_boot.apply_transition(runner, uc, pending)
    if isinstance(pending, dict) and pending.get('kind') == PRIMARY_CYCLE_KIND:
        return apt_owner_primary_cycle_boot.apply_transition(runner, uc, pending)
    if not isinstance(pending, dict) or pending.get('uc') is not uc:
        return {'ok': False, 'reason': 'missing_release_request', 'guest_resumed': False}
    plan, pc = pending['plan'], pending['pc']
    try:
        pre = boundary_snapshot(runner, uc, plan, 'pre_release_owner_trap')
    except Exception as error:  # noqa: BLE001 - observer is before staging and model writes
        return {'ok': False, 'reason': 'release_precommit_observation_failed', 'terminal': True,
                'transaction_committed': False, 'guest_resumed': False, 'error': str(error)}
    staged = apt_release_context.stage(runner.kernel, uc, plan, pc)
    if not staged.get('ok'):
        return {'ok': False, 'reason': staged.get('reason'), 'stage_failure': True,
                'restoration_confirmed': staged.get('restoration_confirmed', False),
                'terminal': True, 'guest_resumed': False}
    try:
        architecture = thread_boot.snapshot(uc)
        if architecture != staged['owner_before']:
            raise RuntimeError('live owner changed after staging')
        context = uc.context_save()
        if not isinstance(context, UcContext):
            raise TypeError('invalid recovery context')
    except Exception as error:  # noqa: BLE001 - model untouched; recovery capture not established
        return {'ok': False, 'reason': 'release_recovery_capture_failed', 'terminal': True,
                'restoration_confirmed': False, 'guest_resumed': False, 'error': str(error)}
    outcome = apt_release_3ds._commit_model(runner.kernel, uc, plan, staged,
                                             {'context': context, 'architecture': architecture})
    if not outcome.get('ok'):
        return outcome
    post = checks = None
    try:
        post = boundary_snapshot(runner, uc, plan, 'post_release_waiter_loaded_before_guest')
        checks = boundary_checks(pre, post, plan, outcome['history'])
        if not all(value for key, value in checks.items() if key != 'stable_components'):
            raise RuntimeError('release boundary invariant failed: ' + str(checks))
        outcome['history'].update({'boundary_pre': pre, 'boundary_post': post, 'boundary_checks': checks})
    except Exception as error:  # noqa: BLE001 - real CPU and model already committed, never claim rollback
        return {'ok': False, 'reason': 'release_postcommit_observation_failed', 'terminal': True,
                'transaction_committed': True, 'context_loaded': True, 'guest_resumed': False,
                'selected_thread_id': plan['waiter'].thread_id, 'boundary_pre': pre,
                'boundary_post': post, 'boundary_checks': checks, 'error': str(error)}
    return outcome


def record_success(runner, outcome):
    """Publish bounded serializable evidence after the graph/CPU commit."""
    from copy import deepcopy

    history = deepcopy(outcome['history'])
    owner = history['owner_thread_id']
    waiter = history['waiter_thread_id']
    owner_pc = history['owner_staged_not_executed']['gpr']['pc']
    waiter_pc = history['waiter_staged_not_executed']['gpr']['pc']
    manager = runner.kernel.thread_manager
    record = {'history': history, 'result_staged': True, 'guest_resumed_at_commit': False,
              'selected_thread_id': manager.current_id, 'status_at_commit': dict(manager.status),
              'result_consumed_at_commit': False, 'exclusive_monitor_clear_verified': False,
              'observers': [{'thread_id': owner, 'expected_initial_pc': owner_pc, 'instructions': []},
                            {'thread_id': waiter, 'expected_initial_pc': waiter_pc, 'instructions': []}]}
    if len(runner.release_transactions) >= 8:
        raise RuntimeError('release evidence capacity exceeded after commit')
    runner.release_transactions.append(record)


def observe(runner, uc, pc, size):
    """Capture bounded native hooks scoped to each actual thread.

    The owner/no-waiter kind is observed through the strong live-object binding in
    ``apt_owner_release_boot`` (actual owner ThreadState + ThreadManager + this UC
    + live TPIDRURO), never through a bare numeric thread id.  The primary-cycle
    kind has its OWN strong binding in ``apt_owner_primary_cycle_boot`` (same
    strength, separate registry).  The legacy transfer kind keeps its exact
    previous numeric-id behaviour and is never handed to either strong observer.
    """
    try:
        apt_owner_release_boot.observe(runner, uc, pc, size)
        if runner.stopped:
            return
        apt_owner_primary_cycle_boot.observe(runner, uc, pc, size)
        if runner.stopped:
            return
        manager = runner.kernel.thread_manager
        tid = manager.current_id
        for transaction in runner.release_transactions:
            if transaction.get('kind') in (apt_owner_release_3ds.KIND, PRIMARY_CYCLE_KIND):
                continue
            for observer in transaction['observers']:
                if observer['thread_id'] != tid:
                    continue
                instructions = observer['instructions']
                if instructions and 'next_readback' not in instructions[-1]:
                    instructions[-1]['next_readback'] = thread_boot.snapshot(uc)
                    instructions[-1]['next_pc'] = pc
                if len(instructions) < 2 and (instructions or pc == observer['expected_initial_pc']):
                    instructions.append({'pc': pc, 'raw_hex': bytes(uc.mem_read(pc, size)).hex(),
                                         'thread_id': tid, 'before': thread_boot.snapshot(uc),
                                         'hook_count': runner.count})
    except Exception as error:  # noqa: BLE001 - committed transaction; terminate without inventing evidence
        runner.stop('release_observer_failed', {'terminal': True, 'transaction_committed': True,
                                                'error': str(error)})
