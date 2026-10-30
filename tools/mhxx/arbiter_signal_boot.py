"""AddressArbiter Signal(type 0, value -1) with an empty wait set: the transaction.

``apply_transition`` runs OUTSIDE ``emu_start``. It re-validates the plan and the
live trap, freezes independent pre/post boundaries, performs only the
source-supported delta (no model mutation at all: the born-empty registry stays
empty, ``ResumeAllThreads`` wakes 0 threads, the current priority is < 49 so the
``:135`` AddTicks compensation is not executed, ``PrepareReschedule`` keeps the
still-Running current thread), stages the host-compatibility return (R0 = 0
ResultSuccess, PC = trap + 4) with a fresh full architecture read-back, publishes
a bounded evidence record and registers the prospective native observer.

Nothing writes guest memory -- in particular the target address's word is never
read, written, known or trusted; the address is a partition key only. No wake, no
timer, no thread/handle creation and no context switch happen here.

Rollback never infers the CPU state from a stage flag: it takes a fresh full
architecture snapshot on every failure, restores the source-owned UcContext plus
CPACR/TPIDRURO/TPIDRURW/SPSR when the CPU really changed, restores the record
list by identity and re-freezes an independent recovery boundary that must equal
the pre boundary (the conservative exclusive-monitor guard delta is the only
permitted difference).
"""
import hashlib
from copy import deepcopy
from weakref import WeakKeyDictionary

from unicorn import arm_const as arm
from unicorn.unicorn import UcContext

import arbiter_signal_3ds as model
import exclusive_boot
import kernel_3ds
import notification_boot
import thread_boot
import threading_3ds

KIND = model.KIND
HISTORY_CAPACITY = 8
_CONSERVED_KEYS = ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                   'resource_backing_sha256', 'physical_pool_sha256', 'mutex_registry_sha256',
                   'tid_allocator')
# The wrapper this subset follows is libctru's svcArbitrateAddress
# (svc.s:243-247): `push {r4,r5}; ldr r4,[sp,#8]; ldr r5,[sp,#12]; svc #0x22;
# pop {r4,r5}; bx lr`. The POP/BX words are checked against the ACTUAL hook
# readback, never assumed from the host.
POP_R4_R5_RAW = '3000bde8'
BX_LR_RAW = '1eff2fe1'


def _checkpoint(stage):
    """Fault-injection boundary; never touches model or CPU."""


def architecture_snapshot(uc):
    """Full ARM11/VFPv2 projection plus SPSR, every read taken live from this UC."""
    record = thread_boot.snapshot(uc)
    record['spsr'] = uc.reg_read(arm.UC_ARM_REG_SPSR)
    return record


def _sha(data):
    return hashlib.sha256(bytes(data)).hexdigest()


def _handles_record(kernel):
    handles = kernel.handles
    return {'capacity': handles.capacity, 'created': handles.created, 'closed': handles.closed,
            'open': handles.open_count, 'next_handle': handles._next_handle,
            'objects': [{'handle': key, 'type': type(ref).__name__, 'identity': id(ref),
                         'closed': ref.closed} for key, ref in sorted(handles.objects.items())]}


