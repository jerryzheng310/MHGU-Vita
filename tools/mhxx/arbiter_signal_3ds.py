"""Read-only plan for the AddressArbiter ``Signal`` with an EMPTY wait set.

Source subset (local Azahar at the fixed commit): ``svc_handler.cpp:1131-1146``
``SVC::ArbitrateAddress`` takes the handle in R0, the address in R1, the type in
R2, the signed value in R3 and the s64 timeout in R4:R5, looks the typed
``AddressArbiter`` up in the CURRENT process handle table and dispatches to
``AddressArbiter::ArbitrateAddress``; ``address_arbiter.cpp:118-143`` for
``ArbitrationType::Signal`` (type 0, timeout ignored) calls
``ResumeAllThreads(address)`` when ``value < 0``, which only walks THIS arbiter's
own ``waiting_threads`` (stable_partition on ``wait_address``), wakes exactly
those and returns ``num_threads``; an empty set therefore wakes 0 threads and the
call returns ``ResultSuccess``. ``address_arbiter.cpp:135`` is the one scheduler
dependency of this branch: when ``num_threads == 0`` and
``thread->current_priority >= 49`` the emulator adds 1614 ticks, so this subset
REFUSES a current priority >= 49 instead of leaving that dependency unmodeled.
``address_arbiter.cpp:146-178``: EVERY wait variant (``WaitIfLessThan`` and
``DecrementAndWaitIfLessThan``, with or without timeout) reads the guest word and
the two decrement variants also write it; the two timeout variants additionally
schedule a wakeup and return ``ResultTimeout`` unconditionally. None of them is
implemented here: this subset is type 0 / value -1 only, with NO guest-word read
and NO timeout behavior.
``svc_handler.cpp:1146`` then calls ``PrepareReschedule()``; ``thread.cpp:201-230``
``PopNextReadyThread`` only preempts a Running current thread for a STRICTLY
better (numerically lower) priority, so this subset requires every Ready peer to
be strictly numerically greater and never turns the Ready main into Running.

This module only validates the real live object graph and returns a plan; the
transaction (CPU return, boundaries, record, observer) lives in
``arbiter_signal_boot``. No guest memory word is read or written (the target
address is a KEY only), no thread is woken, no timer is created, no context is
switched and no guest instruction is executed here.
"""
from copy import deepcopy

from unicorn.unicorn import UcContext

import kernel_3ds
import notification_3ds
from kernel_3ds import ArbiterWaitRegistry, ThreadState
from thread_wait_3ds import WaitState

THREAD_PRIO_LOWEST = 63  # azahar thread.h:30-36
KIND = 'address_arbiter_signal_all_empty'
SOURCE = ('svc_handler.cpp:1131-1146 ArbitrateAddress + PrepareReschedule; '
          'address_arbiter.cpp:118-143 Signal/value<0/ResumeAllThreads/empty set; '
          'address_arbiter.cpp:135 num_threads==0 && current_priority>=49 AddTicks(1614); '
          'address_arbiter.cpp:146-178 every wait variant reads the guest word (the decrement '
          'variants also write it) and the timeout variants additionally return Timeout; '
          'thread.cpp:201-230 pop_first_better strictly-better preemption')
SOURCE_ORDER = (
    'type 0 Signal reads the typed arbiter of THIS process handle table (no handle creation)',
    'value < 0 selects ResumeAllThreads(address), which only partitions this arbiter\'s waiting_threads',
    'the born-empty wait set yields num_threads == 0 and ResultSuccess: no resume, no callback, no erase',
    'the current priority is < 49, so the :135 AddTicks(1614) compensation is NOT executed (it is refused at >= 49)',
    'PrepareReschedule keeps the still-Running current thread: every Ready peer is strictly numerically greater',
    'the guest word at the address is never read or written by Signal; the address is only a partition key')


def _no(reason, **extra):
    return {'ok': False, 'reason': reason, 'kind': KIND, 'result_ready': False, **extra}


def _signed(value):
    return value - 0x100000000 if value & 0x80000000 else value


