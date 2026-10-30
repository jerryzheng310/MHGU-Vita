"""Narrow APT mutex contention preparation and isolated model-only commit.

Preparation is read-only and plans are staleable. Commit never produces a guest
result, loads a CPU context, runs a guest, or implements a timer or wake.
"""
import hashlib
import json

from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcContext

import apt_lock_3ds
import apt_mutex_3ds
import thread_boot
from kernel_3ds import ThreadState
from thread_wait_3ds import WaitState

PROFILE = 'apt-contended-prepare'


def prepare(kernel, handle, low, high, mode='arm', size=4):
    def no(reason):
        return {'ok': False, 'reason': reason, 'result_ready': False}

    if kernel is None or kernel.mutex_waits not in (PROFILE, *apt_mutex_3ds.CONTENDED_WAIT_PROFILES):
        return no('profile_disabled')
    if (mode != 'arm' or type(size) is not int or size != 4 or type(low) is not int
            or type(high) is not int or (low, high) != (0xffffffff, 0xffffffff)):
        return no('unsupported_mode_or_timeout')
    manager, waiter, handles = kernel.thread_manager, kernel.thread_state, kernel.handles
    if (manager is None or not isinstance(waiter, ThreadState) or not manager.owns(waiter)
            or waiter is manager.primary or manager.current_id != waiter.thread_id
            or manager.status.get(waiter.thread_id) != 'Running' or handles is None
            or kernel.process_identity is None or type(handle) is not int):
        return no('invalid_running_waiter')
    ref = handles.lookup(handle)
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    if (not isinstance(ref, apt_lock_3ds.ServiceMutexRef) or ref.closed or ref.handle != handle
            or ref.owner_pid != kernel.process_identity.pid or ref.backing is None
            or backend is None or ref.backing is not backend.lock):
        return no('invalid_service_mutex_identity')
    backing = ref.backing
    owner = manager.primary
    if (not isinstance(backing, apt_lock_3ds.ServiceMutexBacking) or not backing.service_owned
            or backing.destroyed or type(backing.guest_refs) is not int or backing.guest_refs < 1
            or not isinstance(owner, ThreadState) or not manager.owns(owner)
            or backing.holding_owner is not owner or owner.held_mutexes != {backing}
            or backing.recursion != 1 or backing.waiters or waiter.held_mutexes or waiter.pending_mutexes
            or waiter.thread_id in manager.waits or manager.backing_waiters.get(backing)):
        return no('unsupported_mutex_ownership_or_waiters')
    ids = set(manager.threads)
    if ids != set(manager.status) or ids != set(manager.priorities) or ids != set(manager.nominal_priorities):
        return no('inconsistent_scheduler_tables')
    for tid, thread in manager.threads.items():
        if (not isinstance(thread, ThreadState) or thread.thread_id != tid or not manager.owns(thread)
                or type(manager.priorities[tid]) is not int or not 0 <= manager.priorities[tid] <= 63
                or type(manager.nominal_priorities[tid]) is not int or not 0 <= manager.nominal_priorities[tid] <= 63):
            return no('invalid_thread_or_priority')
        if thread is owner or thread is waiter:
            continue
        wait = manager.waits.get(tid)
        if (manager.status[tid] != 'WaitSynchAny' or not isinstance(wait, WaitState)
                or wait.thread is not thread or not isinstance(wait.context, UcContext)
                or manager.contexts.get(tid) is not wait.context
                or manager.backing_waiters.get(wait.backing, {}).get(tid) is not wait
                or thread.held_mutexes or thread.pending_mutexes):
            return no('unsupported_competing_thread')
    if set(manager.waits) != ids - {owner.thread_id, waiter.thread_id}:
        return no('inconsistent_waits')
    for waited_backing, waiters in manager.backing_waiters.items():
        if any(tid not in manager.waits or manager.waits[tid] is not wait
               or wait.backing is not waited_backing for tid, wait in waiters.items()):
            return no('inconsistent_backing_waiters')
    context = manager.contexts.get(owner.thread_id)
    if (manager.status.get(owner.thread_id) != 'Ready' or not isinstance(context, UcContext)
            or context is not manager.creation_context_archives_by_child.get(waiter.thread_id)
            or context is not manager.creation_context_archives.get(owner.thread_id)):
        return no('missing_ready_owner_creation_epoch')
    wp, op = manager.priorities[waiter.thread_id], manager.priorities[owner.thread_id]
    nominal = manager.nominal_priorities[owner.thread_id]
    if (manager.nominal_priorities[waiter.thread_id] != wp or op != nominal
            or type(backing.priority) is not int or backing.priority != op or wp >= op):
        return no('unsupported_priority_chain')
    return {'ok': True, 'result_ready': False, 'manager': manager, 'waiter': waiter,
            'owner': owner, 'backing': backing, 'ref': ref, 'handle': handle,
            'owner_context': context, 'creation_epoch_child': waiter,
            'owner_status_before': 'Ready', 'waiter_status_before': 'Running',
            'owner_nominal': nominal, 'owner_effective_before': op,
            'mutex_priority_before': backing.priority, 'waiter_priority': wp,
            'mutex_priority_after': wp, 'owner_effective_after': min(nominal, wp),
            'priority_source': 'sole held mutex; best waiter then min(owner nominal, held mutex priority)',
            'selected_ready': owner,
            'peer_snapshot': tuple((tid, thread, manager.status[tid], manager.priorities[tid],
                                    manager.nominal_priorities[tid], manager.waits.get(tid),
                                    manager.contexts.get(tid))
                                   for tid, thread in manager.threads.items())}