def boundary_snapshot(runner, uc, plan, phase):
    """Freeze bounded, cycle-free live state at a real transaction boundary.

    The target address appears ONLY as a key: its guest word is not read here (or
    anywhere in this transaction), so no value can be trusted or recorded.
    """
    kernel, manager = runner.kernel, plan['manager']
    arbiter, registry = plan['arbiter'], plan['registry']
    shared = notification_boot.conserved_state(runner, uc)
    if shared.get('tls_readable_bytes') != kernel.thread_state.slot_size:
        raise RuntimeError('current TLS snapshot incomplete')
    threads = {}
    for tid, thread in manager.threads.items():
        context = manager.contexts.get(tid)
        wait = manager.waits.get(tid)
        threads[str(tid)] = {
            'thread_identity': id(thread), 'status': manager.status[tid],
            'priority': manager.priorities[tid],
            'nominal_priority': manager.nominal_priorities[tid],
            'slot_base': thread.slot_base,
            'tls_opaque_sha256': _sha(uc.mem_read(thread.slot_base, thread.slot_size)),
            'guest_known_mask_hex': bytes(thread.initialized).hex(),
            'kernel_known_mask_hex': bytes(thread.kernel_written).hex(),
            'held_identities': tuple(sorted(id(item) for item in thread.held_mutexes)),
            'pending_identities': tuple(sorted(id(item) for item in thread.pending_mutexes)),
            'context_identity': id(context) if context is not None else None,
            'context_sha256': _sha(context) if context is not None else None,
            'wait_record': deepcopy(wait.as_record()) if wait is not None else None,
            'backing_relation_is_original': (
                wait is not None and bool(threading_3ds.wait_backings(wait))
                and all(manager.backing_waiters.get(backing, {}).get(tid) is wait
                        for backing in threading_3ds.wait_backings(wait)))}
    window_lo = max(0, plan['trap_pc'] - 0x40)
    window_hi = min(0x100000000 - 4, plan['trap_pc'] + 0x40)
    snapshot = {
        'phase': phase,
        'source': 'live outside emu_start; opaque TLS hashes do not imply known bytes',
        'stable': {
            'conserved': {key: shared.get(key) for key in _CONSERVED_KEYS},
            'handles': _handles_record(kernel),
            'threads': threads,
            'wait_ids': tuple(sorted(manager.waits)),
            'backing_waiter_identities': tuple(sorted(
                (id(backing_key), tuple(sorted(tids)))
                for backing_key, tids in manager.backing_waiters.items())),
            'arbiter': {'identity': id(arbiter), 'handle': arbiter.handle,
                        'type': arbiter.type, 'closed': arbiter.closed,
                        'create_pc': arbiter.create_pc,
                        'create_insn_count': arbiter.create_insn_count,
                        'legacy_registered_ranges': arbiter.registered_ranges,
                        'registry_identity': id(registry),
                        'registry_entries': tuple(registry.entries),
                        'registry_mutations': registry.mutations,
                        'registry_is_object_field': arbiter.wait_registry is registry,
                        'in_backing_waiters': arbiter in manager.backing_waiters},
            'target': {'address': plan['target_address'],
                       'alignment_ok': plan['target_address'] % 4 == 0,
                       'word_read_by_host': False, 'word_written_by_host': False,
                       'note': ('the address is a partition key only; no mem_read/mem_write '
                                'of this address exists in this transaction and its value '
                                'is host-unknown, not trusted')},
            'guest_memory': {'thread_tls_sha256': {str(tid): _sha(uc.mem_read(thread.slot_base,
                                                                             thread.slot_size))
                                                   for tid, thread in manager.threads.items()},
                             'trap_window_sha256': _sha(uc.mem_read(window_lo, window_hi - window_lo)),
                             'trap_bytes_hex': bytes(uc.mem_read(plan['trap_pc'], 4)).hex()},
            'exclusive_guard': {'generation': manager.exclusive_generation,
                                'thread_id': manager.exclusive.get('thread_id'),
                                'trusted': manager.exclusive.get('trusted'),
                                'backend_monitor_clear_verified':
                                    manager.exclusive.get('backend_monitor_clear_verified'),
                                'reason': manager.exclusive.get('reason'),
                                'pending': manager.exclusive_pending is not None},
            'events': len(runner.events), 'handled_svcs': len(runner.handled_svcs),
            'records': len(runner.arbiter_signal_records)},
        'scheduler': {'current_id': manager.current_id,
                      'kernel_thread_id': kernel.thread_state.thread_id,
                      'kernel_thread_identity': id(kernel.thread_state),
                      'status': dict(manager.status), 'priorities': dict(manager.priorities),
                      'nominal_priorities': dict(manager.nominal_priorities),
                      'thread_identities': {tid: id(thread) for tid, thread in manager.threads.items()},
                      'context_identities': {tid: id(context) for tid, context in manager.contexts.items()},
                      'wait_ids': sorted(manager.waits)},
        'cpu_architecture': architecture_snapshot(uc)}
    return deepcopy(snapshot)


def _cpu_expected(pre_cpu, plan):
    expected = deepcopy(pre_cpu)
    expected['gpr']['r0'] = 0
    expected['gpr']['pc'] = plan['next_pc']
    return expected


def boundary_checks(pre, post, plan):
    """Independent pre/post comparison with only the expected CPU delta allowed."""
    a, z = pre['scheduler'], post['scheduler']
    current_id = plan['current_thread_id']
    # The handled-service count and the record list ARE the only expected
    # increases, so they are checked exactly (once each) instead of "equal".
    increased = ('handled_svcs', 'records')
    components = {key: pre['stable'][key] == post['stable'][key]
                  for key in pre['stable'] if key not in increased}
    return {
        'stable_components': components,
        'stable_fields_equal': all(components.values()),
        'preconditions': (
            a['current_id'] == current_id and a['kernel_thread_id'] == current_id
            and a['kernel_thread_identity'] == id(plan['current'])
            and a['status'][current_id] == 'Running'
            and a['priorities'][current_id] == plan['current_priority'] < 49
            and a['nominal_priorities'][current_id] == plan['current_nominal']
            and (plan['ready_peer'] is None
                 or (a['status'][plan['ready_peer'].thread_id] == 'Ready'
                     and a['priorities'][plan['ready_peer'].thread_id]
                     == plan['ready_peer_priority'] > plan['current_priority']))
            and pre['stable']['arbiter']['registry_entries'] == ()
            and pre['stable']['arbiter']['registry_mutations'] == 0),
        'no_context_switch': (a['current_id'] == z['current_id'] == current_id
                              and a['kernel_thread_identity'] == z['kernel_thread_identity']
                              == id(plan['current'])
                              and a['status'] == z['status'] and a['priorities'] == z['priorities']),
        'ready_peers_not_running': all(status != 'Running'
                                       for tid, status in z['status'].items()
                                       if tid != current_id),
        'arbiter_unchanged': post['stable']['arbiter'] == pre['stable']['arbiter'],
        'no_new_wait': (a['wait_ids'] == z['wait_ids']
                        and pre['stable']['backing_waiter_identities']
                        == post['stable']['backing_waiter_identities']),
        'pre_cpu_matches_live_trap': pre['cpu_architecture'] == plan['trap_architecture'],
        'cpu_return_exact': post['cpu_architecture'] == _cpu_expected(pre['cpu_architecture'], plan),
        'host_svc_count_once': post['stable']['handled_svcs'] == pre['stable']['handled_svcs'] + 1,
        'record_appended_once': post['stable']['records'] == pre['stable']['records'] + 1,
    }


