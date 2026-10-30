"""Undispatched, atomic ClearEvent completion; unconfirmed rollback is terminal."""
import copy

from unicorn import arm_const as arm

import clear_event_3ds
import kernel_3ds
import thread_boot


def execute(runner, uc, pc, plan):
    def fail(reason, **detail):
        return {'ok': False, 'reason': reason, **detail}

    try:
        kernel = runner.kernel
        manager = kernel.thread_manager
        current = kernel.thread_state
        if (not isinstance(kernel, kernel_3ds.Kernel3DS) or manager is None
                or not isinstance(current, kernel_3ds.ThreadState) or not manager.owns(current)
                or manager.current_id != current.thread_id
                or manager.status.get(current.thread_id) != 'Running'
                or type(pc) is not int or pc < 0 or pc > 0xFFFFFFFB or pc & 3):
            return fail('clear_event_thread_or_pc_invalid')
        checked = clear_event_3ds.prepare(runner, uc)
        if not checked['ok']:
            return fail('clear_event_preflight_failed', detail=checked['reason'])
        fresh = checked['plan']
        if (not isinstance(plan, clear_event_3ds.ClearEventPlan)
                or plan.handle != fresh.handle or plan.ref is not fresh.ref
                or plan.backing is not fresh.backing or plan.table is not fresh.table
                or plan.signaled is not fresh.signaled):
            return fail('clear_event_stale_plan')
        before = thread_boot.snapshot(uc)
        if before['gpr']['pc'] != pc or before['gpr']['cpsr'] & 0x20:
            return fail('clear_event_pc_or_mode_invalid')
        fields = dict(vars(fresh.backing))
    except Exception as error:  # noqa: BLE001
        return fail('clear_event_preflight_exception', error=str(error))

    expected = copy.deepcopy(before)
    expected['gpr'].update(r0=0, pc=pc + 4)
    try:
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, pc + 4)
        if thread_boot.snapshot(uc) != expected:
            raise RuntimeError('CPU readback mismatch')
        fresh.backing.signaled = False
        expected_fields = dict(fields, signaled=False)
        if vars(fresh.backing) != expected_fields:
            raise RuntimeError('event readback mismatch')
    except Exception as error:  # noqa: BLE001
        errors = []
        try:
            if fresh.backing.signaled is not fresh.signaled:
                fresh.backing.signaled = fresh.signaled
        except Exception as restore_error:  # noqa: BLE001
            errors.append('event restoration: ' + str(restore_error))
        for reg, name in ((arm.UC_ARM_REG_R0, 'r0'), (arm.UC_ARM_REG_PC, 'pc')):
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
            if vars(fresh.backing) != fields:
                errors.append('model restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001
            errors.append('model verification: ' + str(restore_error))
        return fail('clear_event_rollback_failed' if errors else 'clear_event_failed_rolled_back',
                    error=str(error), restoration_confirmed=not errors, restore_errors=errors)
    return {'ok': True, 'handle': fresh.handle, 'ref': fresh.ref, 'backing': fresh.backing,
            'signaled_before': fresh.signaled, 'signaled_after': False,
            'architecture_before': before, 'architecture_after': expected}
