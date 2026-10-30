"""Deferred child wait/main resume, no guest Wait result and no wake path."""
from __future__ import annotations

import copy
import hashlib
from collections import deque

import exclusive_boot
import notification_boot
import thread_boot
import thread_wait_3ds
import watch_boot
from unicorn import arm_const as arm
from unicorn.unicorn import UcError


def request(runner, uc, pc, raw, mode, size):
    kernel = runner.kernel
    handle = uc.reg_read(arm.UC_ARM_REG_R0)
    low, high = uc.reg_read(arm.UC_ARM_REG_R2), uc.reg_read(arm.UC_ARM_REG_R3)
    plan = thread_wait_3ds.validate(kernel, handle, low, high)
    # Only the first creation epoch has the established wait/resume proof.
    if kernel.thread_manager is not None and len(kernel.thread_manager.transitions) != 1:
        plan = {'ok': False, 'reason': 'unsupported_notification_wait_creation_epoch'}
    if mode != 'arm' or size != 4:
        plan = {'ok': False, 'reason': 'unsupported_notification_wait_mode'}
    if not plan['ok']:
        obj = kernel.handles.lookup(handle) if kernel is not None and kernel.handles is not None else None
        runner.stop('thread_wait_failclosed', {'pc': pc, 'file_off': runner.file_off(pc), 'bytes': raw.hex(),
            'mode': mode, 'insn_size': size, 'mnemonic': 'svc', 'op_str': '#0x24', 'svc_immediate': 0x24,
            'handle_r0': handle, 'handle_object': obj.as_record() if obj is not None else None,
            'executing_thread_id': kernel.thread_state.thread_id if kernel is not None and kernel.thread_state is not None else None,
            'timeout_low_r2': low, 'timeout_high_r3': high, **plan})
        return
    runner.pending_thread_transition = {'kind': 'notification_wait', 'pc': pc, 'raw': raw.hex(),
        'mode': mode, 'size': size, 'handle': handle, 'plan': plan}
    uc.emu_stop()