def _build_record(plan, pre, post, checks, actual_cpu):
    current_id = plan['current_thread_id']
    history = {
        'kind': KIND, 'current_thread_id': current_id,
        'current_priority': plan['current_priority'],
        'current_nominal': plan['current_nominal'],
        'ready_peer_thread_id': (plan['ready_peer'].thread_id
                                 if plan['ready_peer'] is not None else None),
        'ready_peer_priority': plan['ready_peer_priority'],
        'blocked_peer_ids': list(plan['blocked_peer_ids']),
        'arbitration_type': plan['arbitration_type'],
        'signed_value': plan['signed_value'],
        'target_address': plan['target_address'],
        'timeout_low': plan['timeout_low'], 'timeout_high': plan['timeout_high'],
        'timeout_ignored': plan['timeout_ignored'],
        'woken_threads': plan['woken_threads'], 'ticks_added': plan['ticks_added'],
        'priority_tick_compensation_threshold': 49,
        'context_switch': plan['context_switch'], 'selected_thread_id': current_id,
        'threads_created': 0, 'handles_allocated': 0,
        'guest_memory_written': False, 'guest_word_read': False,
        'target_word_known': False, 'target_word_trusted': False,
        'arbiter_object': deepcopy(plan['arbiter_record']),
        'registry_provenance': deepcopy(plan['provenance']),
        'source': plan['source'], 'source_order': list(plan['source_order']),
        'pc_policy': ('host compatibility: ARM trap PC + 4; the guest\'s own POP/BX '
                      'and caller instruction determine the real mode/PC, no hardware '
                      'behavior claimed'),
        'current_live_trap': deepcopy(plan['trap_architecture']),
        'expected_cpu_after_return': deepcopy(actual_cpu),
        'boundary_pre': deepcopy(pre), 'boundary_post': deepcopy(post),
        'boundary_checks': deepcopy(checks)}
    return {'kind': KIND, 'handle': plan['handle'], 'current_thread_id': current_id,
            'trap': {'pc': plan['trap_pc'], 'raw_hex': plan['trap_raw_hex'],
                     'mode': plan['trap_mode'], 'size': plan['trap_size'],
                     'thread_id': current_id, 'r0_handle': plan['handle'],
                     'r1_target_address': plan['target_address'],
                     'r2_arbitration_type': plan['arbitration_type'],
                     'r3_signed_value': plan['signed_value'],
                     'r4_timeout_low': plan['timeout_low'],
                     'r5_timeout_high': plan['timeout_high'],
                     'timeout_ignored': True,
                     'tpidruro': plan['trap_architecture']['tpidruro']},
            'prepared_return': {'r0': 0, 'pc': plan['next_pc'], 'native_svc': False,
                                'result': 'ResultSuccess (source: zero woken threads on the empty set)',
                                'policy': 'host compatibility return; the guest executes the next instruction'},
            'history': history, 'result_staged': True, 'guest_resumed_at_commit': False,
            'context_switched': False, 'exclusive_monitor_clear_verified': False,
            'status_at_commit': dict(plan['manager'].status),
            'selected_thread_id': current_id,
            'svc_counts': {'ArbitrateAddress': 1},
            'observers': [{'thread_id': current_id,
                           'expected_initial_pc': plan['next_pc'], 'instructions': [],
                           'binding': ('strong live current ThreadState + ThreadManager + this UC '
                                       '+ live TPIDRURO; object refs stay private, never JSON'),
                           'same_thread_verified': False, 'live_tpidruro_matches': False,
                           'pop_executed_by_bx_hook': False,
                           'bx_executed_by_caller_hook': False,
                           'native_guest_executed_by_thread': False,
                           'native_execution_witness': 'not_witnessed'}]}


def _snapshot_records(runner):
    """Freeze the ORIGINAL list objects AND their exact contents before commit.

    Only two containers are written by this transaction: the evidence record
    list and the handled-service log. Both are captured by identity, so a
    rollback rebinds the original objects and restores their exact prior
    contents in place -- no name/PC matching, no guessed number of pops.
    """
    return {'records': (runner.arbiter_signal_records, list(runner.arbiter_signal_records)),
            'handled_svcs': (runner.handled_svcs, list(runner.handled_svcs))}


def _restore_container(runner, attribute, undo):
    container, contents = undo
    if getattr(runner, attribute) is not container:
        setattr(runner, attribute, container)
    container[:] = contents
    live = getattr(runner, attribute)
    return live is container and live == contents and len(live) == len(contents)


def _restore_records(runner, undo):
    return {'records': _restore_container(runner, 'arbiter_signal_records', undo['records']),
            'handled_svcs': _restore_container(runner, 'handled_svcs', undo['handled_svcs'])}


def _records_intact(runner, undo):
    return (runner.arbiter_signal_records is undo['records'][0]
            and runner.handled_svcs is undo['handled_svcs'][0])


