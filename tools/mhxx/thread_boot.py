"""Deferred single-core context transaction: never context_restore in a hook."""
from __future__ import annotations

import copy
import hashlib
import json
from collections import deque

from unicorn import arm_const as arm

import exclusive_boot
import handle_boot
import kernel_3ds
import notification_boot
import thread_creation_transaction as creation_tx
import watch_boot

D_REGS = tuple(getattr(arm, f'UC_ARM_REG_D{i}') for i in range(16))  # ARM11 VFPv2, not D16..31


def snapshot(uc):
    return {'gpr': handle_boot.registers(uc),
            'd0_d15': [uc.reg_read(reg) for reg in D_REGS],
            'fpscr': uc.reg_read(arm.UC_ARM_REG_FPSCR), 'fpexc': uc.reg_read(arm.UC_ARM_REG_FPEXC),
            'fpsid': uc.reg_read(arm.UC_ARM_REG_FPSID),
            'cpacr': uc.cpr_read(15, 0, 1, 0, 2, 0, False),
            'tpidruro': uc.cpr_read(15, 0, 13, 0, 3, 0, False),
            'tpidrurw': uc.cpr_read(15, 0, 13, 0, 2, 0, False)}


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True).encode()).hexdigest()


# refusal/stage/recovery-capture reasons where the model commit demonstrably never began;
# every other unknown or unconfirmed-rollback outcome keeps commit status unknown (None).
_RELEASE_PRECOMMIT_REASONS = frozenset((
    'release_request_pending', 'release_profile_mismatch', 'invalid_release_trap',
    'invalid_release_plan', 'release_request_failed', 'release_request_refused',
    'missing_release_request', 'release_recovery_capture_failed',
    'invalid_input', 'stale_plan', 'invalid_live_trap',
    'invalid_model_input', 'invalid_stage_receipt', 'model_snapshot_failed'))


def release_commit_status(outcome):
    """Commit status of a failed release outcome; pure metadata mapping, not real-Runner evidence.

    An explicit 'transaction_committed' key is preserved verbatim (True, False or an explicit
    None); only when the key is absent is the status derived: False for a verified full
    rollback or a known pre-commit refusal, None for any other unknown or unconfirmed
    rollback outcome.
    """
    if 'transaction_committed' in outcome:
        return outcome['transaction_committed']
    return False if (outcome.get('restoration_confirmed') is True
                    or outcome.get('reason') in _RELEASE_PRECOMMIT_REASONS) else None


def context_record(context, state):
    return {'architecture': state, 'architecture_sha256': digest(state),
            'unicorn_context_bytes': len(bytes(context)),
            'unicorn_context_sha256': hashlib.sha256(bytes(context)).hexdigest()}


class OwnedEvents(deque):
    def __init__(self, source, kernel):
        super().__init__(source, maxlen=source.maxlen)
        self.kernel = kernel

    def append(self, value):
        ts = self.kernel.thread_state
        super().append({'thread_id': ts.thread_id if ts is not None else None, **value})


def request(runner, uc, pc, raw, mode, size):
    kernel = runner.kernel
    manager = kernel.thread_manager
    names = ('priority', 'entry', 'arg', 'stack', 'processor')
    regs = (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2, arm.UC_ARM_REG_R3, arm.UC_ARM_REG_R4)
    inputs = {key: uc.reg_read(reg) for key, reg in zip(names, regs, strict=True)}
    plan = manager.validate(kernel, inputs)
    if runner.cpu_model_record.get('actual_model_id') != arm.UC_CPU_ARM_11MPCORE or mode != 'arm':
        plan = {'ok': False, 'reason': 'unsupported_cpu_or_mode', 'inputs': inputs}
    if not plan['ok']:
        runner.stop('thread_creation_failclosed', {'pc': pc, 'bytes': raw.hex(), **plan})
        return
    runner.pending_thread_transition = {'pc': pc, 'raw': raw.hex(), 'mode': mode, 'size': size, 'plan': plan}
    uc.emu_stop()  # not a terminal stop; transaction is outside emu_start


