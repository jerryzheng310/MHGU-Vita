"""Opt-in WaitN runner boundary and observational wrapper-store watch."""
import copy

import notification_boot
import service_handles_boot
import wait_n_3ds
import wait_n_block_3ds
import wait_n_block_boot
import wait_n_boot
import wait_n_diagnostic
from unicorn import arm_const as arm

LIMIT = 16


def objects_snapshot(kernel):
    manager = kernel.thread_manager
    backend = kernel.service_registry['APT:A'].transport.server_backend
    return {'handles': kernel.handles.as_record(),
            'apt_lock': backend.lock.as_record() if backend.lock is not None else None,
            'thread_status': dict(manager.status), 'current_id': manager.current_id,
            'blocked_semaphores': {tid: wait.backing.as_record() for tid, wait in manager.waits.items()
                                   if getattr(wait, 'backing', None) is not None},
            'blocked_waits': {tid: wait_n_block_3ds.wait_relation_record(wait)
                              for tid, wait in manager.waits.items()}}


def request(runner, uc, pc, raw, mode, size):
    def stop(reason, **detail):
        category = 'wait_n_rollback_failed' if reason == 'wait_n_rollback_failed' else 'wait_n_failclosed'
        runner.stop(category, {'pc': pc, 'bytes': raw.hex(), 'mode': mode, 'svc_immediate': 0x25,
                               'reason': reason, **detail})

    kernel = runner.kernel
    if mode != 'arm' or size != 4 or raw != bytes.fromhex('250000ef') or kernel is None:
        stop('unsupported_instruction')
        return
    observation = wait_n_diagnostic.inspect(runner, uc, pc) if runner.diagnose_wait_n else None
    try:
        checked = wait_n_3ds.prepare(runner, uc)
    except Exception as error:  # noqa: BLE001 - malformed input must not escape boundary
        stop('wait_n_prepare_exception', error=str(error), observation=observation)
        return
    policy = getattr(runner, 'wait_n_policy', 'none')
    if (policy == 'event-any-signaled-or-block' and not checked['ok']
            and checked.get('reason') == 'unsupported_ready_count'):
        # The one-ready subset failed only because the ready count is not 1. The new
        # profile may defer a zero-ready block; >1 ready, a stale/foreign Ready source
        # or any other shape is still refused by wait_n_block_3ds.prepare below.
        block = wait_n_block_3ds.prepare(runner, uc)
        if not block.get('ok'):
            stop('wait_n_failclosed', detail=block.get('reason'),
                 ready_count=block.get('ready_count'), block=True,
                 observation=observation)
            return
        outcome = wait_n_block_boot.request(runner, uc, pc, raw, mode, size)
        if not outcome.get('ok'):
            stop('wait_n_failclosed', detail=outcome.get('reason'), block=True,
                 transaction=outcome, observation=observation)
            return
        thread_id = kernel.thread_state.thread_id if kernel.thread_state is not None else None
        runner.events.append({'pc': pc, 'kind': 'svc_deferred', 'svc': 0x25, 'mode': mode,
                              'thread_id': thread_id,
                              'transaction': 'wait_n_block_zero_ready'})
        return
    if not checked['ok']:
        stop('wait_n_preflight_failed', detail=checked['reason'], observation=observation)
        return
    plan = checked['plan']
    kernel = runner.kernel
    slot = kernel.service_registry['APT:A'].transport.server_backend.application
    before_events = [b.as_record() for b in plan.backings]
    pending = copy.deepcopy(slot.as_record()['pending'])
    shared = notification_boot.conserved_state(runner, uc)
    blocked = service_handles_boot.blocked_state(kernel, uc)
    objects_before = objects_snapshot(kernel)
    sp = uc.reg_read(arm.UC_ARM_REG_SP)
    wrapper = wait_n_diagnostic.guarded_read(runner, uc, pc - 12, len(wait_n_diagnostic.WRAPPER))
    saved = wait_n_diagnostic.guarded_read(runner, uc, sp, 4)
    result = wait_n_boot.execute(runner, uc, pc, plan)
    if not result['ok']:
        stop(result['reason'], transaction=result, observation=observation)
        return
    record = {'pc': pc, 'owner_thread_id': kernel.thread_state.thread_id,
              'handles': list(plan.handles), 'index': result['index'], 'selected_handle': result['handle'],
              'events_before': before_events, 'events_after': [b.as_record() for b in plan.backings],
              'pending_before': pending, 'pending_after': copy.deepcopy(slot.as_record()['pending']),
              'architecture_before': result['architecture_before'], 'architecture_after': result['architecture_after'],
              'shared_before': shared, 'shared_after': notification_boot.conserved_state(runner, uc),
              'blocked_before': blocked, 'blocked_after': service_handles_boot.blocked_state(kernel, uc),
              'objects_before': objects_before, 'objects_after': objects_snapshot(kernel),
              'observation': observation, 'native_store': None, 'native_readback': None}
    if (len(runner.wait_n_calls) < LIMIT and wrapper.get('ok')
            and wrapper['raw_hex'] == wait_n_diagnostic.WRAPPER.hex() and saved.get('ok')):
        address = int.from_bytes(bytes.fromhex(saved['raw_hex']), 'little')
        watch = {'address': address, 'buffer': 'wait_n_outptr', 'expected_value': result['index'],
                 'captures': [], 'expected_mode': 'arm'}
        runner.watch_scope.bind(watch, runner.count, (pc + 8, bytes.fromhex('001082e5')),
                                (pc + 4, pc + 24), key=('WaitN', pc, runner.count))
        record['native_store'] = watch
    if len(runner.wait_n_calls) < LIMIT:
        runner.wait_n_calls.append(record)
    runner.events.append({'pc': pc, 'kind': 'svc_handled', 'svc': 0x25, 'mode': mode,
                          'thread_id': kernel.thread_state.thread_id})


def after_instruction(runner, uc, pc):
    for rec in runner.wait_n_calls:
        watch = rec['native_store']
        if (watch is None or rec['native_readback'] is not None or pc != rec['pc'] + 12
                or runner.watch_scope.owner_thread_id != rec['owner_thread_id']
                or not any(c.get('matches_expected') for c in watch['captures'])):
            continue
        value = wait_n_diagnostic.guarded_read(runner, uc, watch['address'], 4)
        if value['ok']:
            observed = int.from_bytes(bytes.fromhex(value['raw_hex']), 'little')
            rec['native_readback'] = {'pc': pc, 'value': observed, 'matches_expected': observed == rec['index']}