def _boundary_equal(post, final):
    return all(post[key] == final[key] for key in ('stable', 'scheduler', 'cpu_architecture'))


def _recovery_confirmed(pre, recovery, guard_delta):
    if recovery is None:
        return False
    components = {}
    for key in pre['stable']:
        if key == 'exclusive_guard' and guard_delta:
            components[key] = True
        else:
            components[key] = pre['stable'][key] == recovery['stable'][key]
    return (all(components.values())
            and pre['scheduler'] == recovery['scheduler']
            and pre['cpu_architecture'] == recovery['cpu_architecture'])


_BINDINGS = WeakKeyDictionary()  # runner -> bounded private strong-identity bindings


def _register_observer(runner, record, plan, uc):
    """Bind the prospective native observer to the EXACT live objects.

    The kernel, the thread manager, the current ``ThreadState`` object, this UC
    and the thread's slot metadata (base/index/size) are frozen here, at commit
    time. Later hooks are checked against these frozen values, so a replaced
    kernel/manager, a different current thread, or the same object with a changed
    TLS slot (even with TPIDRURO changed in sync) are all detectable identity
    failures instead of a comparison of live values with live values.
    """
    bindings = _BINDINGS.setdefault(runner, [])
    if len(bindings) >= HISTORY_CAPACITY:
        raise RuntimeError('arbiter signal observer registry capacity exceeded')
    current = plan['current']
    observer = record['observers'][0]
    binding = {'record': record, 'kernel': runner.kernel, 'manager': plan['manager'],
               'current': current, 'uc': uc,
               'slot_base': current.slot_base, 'slot_index': current.slot_index,
               'slot_size': current.slot_size, 'slot_end': current.slot_end(),
               'expected_pc': plan['next_pc'], 'stage': 0, 'closed': False,
               'last_hook_count': -1,
               'expected_caller_pc': None, 'expected_caller_mode': None}
    bindings.append(binding)
    observer['bound_identity'] = {
        'slot_base': binding['slot_base'], 'slot_index': binding['slot_index'],
        'slot_size': binding['slot_size'], 'slot_end': binding['slot_end'],
        'kernel_bound': True, 'manager_bound': True, 'thread_object_bound': True,
        'uc_bound': True, 'expected_initial_pc': binding['expected_pc']}


def binding_count(runner):
    """Open strong observer bindings for this runner (diagnostics/tests only)."""
    try:
        return sum(1 for binding in _BINDINGS.get(runner, ()) if not binding['closed'])
    except TypeError:
        return 0


class _ObserverIdentityError(Exception):
    def __init__(self, reason, detail):
        super().__init__(reason)
        self.reason = reason
        self.detail = detail