def apply_transition(runner, uc, *, tls_allocation='none'):
    """Internal stopped-engine boundary; tls_allocation is NOT a public CLI policy."""
    pending = runner.pending_thread_transition
    runner.pending_thread_transition = None
    kernel = runner.kernel
    manager = kernel.thread_manager
    plan = pending['plan']
    tx = None
    original = None
    original_state = None
    original_allocator = None
    handles = kernel.handles
    stage = 'recovery_capture'
    try:
        tx = creation_tx.Creation(runner, uc, plan)
        original_state = snapshot(uc)
        tx.architecture = original_state
        original_allocator = kernel.thread_id_allocator.as_record()
        stage = 'original_context_save'
        original = uc.context_save()
        tx.original = original
        creation_tx.checkpoint(tx, stage)
        before_shared = notification_boot.conserved_state(runner, uc)
        if original_state['gpr']['pc'] != pending['pc']:
            raise RuntimeError('backend did not stop on original SVC')
        for address, size, perm in ((plan['entry'], 4, 4), (plan['stack'] - 8, 8, 3), (plan['tls_base'], 0x200, 3)):
            if not any(lo <= address and address + size <= hi + 1 and access & perm == perm
                       for lo, hi, access in uc.mem_regions()):
                raise RuntimeError('engine mapping/permission prerequisite changed')
        stage = 'parent_return_context'
        tx.cpu_touched = True
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_R1, plan['next_handle'])
        uc.reg_write(arm.UC_ARM_REG_PC, pending['pc'] + pending['size'])
        parent_state = snapshot(uc)
        parent_context = uc.context_save()
        stage = 'child_context_prepare'
        uc.reg_write(arm.UC_ARM_REG_CPSR, 0x10)  # ResetThreadContext USER32MODE, ARM only
        for name, reg in zip(handle_boot.memory_boot._REG_NAMES, handle_boot.memory_boot._REG_IDS, strict=True):
            if name != 'cpsr':
                uc.reg_write(reg, 0)  # explicit host policy for otherwise unspecified GPR/LR
        uc.reg_write(arm.UC_ARM_REG_R0, plan['arg'])
        uc.reg_write(arm.UC_ARM_REG_SP, plan['stack'])
        uc.reg_write(arm.UC_ARM_REG_PC, plan['entry'])
        for reg in D_REGS:
            uc.reg_write(reg, 0)  # host reset policy, never parent's garbage
        uc.reg_write(arm.UC_ARM_REG_FPSCR, 0x03C00000)
        uc.reg_write(arm.UC_ARM_REG_FPEXC, 0x40000000)  # explicit kernel-enabled-vfp policy
        uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0)
        uc.cpr_write(15, 0, 13, 0, 3, 0, False, plan['tls_base'])
        child_state = snapshot(uc)
        child_context = uc.context_save()
        stage = 'restore_parent_after_prepare'
        uc.context_restore(original)
        if snapshot(uc) != original_state:
            raise RuntimeError('parent context restore verification failed')
        child = kernel_3ds.ThreadState(plan['tls_base'], plan['thread_id'], plan['slot_index'],
            {'source': 'CreateThread deferred kernel transaction', 'allocated_at': 'commit after backend preparation',
             'not_a_handle': 'new ThreadState identity, not a duplicate of primary'})
        child.fp_context = {'policy': 'new Thread ResetThreadContext + explicit host VFP reset',
                            'fpscr': 0x03C00000, 'd_registers': 16, 'fpexc': 0x40000000}
        stage = 'candidate_reservation'
        tx.reserve_candidate(child)
        stage = 'tls_allocation'
        tx.initialize_tls(tls_allocation)
        ref = kernel_3ds.ThreadRef(child, 0, pending['pc'], runner.count)
        ref.identity['backing_owner'] = 'Kernel ThreadManager (new context, not a clone)'
        stage = 'handle_allocation'
        creation_tx.checkpoint(tx, stage)
        obj = handles.allocate('ThreadRef', pending['pc'], runner.count, session=ref)
        handle = obj.handle
        if handle != plan['next_handle']:
            raise RuntimeError('opaque namespace changed during synchronous transaction')
        stage = 'restore_child_context'
        uc.context_restore(child_context)
        if snapshot(uc) != child_state:
            raise RuntimeError('child context restore verification failed')
        stage = 'publication_and_observers'
        _publish_creation(runner, uc, pending, tx, child, ref, parent_context, parent_state,
                          child_context, child_state, original_state, before_shared)
        stage = 'commit_verification'
        creation_tx.checkpoint(tx, stage)
        tx.verify_publication(child, ref, parent_context, child_context, child_state)
        # Linearization point: no guest instruction has run, all observations
        # and the complete CPU/identity graph have succeeded and been read back.
        tx.committed = True
    except Exception as error:  # noqa: BLE001 - every pre-commit failure requires attested recovery
        rollback_error = None
        restored = False
        try:
            if tx is not None:
                tx.rollback()
                restored = True
        except Exception as recovery:  # noqa: BLE001 - never claim an unverified rollback
            rollback_error = str(recovery)
        reason = 'thread_context_prepare_failed' if restored else 'context_rollback_failed'
        detail = {'pc': pending['pc'], 'bytes': pending['raw'], 'reason': reason, 'stage': stage,
                  'checkpoint': tx.stage if tx is not None else None,
                  'error': str(error), 'rollback_attempted': tx is not None,
                  'restoration_confirmed': restored, 'rollback_error': rollback_error,
                  'transaction_committed': False if restored else None,
                  'terminal': True, 'terminal_mismatch': not restored, 'allocator_before': original_allocator}
        try:
            detail['allocator_after'] = kernel.thread_id_allocator.as_record()
        except Exception as reporting:  # noqa: BLE001 - pure reporting must not hide recovery outcome
            detail['allocator_after'] = {'unavailable': str(reporting)}
        try:
            detail['actual_architecture'] = snapshot(uc)
        except Exception:  # noqa: BLE001 - reporting cannot attest an unavailable CPU
            detail['actual_architecture'] = None
        if tx is not None and tx.cpu_touched:
            # A restored context does not prove clearing the backend monitor.
            # Preserve the original guard container identity, but revoke trust.
            guard = manager.exclusive
            try:
                exclusive_boot.context_loaded(manager, manager.current_id, 'creation recovery attempted; exclusive monitor unverified')
            except Exception as recovery:  # noqa: BLE001 - cannot attest the guard on an unexpected failure
                reason = 'context_rollback_failed'
                detail.update({'reason': reason, 'transaction_committed': None, 'restoration_confirmed': False,
                               'terminal_mismatch': True, 'guard_recovery_error': str(recovery)})
                manager.exclusive_pending = None
                manager.exclusive = {'trusted': False, 'backend_monitor_clear_verified': False,
                                     'reason': 'creation recovery guard unknown'}
            guard.clear()
            guard.update(manager.exclusive)
            manager.exclusive = guard
        runner.stop(reason, detail)