def apply_transition(runner, uc):
    pending = runner.pending_thread_transition
    runner.pending_thread_transition = None
    kernel = runner.kernel
    manager = kernel.thread_manager
    plan = pending['plan']
    original = None
    child_state = None
    before_shared = notification_boot.conserved_state(runner, uc)
    stage = 'save_child_trap_context'
    try:
        child_state = thread_boot.snapshot(uc)
        original = uc.context_save()
        checked = thread_wait_3ds.validate(kernel, pending['handle'],
            child_state['gpr']['r2'], child_state['gpr']['r3'])
        if (not checked['ok'] or checked['backing'] is not plan['backing']
                or child_state['gpr']['pc'] != pending['pc']
                or child_state['tpidruro'] != plan['thread'].slot_base):
            raise RuntimeError('notification wait preconditions changed')
        primary = manager.primary
        main_id = primary.thread_id
        main_context = manager.contexts[main_id]
        if len(manager.transitions) != 1 or manager.transitions[0]['to_thread_id'] != plan['thread'].thread_id:
            raise RuntimeError('unsupported notification wait creation epoch')
        creation = manager.transitions[0]
        expected = creation['parent_saved_context']['architecture']
        wait = thread_wait_3ds.WaitState(plan['thread'], plan['backing'], pending['handle'],
            pending['pc'], pending['size'], original, thread_boot.context_record(original, child_state),
            before_shared['tls_bytes_sha256'])
        stage = 'restore_real_ready_primary'
        uc.context_restore(main_context)
        uc.cpr_write(15, 0, 13, 0, 3, 0, False, primary.slot_base)
        restored_main = thread_boot.snapshot(uc)
        if restored_main != expected:
            raise RuntimeError('primary full architecture/TPIDRURO restore mismatch')
    except (UcError, RuntimeError, ValueError) as error:
        restored = False
        rollback_error = None
        try:
            if original is not None:
                uc.context_restore(original)
                restored = thread_boot.snapshot(uc) == child_state
        except (UcError, RuntimeError, ValueError) as recovery:
            rollback_error = str(recovery)
        reason = 'thread_wait_context_failed' if restored else 'context_rollback_failed'
        detail = {'pc': pending['pc'], 'bytes': pending['raw'], 'stage': stage, 'reason': reason,
            'error': str(error), 'rollback_attempted': original is not None,
            'restoration_confirmed': restored, 'rollback_error': rollback_error,
            'terminal_mismatch': not restored, 'wait_published': False, 'result_ready': False}
        try:
            detail['actual_architecture'] = thread_boot.snapshot(uc)
        except (UcError, RuntimeError, ValueError):
            detail['actual_architecture'] = None
        if original is not None:
            exclusive_boot.context_loaded(manager, manager.current_id, 'wait recovery attempted; exclusive monitor unverified')
        runner.stop(reason, detail)
        return
    # Atomic publication only after the actual backend main context verifies.
    child_id = plan['thread'].thread_id
    manager.contexts[child_id] = original
    manager.call_candidates_by_thread[child_id] = list(runner.call_candidates)
    manager.waits[child_id] = wait
    manager.backing_waiters.setdefault(wait.backing, {})[child_id] = wait
    manager.status[child_id] = 'WaitSynchAny'
    manager.status[main_id] = 'Running'
    manager.current_id = main_id
    kernel.thread_state = primary
    exclusive_boot.context_loaded(manager, main_id, 'main restored after incomplete notification wait; backend exclusive clear unverified')
    for watch in tuple(runner.watch_scope.active):
        runner.watch_scope.close(watch, 'owner_descheduled')
    runner.watch_scope.active = []
    runner.watch_scope.owner_thread_id = main_id
    runner.call_candidates = deque(manager.call_candidates_by_thread.get(main_id, []), maxlen=runner.events.maxlen)
    call = prepare_parent_observers(runner, uc, creation)
    manager.resume_calls.append(call)
    after_shared = notification_boot.conserved_state(runner, uc)
    # Slot/state ownership changes are not corruption: compare process bookkeeping,
    # and separately freeze each thread's own CPU/TLS state.
    transition = {'trap_pc': pending['pc'], 'opcode': pending['raw'], 'observation': runner.count,
        'executing_thread_id': child_id, 'current_after_thread_id': main_id,
        'child_status': 'WaitSynchAny', 'main_status': 'Running',
        'wait_result_ready': False, 'blocked_svc_complete': False,
        'child_blocked_context': wait.context_record,
        'main_restored_context': thread_boot.context_record(main_context, restored_main),
        'child_tls_at_block': copy.deepcopy(manager.thread_record(wait.thread)),
        'backing_at_block': wait.backing.as_record(),
        'shared_state_before': before_shared,
        'conserved_state_checks': {key: before_shared[key] == after_shared[key]
            for key in ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls', 'resource_backing_sha256',
                        'physical_pool_sha256', 'mutex_registry_sha256')},
        'note': 'child trapPC/R0 input retained, result_not_ready; resumePC deferred until unsupported future wake; no timer/token acquisition'}
    manager.wait_transitions.append(transition)
    runner.events.append({'pc': pending['pc'], 'kind': 'notification_wait_block_main_resume',
        'thread_id': child_id, 'executing_thread_id': child_id, 'current_after_thread_id': main_id,
        'wait_result_ready': False, 'wake_child': False})


def caller_witness(runner, uc, creation):
    manager = runner.kernel.thread_manager
    for event in reversed(manager.caller_events_by_thread.get(manager.primary.thread_id, [])):
        if (event.get('kind') != 'call' or event.get('mode') != 'arm'
                or event.get('target') != creation['svc_pc'] - 12):
            continue
        start = event['pc'] + 4
        code = watch_boot.read(uc, start, 64)
        for offset in range(0, len(code), 4):
            raw = code[offset:offset + 4]
            if raw == bytes.fromhex('000084e5'):
                return (start + offset, raw), dict(event)
            word = int.from_bytes(raw, 'little')
            if raw == bytes.fromhex('1eff2fe1') or (word & 0x0FFF0000 == 0x08BD0000 and word & 0x8000):
                break
    return None, None


