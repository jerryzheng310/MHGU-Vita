"""Read-only plan for the single-owner/single-waiter APT mutex release subset.

No release, wake, scheduler, CPU reply or guest execution is implemented here.
"""
import apt_contended_3ds
import apt_lock_3ds
import notification_3ds
import ready_context_binding
from kernel_3ds import ThreadState
from thread_wait_3ds import WaitState
from unicorn import arm_const as arm
from unicorn.unicorn import UcContext

THREAD_PRIO_LOWEST = 63  # Azahar thread.h:30-36


def prepare(kernel, handle, mode='arm', size=4):
    def no(reason):
        return {'ok': False, 'reason': reason, 'result_ready': False}

    try:
        if mode != 'arm' or type(size) is not int or size != 4 or type(handle) is not int:
            return no('unsupported_input')
        m, owner, handles = kernel.thread_manager, kernel.thread_state, kernel.handles
        if (m is None or handles is None or kernel.process_identity is None
                or not isinstance(owner, ThreadState) or owner is not m.primary or not m.owns(owner)
                or m.current_id != owner.thread_id or m.status.get(owner.thread_id) != 'Running'):
            return no('invalid_current_owner')
        ref = handles.lookup(handle)
        entry = kernel.service_registry.get('APT:A')
        backend = entry.transport.server_backend if entry is not None else None
        if (not isinstance(ref, apt_lock_3ds.ServiceMutexRef) or ref.closed or ref.handle != handle
                or ref.owner_pid != kernel.process_identity.pid or backend is None
                or ref.backing is not backend.lock or not isinstance(ref.backing, apt_lock_3ds.ServiceMutexBacking)):
            return no('invalid_mutex_identity')
        b = ref.backing
        if (b.service_owned is not True or b.destroyed is not False or type(b.guest_refs) is not int
                or b.guest_refs < 1 or b.holding_owner is not owner or type(b.recursion) is not int
                or b.recursion != 1 or owner.held_mutexes != {b} or owner.pending_mutexes
                or not isinstance(b.waiters, tuple) or len(b.waiters) != 1):
            return no('invalid_ownership_or_waiter_count')
        waiter = b.waiters[0]
        if (not isinstance(waiter, ThreadState) or waiter is owner or not m.owns(waiter)
                or m.status.get(waiter.thread_id) != 'WaitSynchAny'
                or waiter.pending_mutexes != {b} or waiter.held_mutexes):
            return no('invalid_waiter')
        wait = m.waits.get(waiter.thread_id)
        if (not isinstance(wait, apt_contended_3ds.MutexWaitState) or wait.thread is not waiter
                or wait.backing is not b or wait.original_handle != handle or wait.timeout_s64 != -1
                or wait.result_ready is not False or wait.timer_scheduled is not False
                or wait.wake_implemented is not False or not isinstance(wait.context, UcContext)
                or m.contexts.get(waiter.thread_id) is not wait.context
                or m.backing_waiters.get(b) != {waiter.thread_id: wait}
                or type(wait.trap_pc) is not int or not 0 <= wait.trap_pc <= 0xfffffffb
                or wait.trap_pc % 4 or wait.deferred_resume_pc != wait.trap_pc + 4
                or wait.context.reg_read(arm.UC_ARM_REG_PC) != wait.trap_pc
                or wait.context.reg_read(arm.UC_ARM_REG_R0) != handle):
            return no('invalid_wait_state')
        ids = set(m.threads)
        if ids != set(m.status) or ids != set(m.priorities) or ids != set(m.nominal_priorities):
            return no('invalid_scheduler_tables')
        for tid, thread in m.threads.items():
            if (type(tid) is not int or not isinstance(thread, ThreadState) or thread.thread_id != tid
                    or not m.owns(thread) or type(m.priorities[tid]) is not int
                    or not 0 <= m.priorities[tid] <= 63 or type(m.nominal_priorities[tid]) is not int
                    or not 0 <= m.nominal_priorities[tid] <= 63):
                return no('invalid_thread_or_priority')
            if thread is owner or thread is waiter:
                continue
            other = m.waits.get(tid)
            service = kernel.srv_service()
            registry = service.notification_registry if service is not None else None
            process = registry.records.get(kernel.process_identity.pid) if registry is not None else None
            if (m.status[tid] != 'WaitSynchAny' or not isinstance(other, WaitState)
                    or other.thread is not thread or not isinstance(other.context, UcContext)
                    or m.contexts.get(tid) is not other.context or process is None
                    or not process.notification_enabled or other.backing is not process.semaphore
                    or not isinstance(other.backing, notification_3ds.NotificationSemaphore)
                    or not other.backing.service_owned or other.backing.count != 0
                    or m.backing_waiters.get(other.backing, {}).get(tid) is not other
                    or thread.held_mutexes or thread.pending_mutexes):
                return no('unsupported_competing_thread')
        if set(m.waits) != ids - {owner.thread_id}:
            return no('inconsistent_waits')
        for backing, waits in m.backing_waiters.items():
            if not waits or any(m.waits.get(tid) is not w or w.backing is not backing for tid, w in waits.items()):
                return no('inconsistent_backing_waiters')
        owner_context = m.contexts.get(owner.thread_id)
        if (not isinstance(owner_context, UcContext)
                or owner_context is not m.creation_context_archives_by_child.get(waiter.thread_id)):
            return no('missing_owner_creation_epoch')
        op, on = m.priorities[owner.thread_id], m.nominal_priorities[owner.thread_id]
        wp, wn = m.priorities[waiter.thread_id], m.nominal_priorities[waiter.thread_id]
        if (wp != wn or type(b.priority) is not int or b.priority != wp
                or op != min(on, b.priority) or min(wn, THREAD_PRIO_LOWEST) >= on):
            return no('unsupported_priority_chain')
        return {'ok': True, 'result_ready': False, 'manager': m, 'owner': owner, 'waiter': waiter,
                'ref': ref, 'backing': b, 'wait': wait, 'handle': handle,
                'owner_context_archive': owner_context, 'waiter_context': wait.context,
                'owner_context_note': 'creation archive, not the current live CPU context or SVC14 trap',
                'waiter_trap_pc': wait.trap_pc, 'waiter_saved_r0': handle,
                'future_pc_policy': 'host policy only: saved trap PC + 4; not a hardware capture',
                'owner_nominal': on, 'owner_effective_before': op, 'owner_effective_after': on,
                'waiter_nominal': wn, 'waiter_effective_before': wp,
                'waiter_effective_after': min(wn, THREAD_PRIO_LOWEST),
                'mutex_priority_before': b.priority, 'mutex_priority_after': THREAD_PRIO_LOWEST,
                'recursion_before': b.recursion, 'waiter_count_before': 1,
                'selected_ready': waiter, 'context_loaded': False, 'wake_implemented': False,
                'event_order': ('release old owner', 'acquire for waiter', 'set pending result',
                                'remove waiter and update priority', 'resume waiter', 'preempt owner')}
    except Exception:  # noqa: BLE001 - malformed model/backend must fail closed
        return no('malformed_state')