class MutexWaitState:
    """Strong references to the actual thread, mutex and saved Unicorn context."""
    def __init__(self, thread, backing, handle, trap_pc, context, context_record, tls_bytes_sha256_at_block):
        self.thread, self.backing = thread, backing
        self.original_handle, self.trap_pc = handle, trap_pc
        self.deferred_resume_pc = trap_pc + 4
        self.context, self.context_record = context, context_record
        self.tls_bytes_sha256_at_block = tls_bytes_sha256_at_block
        self.timeout_s64 = -1
        self.result_ready = self.timer_scheduled = self.wake_implemented = False

    def as_record(self):
        return {'type': 'MutexWaitState', 'waiting_thread_id': self.thread.thread_id,
                'original_handle': self.original_handle, 'trap_pc': self.trap_pc,
                'deferred_resume_pc': self.deferred_resume_pc, 'timeout_s64': -1,
                'result_ready': False, 'timer_scheduled': False, 'wake_implemented': False,
                'svc_complete': False, 'blocked_context': self.context_record,
                'tls_bytes_sha256_at_block': self.tls_bytes_sha256_at_block,
                'backing': self.backing.as_record(), 'holds_waiter_thread_strong_reference': True,
                'holds_backing_strong_reference': True}


def _checkpoint(stage):
    """Fault injection boundary for rollback tests."""