def observe(runner, uc, pc, size):
    """Strong-identity native observation of the POP -> BX -> caller chain.

    The code hook fires BEFORE the instruction at ``pc`` executes. The first
    hook (the wrapper's ``pop {r4,r5}`` at trap + 4) is execution evidence only
    when a SECOND real hook at its own next PC (the ``bx lr``) supplies a fresh
    readback, and the ``bx lr`` is execution evidence only when a THIRD real hook
    at the LR it produced (the caller) is observed, in the mode that LR bit
    implies. A missing later hook stays ``not_witnessed``/incomplete -- a hook is
    never execution of its own instruction, equal register values are never a
    substitute, and a lost kernel/manager is a real terminal stop rather than a
    silent return.
    """
    if runner is None:
        return
    bindings = _BINDINGS.get(runner)
    if not bindings:
        return
    for binding in bindings:
        if binding['closed']:
            continue
        record = binding['record']
        if all(item is not record for item in runner.arbiter_signal_records):
            binding['closed'] = True
            continue
        observer = record['observers'][0]
        kernel = runner.kernel
        manager = kernel.thread_manager if kernel is not None else None
        if kernel is None or manager is None:
            # Never a silent return: the frozen binding cannot be checked, so the
            # record stays incomplete and the run really stops.
            binding['closed'] = True
            observer['identity_failure'] = 'observer_context_lost'
            observer['native_execution_witness'] = 'observer_context_lost'
            runner.stop('arbiter_signal_observer_context_lost',
                        {'terminal': True, 'transaction_committed': True,
                         'kernel_present': kernel is not None,
                         'manager_present': manager is not None,
                         'native_hooks_observed': len(observer['instructions']),
                         'guest_continued': False})
            return
        current = binding['current']
        instructions = observer['instructions']
        try:
            # -- frozen identity of the whole observing context -----------------
            if binding['kernel'] is not kernel:
                raise _ObserverIdentityError(
                    'kernel_replaced', {'kernel_bound': True})
            if binding['uc'] is not uc:
                raise _ObserverIdentityError('uc_replaced', {'uc_bound': True})
            if binding['manager'] is not manager:
                raise _ObserverIdentityError(
                    'manager_replaced', {'manager_bound': True})
            if runner.count <= binding['last_hook_count']:
                raise _ObserverIdentityError(
                    'hook_counter_not_increasing',
                    {'hook_count': runner.count,
                     'previous_hook_count': binding['last_hook_count']})
            live = kernel.thread_state
            if (live is not current or not manager.owns(current)
                    or manager.current_id != current.thread_id):
                raise _ObserverIdentityError(
                    'thread_not_current_or_replaced',
                    {'registered_thread_id': current.thread_id,
                     'live_thread_id': getattr(live, 'thread_id', None),
                     'live_thread_is_registered_thread': live is current,
                     'manager_owns_registered_thread': manager.owns(current),
                     'manager_current_id': manager.current_id})
            if (current.slot_base != binding['slot_base']
                    or current.slot_index != binding['slot_index']
                    or current.slot_size != binding['slot_size']
                    or current.slot_end() != binding['slot_end']):
                raise _ObserverIdentityError(
                    'slot_metadata_changed',
                    {'frozen_slot_base': binding['slot_base'],
                     'live_slot_base': current.slot_base,
                     'frozen_slot_index': binding['slot_index'],
                     'live_slot_index': current.slot_index,
                     'frozen_slot_size': binding['slot_size'],
                     'live_slot_size': current.slot_size})
            live_tpidruro = uc.cpr_read(15, 0, 13, 0, 3, 0, False)
            if live_tpidruro != binding['slot_base']:
                raise _ObserverIdentityError(
                    'live_tpidruro_mismatch',
                    {'live_tpidruro': live_tpidruro,
                     'frozen_slot_base': binding['slot_base']})
            mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
            if type(size) is not int or size not in (2, 4):
                raise _ObserverIdentityError(
                    'hook_mode_or_size_mismatch',
                    {'hook_pc': pc, 'hook_mode': mode, 'hook_size': size})
            raw = bytes(uc.mem_read(pc, size))
            if len(raw) != size:
                raise _ObserverIdentityError(
                    'hook_raw_size_mismatch', {'hook_pc': pc, 'read_bytes': len(raw)})
            raw_hex = raw.hex()
            stage = binding['stage']
            if stage == 0:
                if pc != binding['expected_pc']:
                    raise _ObserverIdentityError(
                        'next_hook_pc_mismatch',
                        {'hook_pc': pc, 'expected_pc': binding['expected_pc']})
                if raw_hex != POP_R4_R5_RAW:
                    raise _ObserverIdentityError(
                        'pop_hook_raw_mismatch',
                        {'raw_hex': raw_hex, 'expected_raw_hex': POP_R4_R5_RAW})
                instructions.append({'index': 1, 'role': 'wrapper_pop_r4_r5',
                                     'pc': pc, 'raw_hex': raw_hex, 'thread_id': current.thread_id,
                                     'mode': mode, 'size': size, 'hook_count': runner.count,
                                     'before': thread_boot.snapshot(uc),
                                     'thread_verified': True, 'tpidruro': live_tpidruro})
                observer['instruction_1_thread_verified'] = True
                binding['last_hook_count'] = runner.count
                binding['stage'] = 1
            elif stage == 1:
                first = instructions[0]
                if raw_hex != BX_LR_RAW:
                    raise _ObserverIdentityError(
                        'bx_hook_raw_mismatch',
                        {'raw_hex': raw_hex, 'expected_raw_hex': BX_LR_RAW})
                if pc != first['pc'] + first['size']:
                    raise _ObserverIdentityError(
                        'bx_hook_not_the_pop_next_instruction',
                        {'hook_pc': pc, 'pop_pc': first['pc'], 'pop_size': first['size']})
                before = thread_boot.snapshot(uc)
                caller_pc = before['gpr']['lr'] & ~1
                caller_mode = 'thumb' if before['gpr']['lr'] & 1 else 'arm'
                first.update({'next_readback': before, 'next_pc': pc, 'next_mode': mode,
                              'next_size': size, 'next_hook_thread_verified': True})
                instructions.append({'index': 2, 'role': 'wrapper_bx_lr',
                                     'pc': pc, 'raw_hex': raw_hex, 'thread_id': current.thread_id,
                                     'mode': mode, 'size': size, 'hook_count': runner.count,
                                     'before': before, 'thread_verified': True,
                                     'tpidruro': live_tpidruro,
                                     'expected_caller_pc': caller_pc,
                                     'expected_caller_mode': caller_mode})
                observer['instruction_2_thread_verified'] = True
                observer['pop_executed_by_bx_hook'] = True
                binding['last_hook_count'] = runner.count
                binding['stage'] = 2
                binding['expected_caller_pc'] = caller_pc
                binding['expected_caller_mode'] = caller_mode
            else:
                expected_pc = binding.get('expected_caller_pc')
                expected_mode = binding.get('expected_caller_mode')
                if expected_pc is None or expected_mode is None:
                    raise _ObserverIdentityError(
                        'caller_hook_without_bx_expectation', {'hook_pc': pc})
                if pc != expected_pc:
                    raise _ObserverIdentityError(
                        'caller_hook_pc_mismatch',
                        {'hook_pc': pc, 'expected_pc': expected_pc})
                if mode != expected_mode:
                    raise _ObserverIdentityError(
                        'caller_hook_mode_mismatch',
                        {'hook_mode': mode, 'expected_mode': expected_mode,
                         'hook_size': size,
                         'source_pc': instructions[1]['pc'],
                         'source_lr': instructions[1]['before']['gpr']['lr']})
                if size != (4 if expected_mode == 'arm' else 2):
                    raise _ObserverIdentityError(
                        'caller_hook_size_mismatch',
                        {'hook_size': size, 'expected_mode': expected_mode,
                         'source_pc': instructions[1]['pc']})
                second = instructions[1]
                if pc != (second['before']['gpr']['lr'] & ~1):
                    raise _ObserverIdentityError(
                        'caller_hook_not_the_bx_lr_target',
                        {'hook_pc': pc,
                         'bx_lr': second['before']['gpr']['lr']})
                before = thread_boot.snapshot(uc)
                second.update({'next_readback': before, 'next_pc': pc,
                               'next_mode': mode, 'next_size': size,
                               'next_hook_thread_verified': True})
                instructions.append({'index': 3, 'role': 'caller_after_bx_lr',
                                     'pc': pc, 'raw_hex': raw_hex,
                                     'thread_id': current.thread_id, 'mode': mode,
                                     'size': size, 'hook_count': runner.count,
                                     'before': before, 'thread_verified': True,
                                     'tpidruro': live_tpidruro,
                                     'source_bx_pc': second['pc'],
                                     'source_lr': second['before']['gpr']['lr'],
                                     'note': ('observed BEFORE this caller instruction executes; '
                                              'it proves the BX LR executed, not that the caller '
                                              'instruction completed')})
                observer['instruction_3_thread_verified'] = True
                observer['bx_executed_by_caller_hook'] = True
                observer['native_guest_executed_by_thread'] = True
                observer['native_execution_witness'] = 'caller_hook_confirmed'
                binding['last_hook_count'] = runner.count
                binding['closed'] = True
            observer['same_thread_verified'] = True
            observer['live_tpidruro_matches'] = True
            if binding['stage'] == 1 and not observer['native_guest_executed_by_thread']:
                observer['native_execution_witness'] = 'incomplete_next_hook_missing'
        except _ObserverIdentityError as error:
            binding['closed'] = True
            observer['identity_failure'] = error.reason
            observer['identity_failure_detail'] = error.detail
            observer['native_execution_witness'] = 'identity_failure'
            runner.stop('arbiter_signal_observer_identity_mismatch',
                        {'terminal': True, 'transaction_committed': True,
                         'reason': error.reason, **error.detail,
                         'native_hooks_observed': len(observer['instructions']),
                         'guest_continued': False})
            return
        except Exception as error:  # noqa: BLE001 - committed; never invent evidence
            binding['closed'] = True
            observer['identity_failure'] = 'observer_read_failed'
            observer['native_execution_witness'] = 'observer_failure'
            runner.stop('arbiter_signal_observer_failed',
                        {'terminal': True, 'transaction_committed': True, 'error': str(error)})
            return


