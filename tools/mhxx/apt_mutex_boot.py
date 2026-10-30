"""Immediate service-mutex Acquire; transactional two-register return, no ctx load."""
import copy

from unicorn import arm_const as arm
from unicorn.unicorn import UcError

import apt_mutex_3ds
import notification_boot
import service_handles_boot
import thread_boot
import watch_boot

SAMPLE_LIMIT = 16


def return_verified(uc, pc):
    before = thread_boot.snapshot(uc)
    expected = copy.deepcopy(before)
    expected['gpr'].update({'r0': 0, 'pc': pc + 4})
    try:
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, pc + 4)
        after = thread_boot.snapshot(uc)
        if after != expected:
            raise RuntimeError('mutex return architecture readback mismatch')
        return {'ok': True, 'before': before, 'after': after}
    except (UcError, RuntimeError) as error:
        errors = []
        for reg, value in ((arm.UC_ARM_REG_R0, before['gpr']['r0']), (arm.UC_ARM_REG_PC, before['gpr']['pc'])):
            try:
                uc.reg_write(reg, value)
            except UcError as restore_error:
                errors.append(str(restore_error))
        restored = None
        try:
            restored = thread_boot.snapshot(uc)
        except UcError as read_error:
            errors.append(str(read_error))
        confirmed = not errors and restored == before
        return {'ok': False, 'reason': 'mutex_return_write_failed_rolled_back' if confirmed else 'mutex_return_rollback_failed',
                'write_error': str(error), 'restoration_confirmed': confirmed, 'restore_errors': errors,
                'full_architecture_matches_before': restored == before,
                'architecture_before': before, 'architecture_after_recovery': restored}


def request(runner, uc, pc, raw, mode, size):
    kernel = runner.kernel
    handle = uc.reg_read(arm.UC_ARM_REG_R0)
    low, high = uc.reg_read(arm.UC_ARM_REG_R2), uc.reg_read(arm.UC_ARM_REG_R3)
    plan = apt_mutex_3ds.prepare(kernel, handle, low, high, mode, size)
    detail = {'pc': pc, 'file_off': runner.file_off(pc), 'bytes': raw.hex(), 'mode': mode,
              'mnemonic': 'svc', 'op_str': '#0x24', 'svc_immediate': 0x24, 'handle_r0': handle,
              'timeout_low_r2': low, 'timeout_high_r3': high, 'r1_role': 'alignment padding, NOT timeout low'}
    if (not plan['ok'] and kernel is not None
            and kernel.mutex_waits == apt_mutex_3ds.PROFILE_REACQUIRE
            and plan.get('reason') == 'mutex_not_first_unlocked_acquire'):
        # OPT-IN reacquire profile only: the mutex is no longer in the first-Acquire
        # shape (priority 63 was left by the owner/no-waiter Release). The reacquire
        # module re-validates the exact known live shape itself; anything else fails
        # closed with its own category -- there is no silent fallback.
        import apt_mutex_reacquire_boot
        outcome = apt_mutex_reacquire_boot.request(runner, uc, pc, raw, mode, size)
        if not outcome.get('ok'):
            runner.stop('apt_mutex_reacquire_failclosed',
                        {**detail, 'reason': outcome.get('reason'), 'terminal': True,
                         'reacquire_detail': outcome.get('detail')})
        return
    if not plan['ok']:
        runner.stop('apt_mutex_failclosed', {**detail, **plan})
        return
    assert kernel is not None
    if uc.cpr_read(15, 0, 13, 0, 3, 0, False) != plan['thread'].slot_base:
        runner.stop('apt_mutex_failclosed', {**detail, 'reason': 'current_cpu_tls_mismatch'})
        return
    before = notification_boot.conserved_state(runner, uc)
    blocked = service_handles_boot.blocked_state(kernel, uc)
    backing_before = apt_mutex_3ds.graph(kernel, plan['backing'])
    exclusive_generation = plan['manager'].exclusive_generation
    provenance = runner._tls_provenance(plan['thread'])
    handles = kernel.handles
    assert handles is not None
    namespace_before = {'created': handles.created, 'closed': handles.closed, 'next_handle': handles._next_handle,
                        'entries': [(h, obj.type, obj.closed) for h, obj in handles.objects.items()]}
    result = return_verified(uc, pc)  # no owner publication until both registers/full arch verified
    if not result['ok']:
        runner.stop('apt_mutex_failclosed' if result['restoration_confirmed'] else 'apt_mutex_backend_mismatch',
                    {**detail, **result, 'ownership_unchanged': apt_mutex_3ds.graph(kernel, plan['backing']) == backing_before})
        return
    apt_mutex_3ds.publish(plan)
    after = notification_boot.conserved_state(runner, uc)
    call = {**detail, 'result': 0, 'completed': True, 'owner_thread_id': plan['thread'].thread_id,
            'ownership_before': backing_before, 'ownership_after': apt_mutex_3ds.graph(kernel, plan['backing']),
            'architecture_before': result['before'], 'architecture_after': result['after'],
            'priority_reschedule': plan['decision'], 'shared_state_before': before, 'shared_state_after': after,
            'tls_provenance_before': provenance, 'tls_provenance_after': runner._tls_provenance(plan['thread']),
            'namespace_before': namespace_before,
            'namespace_after': {'created': handles.created, 'closed': handles.closed, 'next_handle': handles._next_handle,
                               'entries': [(h, obj.type, obj.closed) for h, obj in handles.objects.items()]},
            'wait_created': False, 'timer_created': False, 'wake_performed': False, 'guest_memory_written': False,
            'conserved_state_checks': {key: before[key] == after[key] for key in
                ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls', 'resource_backing_sha256',
                 'physical_pool_sha256', 'mutex_registry_sha256', 'thread_refs', 'tls_bytes_sha256')},
            'blocked_threads_before': blocked, 'blocked_threads_after': service_handles_boot.blocked_state(kernel, uc),
            'exclusive_generation_before': exclusive_generation,
            'exclusive_generation_after': plan['manager'].exclusive_generation,
            'no_context_load_or_monitor_clear': True, 'native_return': [], 'observation_start_count': runner.count,
            'observation_budget': 128,
            'note': 'no new handle/TLS/buffer/write/waiter/timer/wake; model owner is actual ThreadState, not tid'}
    witness = next((i for i in reversed(runner.ring) if i['pc'] == 0x100DD6 and i['bytes'] == 'e3f150ef'
                    and i['mode'] == 'thumb' and i.get('thread_id', call['owner_thread_id']) == call['owner_thread_id']), None)
    call['caller_witness'] = {'executed_call': dict(witness) if witness is not None else None,
        'verified': witness is not None and pc == 0x2E4C78
                    and watch_boot.read(uc, pc + 4, 4).hex() == '1eff2fe1'
                    and watch_boot.read(uc, 0x100DDA, 2).hex() == '10bd'}
    if len(runner.apt_mutex_calls) < SAMPLE_LIMIT:
        runner.apt_mutex_calls.append(call)
    runner.events.append({'kind': 'svc_handled', 'pc': pc, 'svc': 0x24, 'service': 'APT service mutex first Acquire', 'result': 0})