def _publish_creation(runner, uc, pending, tx, child, ref, parent_context, parent_state,
                      child_context, child_state, original_state, before_shared):
    kernel, manager, plan = runner.kernel, runner.kernel.thread_manager, pending['plan']
    handle = ref.handle
    creation_tx.checkpoint(tx, 'tid_allocation')
    tid = kernel.thread_id_allocator.allocate()
    if tid != child.thread_id:
        raise RuntimeError('thread identity allocator changed during transaction')
    creation_tx.checkpoint(tx, 'before_publication')
    runner.primary_thread_context_snapshot = runner._thread_context_record()
    manager.contexts[manager.current_id] = parent_context
    manager.creation_context_archives[manager.current_id] = parent_context
    manager.creation_context_archives_by_child[tid] = parent_context
    # The runner's last completed MRC belongs to the previous execution scope.
    manager.last_observed_mrc = runner.mrc_executed
    manager.call_candidates_by_thread[manager.current_id] = list(runner.call_candidates)
    manager.caller_events_by_thread[manager.current_id] = [dict(e) for e in runner.events
                                                          if e.get('thread_id') == manager.current_id]
    manager.contexts[tid] = child_context
    manager.status[manager.current_id] = 'Ready'
    manager.status[tid] = 'Running'
    manager.threads[tid] = child
    manager.priorities[tid] = plan['priority']
    manager.nominal_priorities[tid] = plan['priority']
    parent_id = manager.current_id
    creation_tx.checkpoint(tx, 'model_published')
    manager.current_id = tid
    kernel.thread_state = child
    creation_tx.checkpoint(tx, 'owner_published')
    exclusive_boot.context_loaded(manager, tid, 'child context loaded; backend exclusive clear unverified')
    creation_tx.checkpoint(tx, 'before_observers')
    suffix = bytes.fromhex('00209de5001082e504d08de204409de41eff2fe1')
    outptr = None
    if watch_boot.read(uc, pending['pc'] + 4, len(suffix)) == suffix:
        data = watch_boot.read(uc, original_state['gpr']['sp'], 4)
        outptr = int.from_bytes(data, 'little') if len(data) == 4 else None
    parent_output = {'address': outptr, 'status': 'NativeOutStorePending', 'store_pc': pending['pc'] + 8,
                     'instruction_bytes': '001082e5', 'owner_thread_id': parent_id,
                     'hle_wrote_output': False}
    if outptr is not None:
        parent_output['before_bytes_hex'] = watch_boot.read(uc, outptr, 4).hex()
        watch = {'address': outptr, 'buffer': 'CreateThread_parent_outptr', 'field': 'thread_handle',
                 'offset': 0, 'expected_value': handle, 'captures': []}
        runner.watch_scope.bind(watch, runner.count, (pending['pc'] + 8, bytes.fromhex('001082e5')),
                               key=('CreateThread parent', outptr))
        parent_output['watch'] = watch
    for watch in tuple(runner.watch_scope.active):
        runner.watch_scope.close(watch, 'owner_descheduled')
    runner.watch_scope.active = []
    runner.watch_scope.owner_thread_id = tid
    runner.call_candidates = []  # parent call chain is not the child's call stack
    transition = {'svc_pc': pending['pc'], 'opcode': pending['raw'], 'observation': runner.count,
        'from_thread_id': parent_id, 'to_thread_id': tid, 'handle': handle, 'plan': plan,
        'parent_return_status': 'ParentReturnStaged', 'parent_output': parent_output,
        'parent_saved_context': context_record(parent_context, parent_state),
        'child_initial_context': context_record(child_context, child_state),
        'primary_tls_at_creation': copy.deepcopy(manager.thread_record(manager.primary)),
        'child_tls_at_creation': copy.deepcopy(manager.thread_record(child)),
        'shared_state_before': before_shared,
        'note': 'all GPR/LR and D0..15 reset by explicit host policy; CPSRUSER/arg/PC/SP and FPSCR from reference; no stack size inferred'}
    if tx.tls_record is not None:
        transition['tls_allocation'] = copy.deepcopy(tx.tls_record)
    primary_tls = watch_boot.read(uc, manager.primary.slot_base, manager.primary.slot_size)
    transition['primary_tls_bytes_sha256_after_creation'] = hashlib.sha256(primary_tls).hexdigest()
    transition['primary_tls_bytes_unchanged_by_creation'] = (transition['primary_tls_bytes_sha256_after_creation']
                                                           == before_shared['tls_bytes_sha256'])
    after_shared = notification_boot.conserved_state(runner, uc)
    transition['conserved_state_checks'] = {key: before_shared[key] == after_shared[key]
        for key in ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls', 'resource_backing_sha256',
                    'physical_pool_sha256', 'mutex_registry_sha256')}
    creation_tx.checkpoint(tx, 'observers_prepared')
    manager.transitions.append(transition)
    creation_tx.checkpoint(tx, 'transition_recorded')
    runner.events.append({'pc': pending['pc'], 'kind': 'thread_preemption', 'thread_id': parent_id,
                          'current_after_thread_id': tid, 'from_thread_id': parent_id,
                          'to_thread_id': tid, 'entry': plan['entry'], 'parent_return_staged': True})
    creation_tx.checkpoint(tx, 'event_recorded')


