"""Opt-in, undispatched atomic completion of a prepared three-event wait.

This helper neither schedules nor writes guest memory. It is not wired to the
runner or CLI; callers must treat an unconfirmed rollback as terminal.
"""
import copy

import kernel_3ds
import thread_boot
import thread_wait_3ds
import wait_n_3ds
from unicorn import arm_const as arm

REGS = (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_PC)
NAMES = ('r0', 'r1', 'pc')


def valid_threads(kernel):
    manager, current = kernel.thread_manager, kernel.thread_state
    if (manager is None or not isinstance(current, kernel_3ds.ThreadState)
            or not manager.owns(current) or not manager.owns(manager.primary)
            or current is manager.primary or manager.current_id != current.thread_id
            or set(manager.status) != set(manager.threads)
            or manager.status.get(current.thread_id) != 'Running'
            or manager.status.get(manager.primary.thread_id) != 'Ready'
            or manager.contexts.get(manager.primary.thread_id) is None
            or not set(manager.waits).issubset(manager.threads)):
        return False
    for tid, thread in manager.threads.items():
        if not isinstance(thread, kernel_3ds.ThreadState) or thread.thread_id != tid or not manager.owns(thread):
            return False
        status = manager.status[tid]
        if tid == current.thread_id:
            continue
        if status == 'Ready':
            if tid in manager.waits:
                return False
        elif status == 'WaitSynchAny':
            wait = manager.waits.get(tid)
            if (not isinstance(wait, thread_wait_3ds.WaitState) or wait.thread is not thread
                    or wait.context is None or manager.contexts.get(tid) is not wait.context
                    or manager.backing_waiters.get(wait.backing, {}).get(tid) is not wait):
                return False
        else:
            return False
    return current.thread_id not in manager.waits


def same_plan(old, new):
    return (isinstance(old, wait_n_3ds.WaitNPlan)
            and old.address == new.address and old.handles == new.handles
            and old.signaled == new.signaled and old.winner == new.winner
            and len(old.refs) == len(new.refs) and len(old.backings) == len(new.backings)
            and all(a is b for a, b in zip(old.refs, new.refs, strict=True))
            and all(a is b for a, b in zip(old.backings, new.backings, strict=True)))


def execute(runner, uc, pc, plan):
    """Revalidate then commit, or return a terminal failure without a Result."""
    def fail(reason, **detail):
        return {'ok': False, 'reason': reason, **detail}

    kernel = runner.kernel
    if (not isinstance(kernel, kernel_3ds.Kernel3DS) or not valid_threads(kernel)
            or type(pc) is not int or pc < 0 or pc > 0xFFFFFFFB or pc & 3):
        return fail('wait_n_thread_or_pc_invalid')
    try:
        checked = wait_n_3ds.prepare(runner, uc)
        if not checked['ok']:
            return fail('wait_n_preflight_failed', detail=checked['reason'])
        fresh = checked['plan']
        if not same_plan(plan, fresh):
            return fail('wait_n_stale_plan')
        before = thread_boot.snapshot(uc)
        if before['gpr']['pc'] != pc or before['gpr']['cpsr'] & 0x20:
            return fail('wait_n_pc_or_mode_invalid')
        selected = fresh.backings[fresh.winner]
        signal_before = tuple(event.signaled for event in fresh.backings)
        fields_before = tuple(dict(vars(event)) for event in fresh.backings)
        backend = kernel.service_registry['APT:A'].transport.server_backend
        if not isinstance(backend, kernel_3ds.APTServerService) or backend.application is None:
            return fail('wait_n_preflight_failed', detail='missing_apt_application')
        slot = backend.application
        pending_before = copy.deepcopy(slot.pending)
    except Exception as error:  # noqa: BLE001 - fail closed at the backend boundary
        return fail('wait_n_preflight_exception', error=str(error))

    expected = copy.deepcopy(before)
    expected['gpr'].update(r0=0, r1=fresh.winner, pc=pc + 4)
    try:
        for reg, value in zip(REGS, (0, fresh.winner, pc + 4), strict=True):
            uc.reg_write(reg, value)
        if thread_boot.snapshot(uc) != expected:
            raise RuntimeError('CPU readback mismatch')
        selected.signaled = False  # OneShot Acquire, and no other model mutation
        if (tuple(event.signaled for event in fresh.backings)
                != tuple(False if i == fresh.winner else value for i, value in enumerate(signal_before))
                or slot.pending != pending_before):
            raise RuntimeError('event or pending readback mismatch')
        for i, event in enumerate(fresh.backings):
            expected_fields = dict(fields_before[i])
            if i == fresh.winner:
                expected_fields['signaled'] = False
            if vars(event) != expected_fields:
                raise RuntimeError('event fields changed unexpectedly')
    except Exception as error:  # noqa: BLE001 - rollback and verify every transaction failure
        errors = []
        for event, value in zip(fresh.backings, signal_before, strict=True):
            try:
                if event.signaled is not value:
                    event.signaled = value
            except Exception as restore_error:  # noqa: BLE001
                errors.append('event restoration: ' + str(restore_error))
        for reg, name in zip(REGS, NAMES, strict=True):
            try:
                uc.reg_write(reg, before['gpr'][name])
            except Exception as restore_error:  # noqa: BLE001
                errors.append('register restoration: ' + str(restore_error))
        try:
            if thread_boot.snapshot(uc) != before:
                errors.append('full architecture restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001
            errors.append('architecture verification: ' + str(restore_error))
        try:
            if (any(vars(event) != fields for event, fields in zip(fresh.backings, fields_before, strict=True))
                    or slot.pending != pending_before):
                errors.append('model restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001
            errors.append('model verification: ' + str(restore_error))
        return fail('wait_n_rollback_failed' if errors else 'wait_n_failed_rolled_back',
                    error=str(error), restoration_confirmed=not errors, restore_errors=errors)
    return {'ok': True, 'handle': fresh.handles[fresh.winner], 'index': fresh.winner,
            'backing': selected, 'ref': fresh.refs[fresh.winner],
            'signaled_before': signal_before, 'signaled_after': tuple(e.signaled for e in fresh.backings),
            'architecture_before': before, 'architecture_after': expected}