def request(runner, uc, pc, raw, mode, size):
    """SVC hook entry: validate the profile + the live trap, then defer.

    Nothing is written here: the plan is read-only, and the actual transaction
    runs outside ``emu_start`` in ``apply_transition``. The pending request is
    ALWAYS cleared by the runner before the transaction, so a refused request
    never leaves a half-armed state behind.
    """
    def no(reason, **extra):
        return {'ok': False, 'reason': reason, 'guest_resumed': False, **extra}

    if getattr(runner, '_pending_arbiter_signal', None) is not None:
        return no('arbiter_signal_request_pending')
    try:
        if getattr(runner, 'address_arbitration', 'none') != 'signal-all-empty':
            return no('arbiter_signal_profile_mismatch')
        kernel = runner.kernel
        if (kernel is None or kernel.threading != 'create-preempt-core0-page8'
                or kernel.thread_context != 'kernel-tls'
                or kernel.mode not in kernel_3ds.Kernel3DS.ARBITER_MODES):
            return no('arbiter_signal_profile_mismatch')
        if (mode != 'arm' or type(size) is not int or size != 4 or type(pc) is not int
                or pc < 0 or pc > 0xfffffffb or pc % 4 or raw != bytes.fromhex('220000ef')
                or bytes(uc.mem_read(pc, 4)) != raw or uc.reg_read(arm.UC_ARM_REG_PC) != pc
                or uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20):
            return no('invalid_arbitrate_trap')
        handle = uc.reg_read(arm.UC_ARM_REG_R0)
        trap = {'pc': pc, 'raw_hex': raw.hex(), 'mode': mode, 'size': size,
                'architecture': architecture_snapshot(uc)}
        plan = model.prepare(kernel, handle, trap)
        if not plan['ok']:
            return no('invalid_arbiter_signal_plan', prepare_reason=plan.get('reason'))
        runner._pending_arbiter_signal = {'kind': KIND, 'plan': plan, 'uc': uc, 'pc': pc}
        uc.emu_stop()
        return {'ok': True, 'guest_resumed': False}
    except Exception:  # noqa: BLE001 - refuse any malformed trap or backend read
        runner._pending_arbiter_signal = None
        return no('arbiter_signal_request_failed')