def after_instruction(runner, uc, pc):
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None:
        return
    for call in runner.apt_mutex_calls:
        if call['owner_thread_id'] != kernel.thread_state.thread_id or not call['caller_witness']['verified']:
            continue
        samples = call['native_return']
        if runner.count > call['observation_start_count'] + call['observation_budget']:
            continue
        mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
        expected = (0x2E4C7C, '1eff2fe1', 'arm') if not samples else (0x100DDA, '10bd', 'thumb') if len(samples) == 1 else None
        if expected is not None and (pc, mode) == (expected[0], expected[2]) and watch_boot.read(uc, pc, len(bytes.fromhex(expected[1]))).hex() == expected[1]:
            samples.append({'pc': pc, 'bytes': expected[1], 'mode': mode, 'r0': uc.reg_read(arm.UC_ARM_REG_R0),
                            'owner_thread_id': kernel.thread_state.thread_id})
        elif len(samples) == 2 and pc != 0x100DDA:
            samples.append({'pc_after_original_pop': pc, 'mode': mode, 'r0': uc.reg_read(arm.UC_ARM_REG_R0),
                            'owner_thread_id': kernel.thread_state.thread_id, 'pop_completed': True})


def record(runner):
    kernel = runner.kernel
    if kernel is None or kernel.mutex_waits == 'none':
        return None
    backend = kernel.service_registry['APT:A'].transport.server_backend
    return {'policy': kernel.mutex_waits, 'calls': runner.apt_mutex_calls,
            'live_ownership': apt_mutex_3ds.graph(kernel, backend.lock),
            'limits': 'first Acquire only; no recursive/contended/timed/App mutex waits/Release/Exit; strong owner cycle retained'}
