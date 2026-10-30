"""Narrow Runner boundary for the opt-in ClearEvent transaction."""
import copy

import clear_event_3ds
import clear_event_boot
import notification_boot
import service_handles_boot
import wait_n_runner
from unicorn import arm_const as arm


def request(runner, uc, pc, raw, mode):
    def stop(reason, **detail):
        category = (reason if reason in ('clear_event_rollback_failed', 'clear_event_postcommit_observation_failed')
                    else 'clear_event_failclosed')
        runner.stop(category, {'pc': pc, 'bytes': raw.hex(), 'mode': mode,
                               'svc_immediate': 0x19, 'reason': reason, **detail})

    committed = False
    try:
        checked = clear_event_3ds.prepare(runner, uc)
        if not checked['ok']:
            stop('clear_event_preflight_failed', detail=checked['reason'])
            return
        plan = checked['plan']
        kernel = runner.kernel
        slot = kernel.service_registry['APT:A'].transport.server_backend.application
        before = {'event': copy.deepcopy(plan.backing.as_record()),
                  'pending': copy.deepcopy(slot.as_record()['pending']),
                  'shared': notification_boot.conserved_state(runner, uc),
                  'blocked': service_handles_boot.blocked_state(kernel, uc),
                  'objects': wait_n_runner.objects_snapshot(kernel)}
        result = clear_event_boot.execute(runner, uc, pc, plan)
        if not result['ok']:
            stop(result['reason'], transaction=result)
            return
        committed = True
        after = {'event': copy.deepcopy(plan.backing.as_record()),
                 'pending': copy.deepcopy(slot.as_record()['pending']),
                 'shared': notification_boot.conserved_state(runner, uc),
                 'blocked': service_handles_boot.blocked_state(kernel, uc),
                 'objects': wait_n_runner.objects_snapshot(kernel)}
        rec = {'pc': pc, 'owner_thread_id': kernel.thread_state.thread_id,
               'handle': result['handle'], 'ref_type': plan.ref.type,
               'backing_type': type(plan.backing).__name__,
               'signaled_before': result['signaled_before'], 'signaled_after': result['signaled_after'],
               'architecture_before': result['architecture_before'], 'architecture_after': result['architecture_after'],
               'before': before, 'after': after, 'native_return': {'verified': False, 'awaiting_bx': pc == 0x12d694}}
        runner.clear_event_calls.append(rec)
        runner.events.append({'pc': pc, 'kind': 'svc_handled', 'svc': 0x19, 'mode': mode,
                              'thread_id': kernel.thread_state.thread_id})
    except Exception as error:  # noqa: BLE001 - terminal boundary, never fall through
        if committed:
            stop('clear_event_postcommit_observation_failed', error=str(error),
                 transaction_committed=True, cpu_result_published=True, event_effect_committed=True)
        else:
            stop('clear_event_boundary_exception', error=str(error))


def after_instruction(runner, uc, pc):
    try:
        _observe(runner, uc, pc)
    except Exception:  # noqa: BLE001 - observation must not affect execution
        return


def _observe(runner, uc, pc):
    for rec in runner.clear_event_calls:
        watch = rec['native_return']
        if watch.get('verified') or rec['pc'] != 0x12d694:
            continue
        manager = runner.kernel.thread_manager
        if 'target' in watch:
            target = watch.pop('target')
            cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
            if (manager.current_id == rec['owner_thread_id'] and pc == target
                    and cpsr & 0x20 and uc.reg_read(arm.UC_ARM_REG_R0) == 0):
                watch.update(verified=True, pc=pc, bytes=bytes(uc.mem_read(pc, 2)).hex(), r0=0)
        elif watch.pop('awaiting_bx', False):
            if (manager.current_id == rec['owner_thread_id'] and pc == 0x12d698
                    and not uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20
                    and bytes(uc.mem_read(pc, 4)) == bytes.fromhex('1eff2fe1')):
                lr = uc.reg_read(arm.UC_ARM_REG_LR)
                if lr & 1:
                    watch['target'] = lr & ~1