def run_engine(runner, uc, entry):
    kernel = runner.kernel
    if kernel is None or kernel.thread_manager is None:
        # No ThreadManager: the ONLY deferred work admitted here is the ndm:u
        # stopped-engine transaction (the accepted APT transactions require the
        # real manager and keep their own path below).
        import fs_priority_boot
        import fs_registration_boot
        import fs_service_boot
        import ndm_daemons_boot
        import ndm_service_boot
        while not runner.stopped and runner.count < runner.max_instructions:
            uc.emu_start(entry, 0, 0, runner.max_instructions - runner.count)
            if runner.stopped:
                return
            pending = (getattr(runner, '_pending_ndm_get', None)
                       or getattr(runner, '_pending_ndm_close', None)
                       or getattr(runner, '_pending_ndm_daemons', None)
                       or getattr(runner, '_pending_fs_user_get', None)
                       or getattr(runner, '_pending_fs_user_close', None)
                       or getattr(runner, '_pending_fs_user_registration', None)
                       or getattr(runner, '_pending_fs_user_priority', None))
            if pending is None:
                return
            daemons = getattr(runner, '_pending_ndm_daemons', None) is not None
            fs_user = (getattr(runner, '_pending_fs_user_get', None) is not None
                       or getattr(runner, '_pending_fs_user_close', None) is not None)
            registration = (getattr(runner, '_pending_fs_user_registration', None)
                            is not None)
            priority = (getattr(runner, '_pending_fs_user_priority', None)
                        is not None)
            try:
                outcome = (ndm_daemons_boot.apply_transition(runner, uc, pending)
                           if daemons else
                           fs_priority_boot.apply_transition(runner, uc, pending)
                           if priority else
                           fs_registration_boot.apply_transition(runner, uc, pending)
                           if registration else
                           fs_service_boot.apply_transition(runner, uc, pending)
                           if fs_user else
                           ndm_service_boot.apply_transition(runner, uc, pending))
            except Exception as error:  # noqa: BLE001 - state cannot be attested
                runner.stop('service_handles_transaction_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                return
            runner._pending_ndm_get = None
            runner._pending_ndm_close = None
            runner._pending_ndm_daemons = None
            runner._pending_fs_user_get = None
            runner._pending_fs_user_close = None
            runner._pending_fs_user_registration = None
            runner._pending_fs_user_priority = None
            if not outcome.get('ok'):
                runner.stop(outcome.get('reason', 'ndm_service_transaction_failed'),
                            {**outcome, 'terminal': True})
                return
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
        return
    runner.events = OwnedEvents(runner.events, kernel)
    runner.ring = OwnedEvents(runner.ring, kernel)
    runner.watch_scope.owner_thread_id = kernel.thread_state.thread_id
    while not runner.stopped and runner.count < runner.max_instructions:
        uc.emu_start(entry, 0, 0, runner.max_instructions - runner.count)
        contention = getattr(runner, 'pending_apt_contention', None)
        release = getattr(runner, '_pending_release_transaction', None)
        arbiter_signal = getattr(runner, '_pending_arbiter_signal', None)
        wait_n_block = getattr(runner, '_pending_wait_n_block', None)
        reacquire = getattr(runner, '_pending_mutex_reacquire', None)
        screen_capture = getattr(runner, '_pending_screen_capture', None)
        ndm_get = getattr(runner, '_pending_ndm_get', None)
        ndm_close = getattr(runner, '_pending_ndm_close', None)
        fs_get = getattr(runner, '_pending_fs_user_get', None)
        fs_close = getattr(runner, '_pending_fs_user_close', None)
        registration = getattr(runner, '_pending_fs_user_registration', None)
        priority = getattr(runner, '_pending_fs_user_priority', None)
        ndm_daemons = getattr(runner, '_pending_ndm_daemons', None)
        apt_target_platform = getattr(runner, '_pending_apt_target_platform', None)
        if sum(x is not None for x in (contention, release, arbiter_signal, wait_n_block,
                                       reacquire, screen_capture, ndm_get, ndm_close,
                                       fs_get, fs_close, registration, priority,
                                       ndm_daemons,
                                       apt_target_platform,
                                       runner.pending_thread_transition)) > 1:
            runner.stop('conflicting_pending_transitions', {'terminal': True})
            break
        if runner.stopped:
            break
        if release is not None:
            import apt_release_boot
            try:
                outcome = apt_release_boot.apply_transition(runner, uc)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on unexpected exception
                runner.stop('release_transaction_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                break
            if not outcome.get('ok'):
                committed = release_commit_status(outcome)
                runner.stop(outcome.get('reason', 'release_transaction_failed'),
                            {**outcome, 'terminal': True, 'transaction_committed': committed})
                break
            if outcome.get('recorded') is True:
                # The real owner stayed Running/current: the transaction already
                # published its single-owner record. Do NOT deschedule-close the
                # watch scope and do NOT swap call_candidates to another thread.
                entry = uc.reg_read(arm.UC_ARM_REG_PC)
                continue
            try:
                manager = kernel.thread_manager
                owner = outcome['history']['owner_thread_id']
                manager.call_candidates_by_thread[owner] = list(runner.call_candidates)
                for watch in tuple(runner.watch_scope.active):
                    runner.watch_scope.close(watch, 'owner_descheduled')
                runner.watch_scope.active = []
                runner.watch_scope.owner_thread_id = manager.current_id
                runner.call_candidates = deque(manager.call_candidates_by_thread.get(manager.current_id, []),
                                               maxlen=runner.events.maxlen)
                apt_release_boot.record_success(runner, outcome)
            except Exception as error:  # noqa: BLE001 - commit already completed
                runner.stop('release_post_commit_observer_failed',
                            {'terminal': True, 'transaction_committed': True, 'error': str(error)})
                break
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if arbiter_signal is not None:
            import arbiter_signal_boot
            runner._pending_arbiter_signal = None
            try:
                outcome = arbiter_signal_boot.apply_transition(runner, uc, arbiter_signal)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on unexpected exception
                runner.stop('arbiter_signal_transaction_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                break
            if not outcome.get('ok'):
                committed = release_commit_status(outcome)
                runner.stop(outcome.get('reason', 'arbiter_signal_transaction_failed'),
                            {**outcome, 'terminal': True, 'transaction_committed': committed})
                break
            # The real current thread stayed Running/current and the guest's own
            # POP/BX/caller chain continues: keep the same context and entry.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if contention is not None:
            import apt_contended_boot
            import thread_wait_boot
            outcome = apt_contended_boot.apply_transition(runner, uc)
            if outcome['ok']:
                manager = kernel.thread_manager
                try:
                    manager.call_candidates_by_thread[outcome['epoch_child_id']] = list(runner.call_candidates)
                    for watch in tuple(runner.watch_scope.active):
                        runner.watch_scope.close(watch, 'owner_descheduled')
                    runner.watch_scope.active = []
                    runner.watch_scope.owner_thread_id = manager.current_id
                    runner.call_candidates = deque(manager.call_candidates_by_thread.get(manager.current_id, []),
                                                   maxlen=runner.events.maxlen)
                    creation = next(t for t in manager.transitions if t['to_thread_id'] == outcome['epoch_child_id'])
                    manager.resume_calls.append(thread_wait_boot.prepare_parent_observers(runner, uc, creation))
                except Exception as error:  # noqa: BLE001 - already committed; terminate honestly
                    runner.stop('contended_post_commit_observer_failed',
                                {'terminal': True, 'transaction_committed': True, 'error': str(error)})
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if reacquire is not None:
            import apt_mutex_reacquire_boot
            try:
                outcome = apt_mutex_reacquire_boot.apply_transition(runner, uc)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on unexpected exception
                runner.stop('apt_mutex_reacquire_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                break
            if not outcome.get('ok'):
                committed = release_commit_status(outcome)
                runner.stop(outcome.get('reason', 'apt_mutex_reacquire_transaction_failed'),
                            {**outcome, 'terminal': True, 'transaction_committed': committed})
                break
            # The primary stayed Running/current: the transaction already published its
            # bounded operation record and the real guest continuation continues.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if ndm_daemons is not None:
            import ndm_daemons_boot
            try:
                outcome = ndm_daemons_boot.apply_transition(runner, uc, ndm_daemons)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on exception
                runner.stop('ndm_daemons_transaction_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                break
            runner._pending_ndm_daemons = None
            if not outcome.get('ok'):
                runner.stop(outcome.get('reason', 'ndm_daemons_transaction_failed'),
                            {**outcome, 'terminal': True})
                break
            # The primary stayed Running/current: the transaction already
            # published its bounded record; the real continuation (svc + 4,
            # and/cmp/ldrge/pop) executes next and the native observer closes.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if registration is not None:
            import fs_registration_boot
            try:
                outcome = fs_registration_boot.apply_transition(runner, uc, registration)
            except Exception as error:  # noqa: BLE001 - state cannot be attested
                # The tool-side state is UNKNOWN: no commit, no rollback and no reply
                # is claimed (``None``, never False/success), and the error text goes
                # through the accepted bounded formatter (``bounded_error`` from the
                # reviewed record module): a hostile ``__str__`` cannot escape and
                # the encoded JSON stays <= 400 bytes including quotes/ellipsis.
                bounded = fs_registration_boot.bounded_error(error)
                pending_rec = registration.get('rec') if isinstance(registration, dict) else None
                if isinstance(pending_rec, dict) and pending_rec.get('reply_sent') is False:
                    # The stale pre-apply Svc entry must not keep asserting "no reply":
                    # the real reply state is unknown now.
                    pending_rec['reply_sent'] = None
                    pending_rec['reply_state'] = 'unknown_after_unexpected_apply_failure'
                runner.stop('fs_user_registration_transaction_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': None, 'reply_sent': None,
                             'native_witness': None,
                             'error': bounded,
                             'detail': ('the deferred fs:USER registration apply raised; '
                                        'the real tool-side state (commit, rollback and '
                                        'reply) is unknown and is not reported as False, '
                                        'success or a completed rollback')})
                break
            runner._pending_fs_user_registration = None
            if not outcome.get('ok'):
                runner.stop(outcome.get('reason',
                                        'fs_user_registration_transaction_failed'),
                            {**outcome, 'terminal': True})
                break
            # The primary stayed Running/current: the transaction already published
            # its bounded record and the real guest continuation (trap + 4) runs.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if priority is not None:
            import fs_priority_boot
            try:
                outcome = fs_priority_boot.apply_transition(runner, uc, priority)
            except Exception as error:  # noqa: BLE001 - state cannot be attested
                # The tool-side state is UNKNOWN: no commit, no rollback and no
                # reply is claimed (``None``, never False/success), and the error
                # text goes through the accepted bounded formatter so a hostile
                # ``__str__`` cannot escape and the JSON stays <= 400 bytes.
                bounded = fs_priority_boot.bounded_error(error)
                pending_rec = priority.get('rec') if isinstance(priority, dict) else None
                if isinstance(pending_rec, dict) and pending_rec.get('reply_sent') is False:
                    pending_rec['reply_sent'] = None
                    pending_rec['reply_state'] = 'unknown_after_unexpected_apply_failure'
                runner.stop('fs_user_priority_transaction_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': None, 'reply_sent': None,
                             'native_witness': None, 'error': bounded,
                             'detail': ('the deferred fs:USER SetPriority apply raised; '
                                        'the real tool-side state (commit, rollback and '
                                        'reply) is unknown and is not reported as '
                                        'False, success or a completed rollback')})
                break
            runner._pending_fs_user_priority = None
            if not outcome.get('ok'):
                runner.stop(outcome.get('reason',
                                        'fs_user_priority_transaction_failed'),
                            {**outcome, 'terminal': True})
                break
            # The primary stayed Running/current: the transaction already published
            # its bounded record and the real guest continuation (trap + 4) runs.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if fs_get is not None or fs_close is not None:
            import fs_service_boot
            pending = fs_get if fs_get is not None else fs_close
            try:
                outcome = fs_service_boot.apply_transition(runner, uc, pending)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on exception
                runner.stop('service_handles_transaction_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                break
            runner._pending_fs_user_get = None
            runner._pending_fs_user_close = None
            runner._pending_fs_user_registration = None
            if not outcome.get('ok'):
                runner.stop(outcome.get('reason', 'fs_user_service_transaction_failed'),
                            {**outcome, 'terminal': True})
                break
            # The primary stayed Running/current: the transaction already published
            # its bounded record and the real guest continuation (trap + 4) runs.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if ndm_get is not None or ndm_close is not None:
            import ndm_service_boot
            pending = ndm_get if ndm_get is not None else ndm_close
            try:
                outcome = ndm_service_boot.apply_transition(runner, uc, pending)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on exception
                runner.stop('ndm_service_transaction_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                break
            runner._pending_ndm_get = None
            runner._pending_ndm_close = None
            if not outcome.get('ok'):
                runner.stop(outcome.get('reason', 'ndm_service_transaction_failed'),
                            {**outcome, 'terminal': True})
                break
            # The primary stayed Running/current: the transaction already published
            # its bounded record and the real guest continuation (trap + 4) runs.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if apt_target_platform is not None:
            import apt_target_platform_boot
            try:
                outcome = apt_target_platform_boot.apply_transition(runner, uc)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on exception
                runner.stop('apt_target_platform_transaction_failed',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                break
            if not outcome.get('ok'):
                # apply_transition publishes its own terminal stop record; an
                # injected/foreign refusal that did NOT stop is contained here so
                # the run can never continue past a failed transaction.
                if not runner.stopped:
                    runner.stop(outcome.get('reason', 'apt_target_platform_transaction_failed'),
                                {**outcome, 'terminal': True})
                break
            # The primary stayed Running/current: the transaction already published its
            # bounded record and the REAL continuation (bx lr -> cmp/blt/ldrb/strb/ldr)
            # executes next under the read-only native observer.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if screen_capture is not None:
            import apt_screen_capture_boot
            try:
                outcome = apt_screen_capture_boot.apply_transition(runner, uc)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on unexpected exception
                runner.stop('apt_screen_capture_failclosed',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False,
                             'reason': 'apt_screen_capture_unexpected_failure',
                             'error': str(error)})
                break
            if not outcome.get('ok'):
                runner.stop('apt_screen_capture_failclosed',
                            {**outcome, 'terminal': True})
                break
            # The primary stayed Running/current: the transaction already published its
            # bounded operation record and real guest continuation continues.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if wait_n_block is not None:
            import wait_n_block_boot
            try:
                outcome = wait_n_block_boot.apply_transition(runner, uc)
            except Exception as error:  # noqa: BLE001 - state cannot be attested on unexpected exception
                runner.stop('wait_n_block_unexpected_failure',
                            {'terminal': True, 'transaction_committed': None,
                             'restoration_confirmed': False, 'error': str(error)})
                break
            if not outcome.get('ok'):
                committed = release_commit_status(outcome)
                runner.stop(outcome.get('reason', 'wait_n_block_transaction_failed'),
                            {**outcome, 'terminal': True, 'transaction_committed': committed})
                break
            # The transaction already restored main, switched current/watch scope and
            # call candidates, consumed the sealed Ready binding and appended its own
            # bounded record.  Do not restore a creation archive and do not repeat the
            # owner_descheduled close here.
            entry = uc.reg_read(arm.UC_ARM_REG_PC)
            continue
        if runner.pending_thread_transition is None:
            break
        if runner.pending_thread_transition.get('kind') == 'notification_wait':
            import thread_wait_boot
            thread_wait_boot.apply_transition(runner, uc)
        else:
            policy = getattr(runner, 'tls_init', 'none')
            if policy == 'none':
                apply_transition(runner, uc)
            else:
                apply_transition(runner, uc, tls_allocation=policy)
        entry = uc.reg_read(arm.UC_ARM_REG_PC)


def observe(runner, uc, pc):
    kernel = runner.kernel
    manager = kernel.thread_manager if kernel is not None else None
    if kernel is None or manager is None:
        return
    tid = manager.current_id
    if tid != manager.primary.thread_id and tid not in manager.entries_observed:
        manager.entries_observed[tid] = {'thread_id': tid, 'pc': pc,
            'bytes': watch_boot.read(uc, pc, 4).hex(), 'observation': runner.count,
            'tpidruro': uc.cpr_read(15, 0, 13, 0, 3, 0, False), 'entry_observed_not_yet_completed': True}
    entry = manager.entries_observed.get(tid)
    if entry is not None and runner.count > entry['observation'] and entry['entry_observed_not_yet_completed']:
        entry.update({'entry_observed_not_yet_completed': False, 'next_observed_pc': pc,
                      'completion_observation': runner.count,
                      'completion_evidence': 'next actual CPU code hook, no host-written guest output'})
    mrc = runner.mrc_executed
    if mrc is not None and mrc is not manager.last_observed_mrc:
        manager.last_observed_mrc = mrc
        owner = getattr(runner, '_mrc_observation_owner', None)
        if (type(tid) is not int or owner is None or owner is not kernel.thread_state
                or not manager.owns(owner) or owner.thread_id != tid
                or (tid not in manager.mrc_sample_counts
                    and len(manager.mrc_sample_counts) >= manager.implementation_capacity)):
            return
        count = manager.mrc_sample_counts.get(tid, 0)
        if count < 16 and len(manager.mrc_observations) < manager.implementation_capacity * 16:
            manager.mrc_observations.append({'thread_id': tid, **mrc, 'observation_source': mrc})
            manager.mrc_sample_counts[tid] = count + 1
        else:
            manager.mrc_suppressed[tid] = manager.mrc_suppressed.get(tid, 0) + 1


def observe_tls_write(runner, uc, owner, address, size, value):
    manager = runner.kernel.thread_manager if runner.kernel is not None else None
    if manager is None:
        return
    samples = manager.tls_write_observations.setdefault(owner.thread_id, [])
    if len(samples) < 16:
        pc = uc.reg_read(arm.UC_ARM_REG_PC)
        samples.append({'thread_id': manager.current_id, 'tls_owner_thread_id': owner.thread_id,
                        'pc': pc, 'bytes': watch_boot.read(uc, pc, 4).hex(),
                        'address': address, 'size': size, 'value': value,
                        'source': 'actual UC guest write hook; host never fills thread TLS fields'})


def record(runner):
    kernel = runner.kernel
    if kernel is None or kernel.thread_manager is None:
        return None
    manager = kernel.thread_manager
    result = manager.as_record(kernel)
    uc = runner.uc
    current_context = uc.context_save()
    manager.contexts[manager.current_id] = current_context
    result['current_cpu_context'] = context_record(current_context, snapshot(uc))
    for transition in manager.transitions:
        parent = transition['parent_output']
        if parent['address'] is not None:
            parent['run_end_bytes_hex'] = watch_boot.read(uc, parent['address'], 4).hex()
        archive = manager.creation_context_archives_by_child[transition['to_thread_id']]
        transition['parent_saved_context_still_held'] = hashlib.sha256(bytes(archive)).hexdigest() == transition['parent_saved_context']['unicorn_context_sha256']
        transition['saved_context_comparison_role'] = 'immutable creation archive, not resumed live primary context'
        transition['historical_creation_phase'] = True
    # No identity references leak into JSON; observation_source is only a dedup witness.
    result['native_mrc_observations'] = [{k: v for k, v in event.items() if k != 'observation_source'}
                                         for event in manager.mrc_observations]
    result['primary_tls_bytes_sha256_at_stop'] = hashlib.sha256(
        watch_boot.read(uc, manager.primary.slot_base, manager.primary.slot_size)).hexdigest()
    result['primary_current_explicit'] = {'primary_tls': manager.primary.slot_base,
                                        'current_tls': kernel.thread_state.slot_base}
    if kernel.thread_waits != 'none':
        import thread_wait_boot
        thread_wait_boot.finalize(runner, result)
    return result
