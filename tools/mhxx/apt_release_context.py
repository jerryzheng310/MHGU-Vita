"""Isolated dual-context staging only; no model release, wake or guest execution.

Call synchronously outside emulation. The returned contexts are not published.
"""
from copy import deepcopy
from weakref import WeakKeyDictionary

import apt_release_3ds
import exclusive_boot
import thread_boot
from kernel_3ds import Kernel3DS
from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcContext


class _StageToken:
    pass


_issued = WeakKeyDictionary()


def _consume(token, kernel, uc, plan, staged):
    """Consume a one-shot stage receipt, bound to actual objects and immutable evidence."""
    try:
        record = _issued.pop(token, None)
        if record is None or record['kernel'] is not kernel or record['uc'] is not uc:
            return False
        if any(plan.get(k) is not v for k, v in record['identities'].items()):
            return False
        if any(plan.get(k) != v for k, v in record['values'].items()):
            return False
        m = plan['manager']
        if (tuple((tid, thread, m.status[tid], m.priorities[tid], m.nominal_priorities[tid],
                   m.waits.get(tid), m.contexts.get(tid)) for tid, thread in m.threads.items()) != record['peers']
                or bytes(plan['waiter_context']) != record['blocked_context_bytes']
                or plan['wait'].context_record != record['blocked_context_record']):
            return False
        for name in ('owner', 'waiter'):
            ctx = staged.get(name + '_context')
            if (ctx is not record[name + '_context'] or bytes(ctx) != record[name + '_bytes']
                    or staged.get(name + '_before') != record[name + '_before']
                    or staged.get(name + '_staged') != record[name + '_staged']):
                return False
        return thread_boot.snapshot(uc) == record['owner_before']
    except Exception:  # noqa: BLE001 - invalid receipts/readback fail closed
        return False


def stage(kernel, uc, plan, trap_pc):
    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'result_ready': False, **extra}

    if (not isinstance(kernel, Kernel3DS) or not isinstance(uc, Uc) or not isinstance(plan, dict)
            or plan.get('ok') is not True or type(trap_pc) is not int
            or not 0 <= trap_pc <= 0xfffffffb or trap_pc % 4):
        return no('invalid_input')
    fresh = apt_release_3ds.prepare(kernel, plan.get('handle'))
    identities = ('manager', 'owner', 'waiter', 'ref', 'backing', 'wait',
                  'owner_context_archive', 'waiter_context', 'selected_ready')
    values = ('handle', 'waiter_trap_pc', 'waiter_saved_r0', 'owner_nominal',
              'owner_effective_before', 'owner_effective_after', 'waiter_nominal',
              'waiter_effective_before', 'waiter_effective_after', 'mutex_priority_before',
              'mutex_priority_after', 'recursion_before', 'waiter_count_before')
    if (not fresh.get('ok') or any(plan.get(k) is not fresh.get(k) for k in identities)
            or any(plan.get(k) != fresh.get(k) for k in values)):
        return no('stale_plan')
    m, owner, waiter, wait = (fresh[k] for k in ('manager', 'owner', 'waiter', 'wait'))
    original = None
    before = None
    phase = 'capture'

    def restore(context, tid, architecture):
        try:
            uc.context_restore(context)
        finally:
            exclusive_boot.context_loaded(m, tid, 'release staging restore attempted; monitor clear unverified')
        # Unicorn's opaque context does not reliably restore these CP15 TLS registers.
        getattr(uc, 'cpr_write')(15, 0, 13, 0, 3, 0, False, architecture['tpidruro'])  # noqa: B009
        getattr(uc, 'cpr_write')(15, 0, 13, 0, 2, 0, False, architecture['tpidrurw'])  # noqa: B009
        actual = thread_boot.snapshot(uc)
        if actual != architecture:
            raise RuntimeError('restored architecture mismatch')
        return actual

    try:
        before = thread_boot.snapshot(uc)
        gpr = before['gpr']
        if (gpr['pc'] != trap_pc or gpr['r0'] != fresh['handle'] or gpr['cpsr'] & 0x20
                or before['tpidruro'] != owner.slot_base):
            return no('invalid_live_trap')
        original = uc.context_save()
        if not isinstance(original, UcContext):
            raise TypeError('invalid saved context')
        phase = 'stage_owner'
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, trap_pc + 4)
        expected_owner = deepcopy(before)
        expected_owner['gpr']['r0'], expected_owner['gpr']['pc'] = 0, trap_pc + 4
        owner_arch = thread_boot.snapshot(uc)
        if owner_arch != expected_owner:
            raise RuntimeError('owner stage readback mismatch')
        owner_context = uc.context_save()
        if not isinstance(owner_context, UcContext):
            raise TypeError('invalid staged owner context')
        phase = 'restore_waiter'
        waiter_before = wait.context_record['architecture']
        if waiter_before['tpidruro'] != waiter.slot_base:
            raise RuntimeError('waiter TLS mismatch')
        restore(fresh['waiter_context'], waiter.thread_id, waiter_before)
        phase = 'stage_waiter'
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, wait.deferred_resume_pc)
        expected_waiter = deepcopy(waiter_before)
        expected_waiter['gpr']['r0'], expected_waiter['gpr']['pc'] = 0, wait.deferred_resume_pc
        waiter_arch = thread_boot.snapshot(uc)
        if waiter_arch != expected_waiter:
            raise RuntimeError('waiter stage readback mismatch')
        waiter_context = uc.context_save()
        if not isinstance(waiter_context, UcContext):
            raise TypeError('invalid staged waiter context')
        phase = 'restore_owner'
        restore(original, owner.thread_id, before)
        token = _StageToken()
        _issued[token] = {'kernel': kernel, 'uc': uc,
                          'identities': {key: fresh[key] for key in identities},
                          'values': {key: fresh[key] for key in values},
                          'peers': tuple((tid, thread, m.status[tid], m.priorities[tid],
                                          m.nominal_priorities[tid], m.waits.get(tid), m.contexts.get(tid))
                                         for tid, thread in m.threads.items()),
                          'blocked_context_bytes': bytes(wait.context),
                          'blocked_context_record': deepcopy(wait.context_record),
                          'owner_context': owner_context, 'waiter_context': waiter_context,
                          'owner_bytes': bytes(owner_context), 'waiter_bytes': bytes(waiter_context),
                          'owner_before': deepcopy(before), 'owner_staged': deepcopy(owner_arch),
                          'waiter_before': deepcopy(waiter_before), 'waiter_staged': deepcopy(waiter_arch)}
        return {'ok': True, 'result_ready': False, 'guest_resumed': False, '_token': token,
                'owner_context': owner_context, 'waiter_context': waiter_context,
                'owner_before': before, 'owner_staged': owner_arch,
                'waiter_before': deepcopy(waiter_before), 'waiter_staged': waiter_arch,
                'pc_policy': 'host compatibility: saved trap PC + 4; hardware PC behavior not established',
                'source': 'ReleaseMutex Result and WaitSynchronization callback R0; staging only',
                'exclusive_monitor_clear_verified': False}
    except Exception as error:  # noqa: BLE001 - fail closed and attempt full live-context rollback
        restored = False
        if isinstance(original, UcContext) and before is not None:
            try:
                restore(original, owner.thread_id, before)
                restored = True
            except Exception:  # noqa: BLE001 - rollback cannot be attested
                restored = False
        return no('release_context_stage_failed' if restored else 'release_context_rollback_failed',
                  phase=phase, error=str(error), terminal=True, restoration_confirmed=restored)
