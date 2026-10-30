"""Conservative exclusive-monitor boundary after context loads, NOT atomics HLE.

Backend ClearExclusiveState API unproven: never patch guest/opaque context.
Only unconditional ARM word LDREX + actual read + next hook, or completed
CLREX, permits native STREX. Conditional exclusives fail closed, even false.
"""
from unicorn import arm_const as arm


def context_loaded(manager, thread_id, reason):
    manager.exclusive_generation += 1
    manager.exclusive = {'thread_id': thread_id, 'generation': manager.exclusive_generation,
                         'trusted': False, 'reason': reason, 'backend_monitor_clear_verified': False}
    manager.exclusive_pending = None


def next_instruction(runner, pc):
    manager = runner.kernel.thread_manager if runner.kernel is not None else None
    if manager is None:
        return
    pending = manager.exclusive_pending
    if pending is None:
        return
    manager.exclusive_pending = None
    complete = (manager.current_id == pending['thread_id'] and pc == pending['pc'] + 4
                and (pending['kind'] == 'clrex' or pending['memory_read_seen']))
    manager.exclusive['trusted'] = complete
    manager.exclusive['reason'] = 'completed_native_' + pending['kind'] if complete else 'exclusive_completion_unproven'
    if len(manager.exclusive_events) < 24:
        manager.exclusive_events.append({**pending, 'completion_pc': pc, 'completed': complete})


def guard(runner, uc, pc, raw, mnemonic, thumb):
    manager = runner.kernel.thread_manager if runner.kernel is not None else None
    if manager is None or manager.exclusive_generation == 0:
        return True
    if not mnemonic.startswith(('ldrex', 'strex', 'clrex')):
        return True
    condition = int.from_bytes(raw, 'little') >> 28
    reason = None
    if thumb or (mnemonic.startswith(('ldrex', 'strex')) and condition != 0xE):
        reason = 'conditional_or_thumb_exclusive_unsupported'
    elif mnemonic not in ('ldrex', 'strex', 'clrex'):
        reason = 'exclusive_variant_unsupported'
    elif mnemonic == 'strex' and not manager.exclusive.get('trusted'):
        reason = 'exclusive_state_unverified_after_context_load'
    if reason is not None:
        runner.stop('exclusive_failclosed', {'pc': pc, 'bytes': raw.hex(), 'reason': reason,
                    'thread_id': manager.current_id, 'monitor': dict(manager.exclusive),
                    'detail': 'backend clear unverified; no native exclusive completion witness in this context load'})
        return False
    manager.exclusive['trusted'] = False  # each native STREX consumes permission, success is CPU-produced
    if mnemonic in ('ldrex', 'clrex'):
        manager.exclusive_pending = {'pc': pc, 'bytes': raw.hex(), 'kind': mnemonic,
                                     'thread_id': manager.current_id, 'memory_read_seen': False}
    return True


def memory_read(runner, uc, address, size):
    manager = runner.kernel.thread_manager if runner.kernel is not None else None
    if manager is None:
        return
    pending = manager.exclusive_pending
    if (pending is not None and pending['kind'] == 'ldrex' and pending['thread_id'] == manager.current_id
            and pending['pc'] == uc.reg_read(arm.UC_ARM_REG_PC) and size == 4):
        pending['memory_read_seen'] = True
        pending['actual_read_address'] = address