def commit(kernel, plan, uc, context, trap_pc):
    """Publish only the model graph; never restore a context or execute guest code."""
    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'result_ready': False, **extra}

    if not isinstance(plan, dict) or not plan.get('ok'):
        return no('invalid_plan')
    fresh = prepare(kernel, plan.get('handle'), 0xffffffff, 0xffffffff)
    if not fresh.get('ok'):
        return no('stale_plan')
    identity = ('manager', 'waiter', 'owner', 'backing', 'ref', 'owner_context',
                'creation_epoch_child', 'selected_ready')
    values = ('handle', 'owner_status_before', 'waiter_status_before', 'owner_nominal',
              'owner_effective_before', 'mutex_priority_before', 'waiter_priority',
              'mutex_priority_after', 'owner_effective_after')
    old_peers, new_peers = plan.get('peer_snapshot'), fresh['peer_snapshot']
    if (any(plan.get(key) is not fresh[key] for key in identity)
            or any(plan.get(key) != fresh[key] for key in values)
            or not isinstance(old_peers, tuple) or len(old_peers) != len(new_peers)):
        return no('stale_plan')
    for old, new in zip(old_peers, new_peers):
        if (not isinstance(old, tuple) or len(old) != 7 or old[0] != new[0]
                or old[1] is not new[1] or old[2:5] != new[2:5]
                or old[5] is not new[5] or old[6] is not new[6]):
            return no('stale_plan')
    if (not isinstance(uc, Uc) or not isinstance(context, UcContext)
            or type(trap_pc) is not int or not 0 <= trap_pc <= 0xfffffffb or trap_pc % 4):
        return no('invalid_context')
    try:
        registers = ([getattr(arm, f'UC_ARM_REG_R{i}') for i in range(13)]
                     + [arm.UC_ARM_REG_SP, arm.UC_ARM_REG_LR, arm.UC_ARM_REG_PC,
                        arm.UC_ARM_REG_CPSR, arm.UC_ARM_REG_FPSCR, arm.UC_ARM_REG_FPEXC]
                     + list(thread_boot.D_REGS))
        if (any(context.reg_read(reg) != uc.reg_read(reg) for reg in registers)
                or context.reg_read(arm.UC_ARM_REG_PC) != trap_pc
                or getattr(uc, 'cpr_read')(15, 0, 13, 0, 3, 0, False) != fresh['waiter'].slot_base):  # noqa: B009
            return no('context_mismatch')
        context_record = {'architecture': thread_boot.snapshot(uc),
                          'unicorn_context_sha256': hashlib.sha256(bytes(context)).hexdigest()}
        json.dumps(context_record)
        tls_hash = hashlib.sha256(bytes(uc.mem_read(fresh['waiter'].slot_base,
                                                    fresh['waiter'].slot_size))).hexdigest()
    except Exception:  # noqa: BLE001 - fail closed for backend/context read failures
        return no('context_validation_failed')
    manager, waiter, owner, backing = (fresh[k] for k in ('manager', 'waiter', 'owner', 'backing'))
    tid, owner_id = waiter.thread_id, owner.thread_id
    wait = MutexWaitState(waiter, backing, fresh['handle'], trap_pc, context, context_record, tls_hash)
    decision = {'source': 'Mutex::AddWaitingThread -> UpdatePriority',
                'waiter_thread_id': tid, 'owner_thread_id': owner_id,
                'mutex_priority_before': fresh['mutex_priority_before'],
                'mutex_priority_after': fresh['mutex_priority_after'],
                'owner_effective_before': fresh['owner_effective_before'],
                'owner_effective_after': fresh['owner_effective_after'],
                'ready_priority_changed': True, 'selected_ready_thread_id': owner_id,
                'context_loaded': False, 'guest_resumed': False}
    # Preserve container identities, contents and field references for rollback.
    before = (dict(manager.waits), dict(manager.backing_waiters), dict(manager.contexts),
              dict(manager.status), dict(manager.priorities), list(manager.mutex_reschedules),
              backing.waiters, set(waiter.pending_mutexes), backing.priority)
    try:
        manager.waits[tid] = wait
        manager.backing_waiters[backing] = {tid: wait}
        manager.contexts[tid] = context
        _checkpoint('relations')
        backing.waiters = (waiter,)
        waiter.pending_mutexes.add(backing)
        manager.status[tid] = 'WaitSynchAny'
        backing.priority = fresh['mutex_priority_after']
        manager.priorities[owner_id] = fresh['owner_effective_after']
        manager.mutex_reschedules.append(decision)
        _checkpoint('priority')
    except Exception:  # noqa: BLE001 - any publication failure requires rollback
        try:
            for target, saved in zip((manager.waits, manager.backing_waiters, manager.contexts,
                                      manager.status, manager.priorities), before[:5]):
                target.clear()
                target.update(saved)
            manager.mutex_reschedules[:] = before[5]
            backing.waiters = before[6]
            waiter.pending_mutexes.clear()
            waiter.pending_mutexes.update(before[7])
            backing.priority = before[8]
            restored = (manager.waits == before[0] and manager.backing_waiters == before[1]
                        and manager.contexts == before[2] and manager.status == before[3]
                        and manager.priorities == before[4] and manager.mutex_reschedules == before[5]
                        and backing.waiters is before[6] and waiter.pending_mutexes == before[7]
                        and backing.priority == before[8])
        except Exception:  # noqa: BLE001 - report inability to confirm rollback
            restored = False
        return no('commit_rolled_back' if restored else 'commit_rollback_unconfirmed',
                  restoration_confirmed=restored)
    return {'ok': True, 'wait': wait, 'decision': decision, 'selected_ready': owner,
            'result_ready': False, 'context_loaded': False, 'guest_resumed': False}