def apply_transition(runner, uc, pending):
    """Stopped-engine transaction: validate, commit, linearize, observe, or roll back."""
    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND, 'guest_resumed': False, **extra}

    plan = pending.get('plan') if isinstance(pending, dict) else None
    if (not isinstance(plan, dict) or plan.get('ok') is not True or plan.get('kind') != KIND
            or pending.get('uc') is not uc):
        return fail('invalid_arbiter_signal_plan', transaction_committed=False, terminal=True)
    kernel = runner.kernel
    trap = {'pc': plan['trap_pc'], 'raw_hex': plan['trap_raw_hex'], 'mode': plan['trap_mode'],
            'size': plan['trap_size'], 'architecture': plan['trap_architecture']}
    try:
        fresh = model.prepare(kernel, plan.get('handle'), trap)
    except Exception:  # noqa: BLE001 - a malformed live graph is a refusal, not a commit
        fresh = {'ok': False}
    identities = ('manager', 'current', 'arbiter', 'registry')
    values = ('handle', 'trap_pc', 'trap_raw_hex', 'trap_mode', 'trap_size',
              'current_thread_id', 'current_priority', 'current_nominal',
              'ready_peer_priority', 'blocked_peer_ids', 'target_address',
              'arbitration_type', 'signed_value', 'timeout_low', 'timeout_high', 'next_pc')
    if (not fresh.get('ok') or any(plan.get(key) is not fresh.get(key) for key in identities)
            or any(plan.get(key) != fresh.get(key) for key in values)
            or plan['trap_architecture'] != fresh['trap_architecture']):
        return fail('stale_plan', transaction_committed=False)
    try:
        live = architecture_snapshot(uc)
        if (live != plan['trap_architecture']
                or uc.reg_read(arm.UC_ARM_REG_PC) != plan['trap_pc']
                or uc.reg_read(arm.UC_ARM_REG_R0) != plan['handle']
                or uc.reg_read(arm.UC_ARM_REG_R1) != plan['target_address']
                or uc.reg_read(arm.UC_ARM_REG_R2) != 0
                or bytes(uc.mem_read(plan['trap_pc'], 4)).hex() != plan['trap_raw_hex']):
            return fail('invalid_live_trap', transaction_committed=False)
    except Exception as error:  # noqa: BLE001 - refuse rather than trust an unreadable trap
        return fail('invalid_live_trap', transaction_committed=False, error=str(error))
    try:
        pre = boundary_snapshot(runner, uc, plan, 'pre_arbiter_signal_trap')
    except Exception as error:  # noqa: BLE001 - observation precedes every CPU/record write
        return fail('arbiter_signal_precommit_observation_failed', transaction_committed=False,
                    terminal=True, error=str(error))
    try:
        recovery_context = uc.context_save()
        if not isinstance(recovery_context, UcContext):
            raise TypeError('invalid recovery context')
        undo = _snapshot_records(runner)
        if architecture_snapshot(uc) != pre['cpu_architecture']:
            raise RuntimeError('live CPU changed during recovery capture')
    except Exception as error:  # noqa: BLE001 - nothing was written yet
        return fail('arbiter_signal_recovery_capture_failed', transaction_committed=False,
                    terminal=True, restoration_confirmed=False, error=str(error))
    arbiter, registry, manager = (plan['arbiter'], plan['registry'], plan['manager'])
    current_id = plan['current_thread_id']
    stage = 'model'
    record = None
    try:
        # address_arbiter.cpp:118-143 source order for type 0 Signal, value < 0:
        # ResumeAllThreads partitions THIS arbiter's own waiting_threads. The set
        # was born empty and no host Wait entry exists, so it stays empty, nothing
        # is resumed/erased and num_threads is 0. No model field is written here;
        # the registry identity/contents/mutation counter are re-read live.
        if arbiter.wait_registry is not registry or not registry.is_empty():
            raise RuntimeError('arbiter wait registry changed before commit')
        _checkpoint('model_empty_resume_all')
        # num_threads == 0 with current_priority < 49: the :135 AddTicks(1614)
        # compensation is NOT executed (>= 49 is refused by prepare, not skipped).
        if manager.priorities[current_id] >= 49:
            raise RuntimeError('priority tick compensation dependency appeared')
        _checkpoint('model_no_tick_compensation')
        stage = 'cpu_return'
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, plan['next_pc'])
        _checkpoint('cpu_return_write')
        actual_cpu = architecture_snapshot(uc)
        if actual_cpu != _cpu_expected(pre['cpu_architecture'], plan):
            raise RuntimeError('arbiter signal CPU readback mismatch')
        _checkpoint('cpu_readback')
        stage = 'record'
        record = _build_record(plan, pre, None, {}, actual_cpu)
        if len(runner.arbiter_signal_records) >= HISTORY_CAPACITY:
            raise RuntimeError('arbiter signal evidence capacity exceeded')
        _checkpoint('record')
        # The handled-service record is the real, single SVC count of this run;
        # it is appended before the post boundary so the boundary observes it.
        runner.handled_svcs.append({
            'svc_number': hex(0x22), 'name': 'ArbitrateAddress',
            'pc': plan['trap_pc'], 'file_off': runner.file_off(plan['trap_pc']),
            'opcode': plan['trap_raw_hex'], 'mode': plan['trap_mode'],
            'contract': plan['source'],
            'handle': plan['handle'], 'arbitration_type': plan['arbitration_type'],
            'signed_value': plan['signed_value'],
            'target_address': plan['target_address'],
            'woken_threads': 0, 'ticks_added': 0, 'context_switch': False,
            'result': 0, 'result_staged_only': True,
            'note': ('HLE signal subset: the typed arbiter\'s born-empty wait set yields '
                     'ResultSuccess with 0 woken threads; R0/PC are staged for the guest\'s '
                     'own POP/BX; no guest word is read or written')})
        runner.arbiter_signal_records.append(record)
        _checkpoint('post_append')
        stage = 'post_observe'
        post = boundary_snapshot(runner, uc, plan, 'post_arbiter_signal_before_guest')
        checks = boundary_checks(pre, post, plan)
        if not all(value for key, value in checks.items() if key != 'stable_components'):
            raise RuntimeError('arbiter signal boundary invariant failed: ' + str(checks))
        _checkpoint('post_observe')
        record['history']['boundary_post'] = deepcopy(post)
        record['history']['boundary_checks'] = deepcopy(checks)
        stage = 'linearization'
        final_cpu = architecture_snapshot(uc)
        if final_cpu != post['cpu_architecture']:
            raise RuntimeError('arbiter signal post-record CPU changed')
        final_boundary = boundary_snapshot(runner, uc, plan, 'post_record_before_guest')
        if not _boundary_equal(post, final_boundary):
            raise RuntimeError('arbiter signal post-record boundary changed')
        if not _records_intact(runner, undo):
            raise RuntimeError('arbiter signal post-record record list identity changed')
        _checkpoint('post_record_linearization')
        if binding_count(runner) >= HISTORY_CAPACITY:
            raise RuntimeError('arbiter signal observer capacity exceeded')
        _register_observer(runner, record, plan, uc)
        record['history']['linearization'] = {
            'post_record_boundary_verified': True,
            'post_record_cpu_verified': True,
            'record_list_identity_verified': True,
            'handled_svc_list_identity_verified': True,
            'record_appended_before_verification_withdrawable': True}
        return {'ok': True, 'kind': KIND, 'recorded': True, 'guest_resumed': False,
                'context_switched': False, 'selected_thread_id': current_id,
                'history': record['history'], 'boundary_pre': pre, 'boundary_post': post,
                'boundary_checks': checks, 'transaction_committed': True}
    except Exception as error:  # noqa: BLE001 - unified rollback for every failure stage
        restore = _restore_records(runner, undo)
        records_restored = bool(restore['records'])
        handled_svcs_restored = bool(restore['handled_svcs'])
        cpu_verified = False
        cpu_state = 'unknown'
        context_restore_attempted = False
        recovery_confirmed = False
        recovery_error = None
        recovery = None
        try:
            current_cpu = architecture_snapshot(uc)
        except Exception as snapshot_error:  # noqa: BLE001 - cannot attest the CPU
            current_cpu = None
            cpu_state = 'snapshot_unavailable'
            recovery_error = str(snapshot_error)
        if current_cpu is not None:
            if current_cpu == plan['trap_architecture']:
                cpu_verified = True
                cpu_state = 'verified_unchanged'
            else:
                cpu_state = 'restore_attempted'
                try:
                    try:
                        uc.context_restore(recovery_context)
                    finally:
                        context_restore_attempted = True
                        exclusive_boot.context_loaded(
                            manager, current_id,
                            'arbiter signal rollback context restore attempted; monitor clear unverified')
                    trap_cpu = plan['trap_architecture']
                    uc.cpr_write(15, 0, 13, 0, 3, 0, False, trap_cpu['tpidruro'])
                    uc.cpr_write(15, 0, 13, 0, 2, 0, False, trap_cpu['tpidrurw'])
                    uc.cpr_write(15, 0, 1, 0, 2, 0, False, trap_cpu['cpacr'])
                    uc.reg_write(arm.UC_ARM_REG_SPSR, trap_cpu['spsr'])
                    cpu_verified = architecture_snapshot(uc) == trap_cpu
                    cpu_state = 'verified_restored' if cpu_verified else 'readback_mismatch'
                except Exception as restore_error:  # noqa: BLE001 - CPU restore unconfirmed
                    cpu_verified = False
                    cpu_state = 'restore_failed'
                    recovery_error = str(restore_error)
        try:
            recovery = boundary_snapshot(runner, uc, plan, 'post_rollback_recovery')
            recovery_confirmed = _recovery_confirmed(pre, recovery, context_restore_attempted)
        except Exception as boundary_error:  # noqa: BLE001 - recovery boundary unavailable
            recovery_confirmed = False
            recovery_error = recovery_error or str(boundary_error)
        restored = (records_restored and handled_svcs_restored and cpu_verified
                    and recovery_confirmed)
        return fail('arbiter_signal_transaction_rolled_back' if restored
                    else 'arbiter_signal_transaction_rollback_failed',
                    stage=stage, error=str(error), terminal=True,
                    restoration_confirmed=restored,
                    transaction_committed=False if restored else None,
                    records_restored=records_restored,
                    handled_svcs_restored=handled_svcs_restored,
                    cpu_restored=cpu_verified, cpu_state=cpu_state,
                    recovery_confirmed=recovery_confirmed, recovery_error=recovery_error,
                    context_restore_attempted=context_restore_attempted,
                    exclusive_monitor_clear_verified=False,
                    boundary_pre=pre, boundary_post_after_rollback=recovery)