def _model_checkpoint(stage):
    """Fault injection boundary; never executes guest code."""


def commit_model(kernel, uc, plan, staged):
    """Internal model-only handoff; the live CPU remains at the old owner's trap.

    The resulting two-Ready graph is an intentional intermediate state and must
    never be exposed to a runner before an atomic CPU/scheduler transaction exists.
    """
    return _commit_model(kernel, uc, plan, staged, None)


def _commit_model(kernel, uc, plan, staged, recovery):
    from copy import deepcopy

    import apt_release_context
    from unicorn.unicorn import Uc

    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'guest_resumed': False, **extra}

    if (not isinstance(plan, dict) or plan.get('ok') is not True or not isinstance(staged, dict)
            or staged.get('ok') is not True or not isinstance(uc, Uc)):
        return no('invalid_model_input')
    fresh = prepare(kernel, plan.get('handle'))
    identity = ('manager', 'owner', 'waiter', 'ref', 'backing', 'wait', 'owner_context_archive',
                'waiter_context', 'selected_ready')
    values = ('handle', 'waiter_trap_pc', 'waiter_saved_r0', 'owner_nominal', 'owner_effective_before',
              'owner_effective_after', 'waiter_nominal', 'waiter_effective_before', 'waiter_effective_after',
              'mutex_priority_before', 'mutex_priority_after', 'recursion_before', 'waiter_count_before')
    if (not fresh.get('ok') or any(plan.get(key) is not fresh.get(key) for key in identity)
            or any(plan.get(key) != fresh.get(key) for key in values)):
        return no('stale_plan')
    if not apt_release_context._consume(staged.get('_token'), kernel, uc, fresh, staged):
        return no('invalid_stage_receipt')
    m, owner, waiter, b, wait = (fresh[k] for k in ('manager', 'owner', 'waiter', 'backing', 'wait'))
    oid, wid = owner.thread_id, waiter.thread_id
    try:
        blocked_record = deepcopy(wait.as_record())
        history = {'kind': 'internal_mutex_release_model_only', 'blocked_wait_before': blocked_record,
                   'owner_thread_id': oid, 'waiter_thread_id': wid, 'handle': fresh['handle'],
                   'owner_effective_before': fresh['owner_effective_before'],
                   'owner_effective_after': fresh['owner_effective_after'],
                   'waiter_effective_after': fresh['waiter_effective_after'],
                   'mutex_priority_after': fresh['mutex_priority_after'],
                   'source': 'mutex.cpp:91-130; wait_object.cpp:86-105; host context staging policy',
                   'source_order': ['release old owner and restore priority', 'acquire for waiter',
                                    'stage pending result', 'remove waiter and update priority',
                                    'mark both ready and select candidate'],
                   'pc_policy': 'host compatibility: saved trap PC + 4; hardware PC behavior not established',
                   'owner_live_trap': deepcopy(staged['owner_before']),
                   'owner_staged_not_executed': deepcopy(staged['owner_staged']),
                   'waiter_trap': deepcopy(staged['waiter_before']),
                   'waiter_staged_not_executed': deepcopy(staged['waiter_staged']),
                   'context_loaded': False, 'guest_resumed': False}
        # Capture original containers and their contents; never replace live containers on rollback.
        containers = (m.waits, m.backing_waiters, m.contexts, m.status, m.priorities, m.nominal_priorities)
        saved = tuple(dict(x) for x in containers)
        old_history = list(m.wait_transitions)
        old_current, old_kernel_thread = m.current_id, kernel.thread_state
        old_sets = (owner.held_mutexes, owner.pending_mutexes, waiter.held_mutexes, waiter.pending_mutexes)
        set_contents = tuple(set(s) for s in old_sets)
        old_mutex = (b.holding_owner, b.recursion, b.priority, b.waiters, b.guest_refs)
        binding_checkpoint = ready_context_binding.checkpoint(m)
    except Exception as error:  # noqa: BLE001
        return no('model_snapshot_failed', error=str(error))
    try:
        owner.held_mutexes.remove(b)
        m.priorities[oid] = fresh['owner_effective_after']
        b.holding_owner = None
        b.recursion = 0
        _model_checkpoint('release')
        b.holding_owner = waiter
        b.recursion = 1
        waiter.held_mutexes.add(b)
        _model_checkpoint('acquire')
        # Result is staged only in the actual saved context, never written to guest memory.
        m.contexts[oid] = staged['owner_context']
        m.contexts[wid] = staged['waiter_context']
        _model_checkpoint('contexts')
        b.waiters = ()
        waiter.pending_mutexes.remove(b)
        del m.waits[wid]
        del m.backing_waiters[b]
        b.priority = fresh['mutex_priority_after']
        m.priorities[wid] = fresh['waiter_effective_after']
        _model_checkpoint('remove_waiter')
        m.status[oid] = m.status[wid] = 'Ready'
        # Fixed publication point: the real staged owner context is now main's Ready
        # context, so its provenance is sealed here in the same rollback boundary.
        bound = ready_context_binding.publish(kernel, uc, m, owner, staged)
        if not bound.get('ok'):
            raise RuntimeError('ready context binding refused: ' + str(bound.get('reason')))
        history['ready_context_binding'] = bound['record']
        m.wait_transitions.append(history)
        _model_checkpoint('ready_history')
        if recovery is not None:
            import apt_release_boot
            actual = apt_release_boot._load_waiter(uc, m, waiter, staged)  # internal fixed finalizer
            m.status[wid] = 'Running'
            m.current_id = wid
            kernel.thread_state = waiter
            history.update({'kind': 'mutex_release_transaction', 'context_loaded': True,
                            'waiter_actual_architecture': actual, 'guest_resumed': False})
            _model_checkpoint('scheduler')
    except Exception as error:  # noqa: BLE001 - restore all graph fields even on injected failures
        restored = False
        try:
            for container, original in zip(containers, saved):
                container.clear()
                container.update(original)
            m.wait_transitions[:] = old_history
            for target, contents in zip(old_sets, set_contents):
                target.clear()
                target.update(contents)
            b.holding_owner, b.recursion, b.priority, b.waiters, b.guest_refs = old_mutex
            m.current_id, kernel.thread_state = old_current, old_kernel_thread
            binding_restored = ready_context_binding.rollback(binding_checkpoint)
            restored = (all(container == original for container, original in zip(containers, saved, strict=True))
                        and m.wait_transitions == old_history
                        and all(target == contents for target, contents in zip(old_sets, set_contents))
                        and b.holding_owner is old_mutex[0] and b.recursion == old_mutex[1]
                        and b.priority == old_mutex[2] and b.waiters is old_mutex[3] and b.guest_refs == old_mutex[4]
                        and all(a is z for a, z in zip(
                            (owner.held_mutexes, owner.pending_mutexes, waiter.held_mutexes, waiter.pending_mutexes),
                            old_sets))
                        and all(a is z for a, z in zip(
                            (m.waits, m.backing_waiters, m.contexts, m.status, m.priorities, m.nominal_priorities),
                            containers)))
            restored = restored and binding_restored
        except Exception:  # noqa: BLE001
            restored = False
        if recovery is not None:
            import apt_release_boot
            cpu_restored = apt_release_boot._restore_owner(uc, m, owner, recovery)
            restored = restored and cpu_restored and m.current_id == old_current and kernel.thread_state is old_kernel_thread
            return no('release_transaction_rolled_back' if restored else 'release_transaction_rollback_failed',
                      restoration_confirmed=restored, terminal=True, error=str(error))
        return no('release_model_rolled_back' if restored else 'release_model_rollback_failed',
                  restoration_confirmed=restored, terminal=not restored, error=str(error))
    return {'ok': True, 'selected_candidate': waiter, 'history': history, 'context_loaded': recovery is not None,
            'guest_resumed': False, 'result_consumed': False, 'model_only': recovery is None}