def prepare(kernel, handle, trap):
    """Validate the exact type-0/value<0/empty-wait-set subset against live objects."""
    try:
        if kernel is None or type(handle) is not int or not isinstance(trap, dict):
            return _no('unsupported_input')
        pc, raw_hex = trap.get('pc'), trap.get('raw_hex')
        mode, size, architecture = trap.get('mode'), trap.get('size'), trap.get('architecture')
        if (mode != 'arm' or type(size) is not int or size != 4 or raw_hex != '220000ef'
                or type(pc) is not int or not 0 <= pc <= 0xfffffffb or pc % 4
                or not isinstance(architecture, dict)):
            return _no('invalid_arbitrate_trap')
        gpr = architecture.get('gpr')
        if (not isinstance(gpr, dict) or gpr.get('pc') != pc or gpr.get('r0') != handle
                or type(gpr.get('cpsr')) is not int or gpr['cpsr'] & 0x20):
            return _no('invalid_live_trap')
        # svc_handler.cpp:1131-1146: R2 is the arbitration TYPE and R3 the s32
        # value. Only type 0 with a negative value is this subset; every other
        # type/count is refused (the timeout types return ResultTimeout and are
        # the only ones that read/write the guest word).
        if type(gpr.get('r2')) is not int or gpr['r2'] != 0:
            return _no('unsupported_arbitration_type')
        if type(gpr.get('r3')) is not int or _signed(gpr['r3']) != -1:
            return _no('unsupported_signal_value')
        address = gpr.get('r1')
        if (type(address) is not int or address < 0 or address > 0xfffffffc
                or address % 4):
            return _no('unsupported_target_address')
        timeout_low, timeout_high = gpr.get('r4'), gpr.get('r5')
        if type(timeout_low) is not int or type(timeout_high) is not int:
            return _no('invalid_live_trap')
        manager, current, handles = kernel.thread_manager, kernel.thread_state, kernel.handles
        if (manager is None or handles is None or kernel.process_identity is None
                or not isinstance(current, ThreadState) or not manager.owns(current)
                or manager.current_id != current.thread_id
                or manager.status.get(current.thread_id) != 'Running'):
            return _no('invalid_current_thread')
        if architecture.get('tpidruro') != current.slot_base:
            return _no('invalid_live_tls')
        ref = handles.lookup(handle)
        if (not isinstance(ref, kernel_3ds.AddressArbiter) or ref.closed or ref.handle != handle
                or ref.type != 'AddressArbiter'):
            return _no('invalid_arbiter_identity')
        # The live registry must be the EXACT instance born with this object, as
        # sealed on the real allocation path -- not merely "an object with the
        # same fields". `wait_registry` and `birth_seal` are read-only properties,
        # and the seal (private, single-use) freezes the registry instance, the
        # creating kernel/handle-table/process and the ORIGINAL provenance object.
        # Nothing here is proved for the first time: a legacy object born without
        # an owner stays unauthorized, and a swapped registry cannot adopt a seal.
        registry = ref.wait_registry
        seal = ref.birth_seal
        if not isinstance(registry, ArbiterWaitRegistry) or seal is None:
            return _no('missing_registry_provenance')
        if (registry.seal is not seal or seal.arbiter() is not ref
                or seal.registry() is not registry):
            return _no('registry_not_born_with_object')
        provenance = registry.provenance
        if seal.provenance is None or provenance is None:
            return _no('missing_registry_provenance')
        if provenance is not seal.provenance:
            return _no('altered_registry_provenance')
        if (not isinstance(provenance, dict) or not seal.authorized
                or seal.kernel() is not kernel or seal.handles() is not handles
                or seal.process is None or seal.process is not kernel.process_identity):
            return _no('foreign_registry_provenance')
        if (seal.create_pc != ref.create_pc
                or seal.create_insn_count != ref.create_insn_count):
            return _no('registry_not_born_with_object')
        if not registry.is_empty() or registry.mutations != 0:
            return _no('unsupported_wait_registry')
        if (type(ref.create_pc) is not int or type(ref.create_insn_count) is not int
                or ref.create_pc < 0 or ref.create_insn_count < 0):
            return _no('invalid_arbiter_identity')
        # No wait anywhere may be associated with this arbiter: the signal subset
        # is only valid for a set that has been empty since creation.
        if ref in manager.backing_waiters:
            return _no('arbiter_has_waiters')
        for tid, wait in manager.waits.items():
            if not isinstance(wait, WaitState):
                return _no('inconsistent_waits')
            if getattr(wait, 'backing', None) is ref:
                return _no('arbiter_has_waiters')
        ids = set(manager.threads)
        if (not ids or ids != set(manager.status) or ids != set(manager.priorities)
                or ids != set(manager.nominal_priorities) or manager.current_id not in ids):
            return _no('inconsistent_scheduler_tables')
        current_id = current.thread_id
        priority = manager.priorities.get(current_id)
        nominal = manager.nominal_priorities.get(current_id)
        if (type(priority) is not int or not 0 <= priority <= THREAD_PRIO_LOWEST
                or type(nominal) is not int or not 0 <= nominal <= THREAD_PRIO_LOWEST
                or priority != nominal):
            return _no('unsupported_priority_state')
        # address_arbiter.cpp:135: the tick compensation fires at >= 49; this
        # subset refuses that state instead of silently skipping the dependency.
        if priority >= 49:
            return _no('unsupported_priority_tick_compensation')
        ready, blocked = [], []
        service = kernel.srv_service()
        registry_service = service.notification_registry if service is not None else None
        process_record = (registry_service.records.get(kernel.process_identity.pid)
                          if registry_service is not None else None)
        for tid, thread in manager.threads.items():
            if (type(tid) is not int or not isinstance(thread, ThreadState)
                    or thread.thread_id != tid or not manager.owns(thread)
                    or type(manager.priorities[tid]) is not int
                    or not 0 <= manager.priorities[tid] <= THREAD_PRIO_LOWEST
                    or type(manager.nominal_priorities[tid]) is not int
                    or not 0 <= manager.nominal_priorities[tid] <= THREAD_PRIO_LOWEST):
                return _no('invalid_thread_or_priority')
            if thread is current:
                continue
            if thread.held_mutexes or thread.pending_mutexes:
                return _no('unsupported_competing_thread')
            wait = manager.waits.get(tid)
            if manager.status[tid] == 'Ready':
                if wait is not None:
                    return _no('inconsistent_waits')
                ready.append(thread)
            elif manager.status[tid] == 'WaitSynchAny':
                if (not isinstance(wait, WaitState) or wait.thread is not thread
                        or not isinstance(wait.context, UcContext)
                        or manager.contexts.get(tid) is not wait.context
                        or process_record is None or not process_record.notification_enabled
                        or wait.backing is not process_record.semaphore
                        or not isinstance(wait.backing, notification_3ds.NotificationSemaphore)
                        or not wait.backing.service_owned or wait.backing.count != 0
                        or manager.backing_waiters.get(wait.backing, {}).get(tid) is not wait):
                    return _no('unsupported_competing_thread')
                blocked.append(thread)
            else:
                return _no('unsupported_competing_thread')
        # The Ready competition must be provably non-preemptive: every Ready peer
        # is strictly numerically greater than the Running current thread.
        if any(manager.priorities[thread.thread_id] <= priority for thread in ready):
            return _no('unsupported_ready_competition')
        if len(ready) > 1:
            return _no('unsupported_ready_competition')
        if set(manager.waits) != {thread.thread_id for thread in blocked}:
            return _no('inconsistent_waits')
        for backing_key, waits in manager.backing_waiters.items():
            if (not isinstance(waits, dict) or not waits
                    or any(manager.waits.get(tid) is not wait or wait.backing is not backing_key
                           for tid, wait in waits.items())):
                return _no('inconsistent_backing_waiters')
        return {'ok': True, 'kind': KIND, 'result_ready': False, 'manager': manager,
                'current': current, 'arbiter': ref, 'registry': registry, 'handle': handle,
                'trap_pc': pc, 'trap_raw_hex': raw_hex, 'trap_mode': mode, 'trap_size': size,
                'trap_architecture': deepcopy(architecture),
                'current_thread_id': current_id, 'current_priority': priority,
                'current_nominal': nominal,
                'ready_peer': ready[0] if ready else None,
                'ready_peer_priority': (manager.priorities[ready[0].thread_id]
                                        if ready else None),
                'blocked_peer_ids': tuple(sorted(thread.thread_id for thread in blocked)),
                'target_address': address, 'arbitration_type': 0, 'signed_value': -1,
                'timeout_low': timeout_low, 'timeout_high': timeout_high,
                'timeout_ignored': True,
                'next_pc': pc + 4, 'woken_threads': 0, 'ticks_added': 0,
                'context_switch': False,
                'arbiter_record': ref.as_registry_record(),
                'provenance': {'created_by_this_kernel': True,
                               'created_by_this_handle_table': True,
                               'created_by_this_process': True,
                               'birth_seal_verified': True,
                               'registry_is_birth_instance': True,
                               'provenance_is_birth_object': True,
                               'create_pc': ref.create_pc,
                               'create_insn_count': ref.create_insn_count},
                'source': SOURCE, 'source_order': SOURCE_ORDER}
    except Exception:  # noqa: BLE001 - any malformed model/backend must fail closed
        return _no('malformed_state')