def prepare_parent_observers(runner, uc, creation):
    output = creation['parent_output']
    witness, call_event = caller_witness(runner, uc, creation)
    call = {'owner_thread_id': runner.kernel.thread_manager.primary.thread_id,
        'expected_handle': creation['handle'], 'hle_writes_guest_outputs': False,
        'creation_archive_status': creation['parent_return_status'],
        'caller_call_witness': call_event, 'store_watches': [], 'store_readbacks': []}
    if output['address'] is not None:
        watch = {'address': output['address'], 'buffer': 'resumed_CreateThread_wrapper',
                 'field': 'thread_handle', 'offset': 0, 'expected_value': creation['handle'], 'captures': []}
        runner.watch_scope.bind(watch, runner.count,
            (output['store_pc'], bytes.fromhex(output['instruction_bytes'])),
            (creation['svc_pc'] + 4, creation['svc_pc'] + 24), key=('resumed main wrapper', runner.count))
        call['store_watches'].append(watch)
    watch = {'address': None, 'address_policy': 'observed_CPU_only', 'buffer': 'resumed_CreateThread_caller',
             'field': 'thread_handle', 'offset': 0, 'expected_value': creation['handle'], 'captures': []}
    runner.watch_scope.bind(watch, runner.count, witness, key=('resumed main caller', runner.count))
    call['store_watches'].append(watch)
    return call


def after_instruction(runner, uc, pc):
    manager = runner.kernel.thread_manager if runner.kernel is not None else None
    if manager is None:
        return
    if manager.current_id in manager.waits:
        runner.stop('blocked_thread_execution_without_wake', {'pc': pc, 'thread_id': manager.current_id})
        return
    for call in manager.resume_calls:
        if call['owner_thread_id'] != manager.current_id:
            continue
        done = {r['watch_index'] for r in call['store_readbacks']}
        for index, watch in enumerate(call['store_watches']):
            if index in done or not any(c.get('matches_expected') for c in watch['captures']):
                continue
            data = watch_boot.read(uc, watch['address'], 4)
            value = int.from_bytes(data, 'little') if len(data) == 4 else None
            call['store_readbacks'].append({'watch_index': index, 'address': watch['address'], 'pc': pc,
                'value': value, 'matches_handle': value == call['expected_handle']})


def finalize(runner, result):
    manager = runner.kernel.thread_manager
    for call in manager.resume_calls:
        call['native_stores'] = runner._summarize_store_watches(call['store_watches'])
        call['all_stores_observed'] = len(call['native_stores']) == 2 and all(s['store_observed'] for s in call['native_stores'])
        call['all_readbacks_match'] = len(call['store_readbacks']) == 2 and all(s['matches_handle'] for s in call['store_readbacks'])
    for wait in manager.waits.values():
        if getattr(wait, 'wait_kind', None) == 'wait_n_multi_event':
            result.setdefault('blocked_wait_evidence', []).append(
                {'wait_kind': 'wait_n_multi_event', 'unsupported_in_single_wait_report': True,
                 'record': wait.as_record()})
            continue
        record = wait.as_record()
        record['saved_blocked_context_unchanged'] = (hashlib.sha256(bytes(manager.contexts[wait.thread.thread_id])).hexdigest()
                                                     == wait.context_record['unicorn_context_sha256'])
        record['tls_at_stop'] = manager.thread_record(wait.thread)
        record['tls_bytes_sha256_at_stop'] = hashlib.sha256(watch_boot.read(
            runner.uc, wait.thread.slot_base, wait.thread.slot_size)).hexdigest()
        record['tls_bytes_unchanged_while_blocked'] = record['tls_bytes_sha256_at_stop'] == wait.tls_bytes_sha256_at_block
        result.setdefault('blocked_wait_evidence', []).append(record)
    result['thread_wait_policy'] = runner.kernel.thread_waits
    result['primary_live_state'] = manager.thread_record(manager.primary)
