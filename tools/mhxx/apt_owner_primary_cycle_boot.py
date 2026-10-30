"""Stopped-engine transaction for the PRIMARY owner ReleaseMutex with NO waiters.

``apt_release_boot.request`` stages the plan produced by
``apt_owner_primary_cycle_3ds``; this module runs OUTSIDE ``emu_start`` and
performs the deferred transaction on the SAME live Kernel3DS / ThreadManager /
primary ``ThreadState`` / UC / TLS slot:

1. re-validate the staged plan against the live objects twice: first the
   IDENTITY of every private strong root (kernel, manager, handles namespace and
   its object map, service registry entry/transport/backend/application, SM
   service/registry/process/record/semaphore, mutex ref/backing, every peer
   thread/wait/context/ref/backing/reverse relation, the UC and the runner) and
   the frozen slot geometry / scheduler tables, then the full live trap;
2. freeze the independent ``pre`` boundary and take an opaque recovery context
   plus a root-slot undo table;
3. stage the host-compatibility ARM return ``R0 = 0`` / ``PC = trap + 4`` and
   require the FULL architecture read-back to equal the pre scene plus exactly
   those two registers (every other GPR, CPSR, SPSR, VFP, CPACR, TPIDRURO and
   TPIDRURW unchanged);
4. apply ONLY the source delta in ``Mutex::Release`` order: recursion 1 -> 0,
   erase the sole held reference, keep the effective priority at the nominal 48
   (UpdatePriority over an empty set), clear ``holding_owner``, perform the
   empty wakeup as a no-op and observe that no thread is Ready for the
   requested reschedule.  ``mutex.priority`` stays the stale **48**;
5. freeze the independent ``post`` boundary and verify the exact mutex/scheduler
   delta, every peer/wait/reverse/retention and that no root was replaced;
6. build ONE bounded operation record, seal its serialized size BEFORE the
   append and, if the full pre/post copies would break the 64KiB bound, store a
   TRANSPARENT deduplicated post readback (``boundary_pre`` reference + exact
   part delta + actual part/whole digest + actual CPU) instead.  A record that
   still cannot fit is refused with a pre-commit rollback, never appended
   oversized.  The actual fresh final read after the append is stored as its own
   deduplicated readback;
7. only then publish the strong native observer for the guest ``bx lr`` at
   ``trap + 4`` and the caller frozen from the first hook's real LR.

Any failure before the commit is rolled back completely and CONTAINED: the root
slots, model containers and fields are restored by identity, the CPU is re-read
from the live UC and - when it really changed - restored from the
source-owned context with CPACR/TPIDRURO/TPIDRURW/SPSR, then an independent
recovery boundary must equal ``pre`` AND its strong roots must match again.
``transaction_committed`` is only ``False`` when that rollback is confirmed,
otherwise the structured verdict is ``None`` (unknown): a rollback exception is
caught, bounded and never replaces the original error, and no guest step is
invented.  An observer or capacity failure after the commit is a real terminal
stop with ``transaction_committed=True``.
"""
from __future__ import annotations

from weakref import WeakKeyDictionary

from unicorn import arm_const as arm
from unicorn.unicorn import UcContext

import apt_mutex_reacquire_3ds as peer_model
import apt_mutex_reacquire_record as record_bound
import apt_owner_primary_cycle_3ds as model
import apt_owner_release_boot as owner_boot
import exclusive_boot

KIND = model.KIND
PROFILE = model.PROFILE
architecture_snapshot = owner_boot.architecture_snapshot
HISTORY_CAPACITY = owner_boot.HISTORY_CAPACITY
BINDING_CAPACITY = owner_boot.HISTORY_CAPACITY
MAX_RECORD_BYTES = record_bound.MAX_RECORD_BYTES
OBSERVER_HEADROOM_BYTES = record_bound.OBSERVER_HEADROOM_BYTES
record_bytes = record_bound.record_bytes
bounded_error = record_bound.bounded_error
bounded_text = record_bound.bounded_text
FINAL_PARTS = ('stable', 'scheduler', 'cpu_architecture')
FINAL_READBACK_SCHEMA = 'apt_owner_primary_cycle_final_readback/1'
POST_READBACK_SCHEMA = 'apt_owner_primary_cycle_post_readback/1'
RECORD_MODES = ('full', 'deduplicated_post')
_MANAGER_CONTAINERS = ('priorities', 'nominal_priorities', 'status', 'waits',
                       'backing_waiters', 'contexts', 'threads', 'exclusive')


def _checkpoint(stage):
    """Fault-injection boundary; never touches model or CPU."""


def boundary_snapshot(runner, uc, plan, phase):
    """Reuse the owner-release frozen boundary: it is plan-key driven, not kind driven."""
    return owner_boot.boundary_snapshot(runner, uc, plan, phase)


def _cpu_expected(pre_cpu, plan):
    expected = owner_boot.deepcopy(pre_cpu)
    expected['gpr']['r0'] = 0
    expected['gpr']['pc'] = plan['next_pc']
    return expected


def boundary_checks(pre, post, plan):
    """Exact pre/post comparison: only the release delta may differ."""
    a, z = pre['scheduler'], post['scheduler']
    owner_id = plan['owner_thread_id']
    components = {key: pre['stable'][key] == post['stable'][key]
                  for key in pre['stable'] if key != 'mutex'}
    pre_mutex, post_mutex = pre['stable']['mutex'], post['stable']['mutex']
    mutex_delta = (
        pre_mutex['identity'] == post_mutex['identity'] == id(plan['backing'])
        and pre_mutex['owner_identity'] == id(plan['owner'])
        and post_mutex['owner_identity'] is None
        and pre_mutex['owner_thread_id'] == owner_id and post_mutex['owner_thread_id'] is None
        and pre_mutex['recursion'] == 1 and post_mutex['recursion'] == 0
        # The stale value the previous Acquire stored is preserved by Release.
        and pre_mutex['priority'] == post_mutex['priority'] == plan['mutex_priority_after']
        and pre_mutex['priority'] == model.PRIMARY_CYCLE_PRIORITY
        and pre_mutex['guest_refs'] == post_mutex['guest_refs'] == plan['guest_refs_before']
        and pre_mutex['service_owned'] is True and post_mutex['service_owned'] is True
        and pre_mutex['destroyed'] is False and post_mutex['destroyed'] is False
        and pre_mutex['waiters'] == post_mutex['waiters'] == ()
        and pre_mutex['in_backing_waiters'] is False and post_mutex['in_backing_waiters'] is False
        and pre_mutex['owner_held_contains_mutex'] is True
        and post_mutex['owner_held_contains_mutex'] is False)
    expected = owner_boot.deepcopy(a)
    expected['held_identities'][owner_id] = ()
    expected.update({'current_id': owner_id, 'kernel_thread_id': owner_id,
                     'kernel_thread_identity': id(plan['owner']),
                     'mutex_recursion': 0, 'mutex_holding_owner_identity': None,
                     'mutex_waiters': ()})
    return {
        'stable_components': components,
        'stable_fields_equal': all(components.values()),
        'preconditions': (
            a['current_id'] == owner_id and a['kernel_thread_id'] == owner_id
            and a['kernel_thread_identity'] == id(plan['owner'])
            and a['status'][owner_id] == 'Running'
            and a['priorities'][owner_id] == plan['owner_effective_before']
            and a['priorities'][owner_id] == a['nominal_priorities'][owner_id] == plan['owner_nominal']
            and a['held_identities'][owner_id] == (id(plan['backing']),)
            and a['pending_identities'][owner_id] == ()
            and not a['mutex_waiters'] and a['mutex_priority'] == plan['mutex_priority_before']
            and plan['ready_competitors'] == 0 and plan['ready_peer_ids'] == ()),
        'mutex_owner_released': mutex_delta,
        'scheduler_exact_release_delta': z == expected,
        'no_context_switch': (a['current_id'] == z['current_id'] == owner_id
                              and a['kernel_thread_identity'] == z['kernel_thread_identity']
                              == id(plan['owner'])
                              and a['status'] == z['status'] and a['priorities'] == z['priorities']),
        'no_ready_peer_created': all(status != 'Ready' for status in z['status'].values()),
        'blocked_peers_unchanged': pre['stable']['peers'] == post['stable']['peers'],
        'waits_unchanged': (a['wait_ids'] == z['wait_ids']
                            and a['backing_waiter_identities'] == z['backing_waiter_identities']),
        'pre_cpu_matches_live_trap': pre['cpu_architecture'] == plan['trap_architecture'],
        'cpu_return_exact': post['cpu_architecture'] == _cpu_expected(pre['cpu_architecture'], plan)}


def _root_failures(kernel, uc, plan, runner, profile):
    """Strong-root identity/value failures against the private staged bindings.

    The live ref/backing come from the LIVE handle namespace, never from the
    staged plan, so a replaced reference (or a namespace swap) is detected.
    """
    try:
        handles = getattr(kernel, 'handles', None)
        handle = plan.get('handle')
        live_ref = (handles.lookup(handle)
                    if handles is not None and type(handle) is int else None)
        live_backing = getattr(live_ref, 'backing', None)
        live = peer_model.roots(kernel, uc, ref=live_ref, backing=live_backing, runner=runner)
        live.update(model.extra_bindings(kernel))
        live['release_profile'] = profile
        return (peer_model.root_mismatches(plan.get('bindings'), live)
                + model.extra_root_mismatches(plan.get('bindings'), live))
    except Exception as error:  # noqa: BLE001 - unreadable roots are not intact
        return ['roots_read=' + bounded_error(error)]


def _final_readback(final, post, hook_count):
    """Deduplicated proof of the ACTUAL fresh read taken after the record append."""
    delta = {part: {key: final[part][key] for key in final[part]
                    if post[part].get(key) != final[part][key]}
             for part in FINAL_PARTS
             if isinstance(final.get(part), dict) and final.get(part) != post.get(part)}
    composite = {part: final[part] for part in FINAL_PARTS}
    return {
        'schema': FINAL_READBACK_SCHEMA, 'mode': 'boundary_post_reference_plus_explicit_delta',
        'provenance': {'stage': 'linearization', 'read_after_record_append': True,
                       'guest_instructions_after_append': 0, 'engine_stopped': True,
                       'reconstructed_from_post': False, 'hook_count_at_read': hook_count,
                       'read_order': ['full_architecture_snapshot', 'boundary_snapshot']},
        'base': 'boundary_post', 'delta': delta,
        'parts_sha256': {part: record_bound.canonical_sha256(final[part]) for part in FINAL_PARTS},
        'sha256': record_bound.canonical_sha256(composite),
        'final_cpu': owner_boot.deepcopy(final['cpu_architecture'])}


def _post_readback(post, pre, hook_count):
    """Deduplicated POST boundary: boundary_pre reference + exact delta + actual digests.

    Used only when the full pre/post copies would break the record cap.  It keeps
    the actual fresh post snapshot's per-part and whole digests plus its full
    actual CPU, so nothing observed is replaced by an expectation.
    """
    delta = {part: {key: post[part][key] for key in post[part]
                    if pre[part].get(key) != post[part][key]}
             for part in FINAL_PARTS}
    composite = {part: post[part] for part in FINAL_PARTS}
    return {
        'schema': POST_READBACK_SCHEMA, 'mode': 'boundary_pre_reference_plus_explicit_delta',
        'provenance': {'stage': 'post_observe', 'read_after_the_model_and_cpu_commit': True,
                       'guest_instructions_after_commit': 0, 'engine_stopped': True,
                       'reconstructed_from_pre': False, 'hook_count_at_read': hook_count,
                       'full_copy_dropped_only_for_the_64KiB_bound': True},
        'base': 'boundary_pre', 'delta': delta,
        'parts_sha256': {part: record_bound.canonical_sha256(post[part]) for part in FINAL_PARTS},
        'sha256': record_bound.canonical_sha256(composite),
        'final_cpu': owner_boot.deepcopy(post['cpu_architecture'])}


def _build_record(plan, pre, post, checks, actual_cpu, appended_index, mode):
    history = {
        'kind': KIND, 'release_profile': PROFILE, 'owner_thread_id': plan['owner_thread_id'],
        'owner_nominal': plan['owner_nominal'],
        'owner_effective_before': plan['owner_effective_before'],
        'owner_effective_after': plan['owner_effective_after'],
        'mutex_priority_before': plan['mutex_priority_before'],
        'mutex_priority_after': plan['mutex_priority_after'],
        'mutex_priority_policy': ('Release never writes mutex.priority: the 48 stored by the '
                                  'previous Acquire is preserved (not reset to 63)'),
        'recursion_before': 1, 'recursion_after': 0,
        'guest_refs_before': plan['guest_refs_before'], 'holding_owner_after': None,
        'owner_held_after': False, 'selected_thread_id': plan['owner_thread_id'],
        'context_switch': False, 'context_loaded': False,
        'waiter_count': 0, 'wakeup_iterations': 0, 'wakeups': 0, 'waiters_woken': 0,
        'ready_competitors': 0, 'blocked_peer_ids': list(plan['blocked_peer_ids']),
        'blocked_peer_kinds': list(plan['blocked_peer_kinds']),
        'threads_created': 0, 'handles_allocated': 0, 'guest_memory_written': False,
        'source': plan['source'], 'source_order': list(plan['source_order']),
        'pc_policy': ('host compatibility: ARM trap PC + 4; the following native guest '
                      'BX LR determines the real mode/PC, no hardware behavior claimed'),
        'owner_live_trap': owner_boot.deepcopy(plan['trap_architecture']),
        'expected_cpu_after_return': owner_boot.deepcopy(actual_cpu),
        'boundary_checks': owner_boot.deepcopy(checks),
        'record_mode': mode,
        'linearization': {'record_index': appended_index}}
    record = {'kind': KIND, 'release_profile': PROFILE, 'operation_kind': 'primary_no_waiter_cycle',
              'owner_thread_id': plan['owner_thread_id'], 'handle': plan['handle'],
              'mutex_object_key': 'service:APT_U:Lock',
              'trap': {'pc': plan['trap_pc'], 'raw_hex': plan['trap_raw_hex'],
                       'mode': plan['trap_mode'], 'size': plan['trap_size'],
                       'thread_id': plan['owner_thread_id'], 'r0_handle': plan['handle'],
                       'tpidruro': plan['trap_architecture']['tpidruro']},
              'prepared_return': {'r0': 0, 'pc': plan['next_pc'], 'native_svc': False,
                                  'policy': 'host compatibility return; the guest executes the next instruction'},
              'blocked_peers': owner_boot.deepcopy(plan['blocked_peers']),
              'history': history, 'result_staged': True, 'guest_resumed_at_commit': False,
              'context_switched': False, 'exclusive_monitor_clear_verified': False,
              'status_at_commit': dict(plan['manager'].status),
              'selected_thread_id': plan['owner_thread_id'],
              'observers': [{'thread_id': plan['owner_thread_id'],
                             'expected_initial_pc': plan['next_pc'], 'instructions': [],
                             'binding': ('strong live primary ThreadState + ThreadManager + this UC '
                                         '+ live TPIDRURO + the frozen private root bindings; '
                                         'object refs stay private, never JSON'),
                             'same_owner_verified': False, 'live_tpidruro_matches': False,
                             'native_guest_executed_by_owner': False,
                             'native_execution_witness': 'not_witnessed'}]}
    if mode == 'full':
        history['boundary_pre'] = owner_boot.deepcopy(pre)
        history['boundary_post'] = owner_boot.deepcopy(post)
    else:
        history['boundary_pre'] = owner_boot.deepcopy(pre)
        history['boundary_post_readback'] = _post_readback(post, pre, len(history))
    return record


def _fit_record(plan, pre, post, checks, actual_cpu, index):
    """Build the record and pick the largest representation that fits the cap."""
    record = _build_record(plan, pre, post, checks, actual_cpu, index, 'full')
    _seal_record_size(record)
    if record_bytes(record) + OBSERVER_HEADROOM_BYTES < MAX_RECORD_BYTES:
        return record
    record = _build_record(plan, pre, post, checks, actual_cpu, index, 'deduplicated_post')
    _seal_record_size(record)
    if record_bytes(record) + OBSERVER_HEADROOM_BYTES < MAX_RECORD_BYTES:
        return record
    raise RuntimeError('primary cycle record cannot fit the 64KiB bound (bytes='
                       f'{record_bytes(record)} cap={MAX_RECORD_BYTES} '
                       f'headroom={OBSERVER_HEADROOM_BYTES})')


def _snapshot_roots(kernel, plan):
    """Capture the live root SLOTS (owner, attribute, original object) for an exact undo."""
    slots = [('kernel', kernel, 'handles'), ('kernel', kernel, 'thread_manager'),
             ('kernel', kernel, 'service_registry'), ('kernel', kernel, 'thread_state')]
    root_slots = [(owner, attr, getattr(owner, attr, None)) for _, owner, attr in slots]
    handles = kernel.handles
    if handles is not None:
        for attr in ('objects', '_next_handle', 'created', 'closed'):
            root_slots.append((handles, attr, getattr(handles, attr, None)))
    entry = (kernel.service_registry or {}).get('APT:A')
    transport = getattr(entry, 'transport', None)
    if transport is not None:
        root_slots.append((transport, 'server_backend', getattr(transport, 'server_backend', None)))
    # The service-registry DICT identity is already captured above; its entry is
    # re-derived from that dict, never rebound through setattr on a dict.
    return root_slots


def _restore_roots(root_slots):
    """Rebind every captured root slot; returns (restored, bounded_error_or_None)."""
    try:
        for owner, attr, original in root_slots:
            if getattr(owner, attr, None) is not original:
                setattr(owner, attr, original)
        intact = all(getattr(owner, attr, None) is original for owner, attr, original in root_slots)
    except Exception as error:  # noqa: BLE001 - restoration cannot be attested
        return False, bounded_error(error)
    return intact, (None if intact else 'root_slot_verification_mismatch')


def _containers_intact(manager, runner, undo):
    return owner_boot._containers_intact(manager, runner, undo)


_BINDINGS = WeakKeyDictionary()  # runner -> bounded private strong-identity bindings


def binding_count(runner):
    """Open strong observer bindings for this runner (diagnostics/tests only)."""
    try:
        return sum(1 for binding in _BINDINGS.get(runner, ()) if not binding['closed'])
    except TypeError:
        return 0


def _register_observer(runner, record, plan, uc):
    bindings = _BINDINGS.setdefault(runner, [])
    if len(bindings) >= BINDING_CAPACITY:
        raise RuntimeError('primary cycle release observer registry capacity exceeded')
    owner = plan['owner']
    expected_raw = bytes(uc.mem_read(plan['next_pc'], 4))
    if expected_raw.hex() != '1eff2fe1':
        raise RuntimeError('continuation instruction is not the admitted ARM bx lr')
    bindings.append({'record': record, 'kernel': runner.kernel,
                     'manager': plan['manager'], 'owner': owner, 'uc': uc,
                     'registry': plan.get('bindings'), 'handle': plan['handle'],
                     'slot': (owner.slot_base, owner.slot_index, owner.slot_size),
                     'tls': owner.slot_base, 'expected_pc': plan['next_pc'],
                     'mode': plan['trap_mode'], 'size': plan['trap_size'],
                     'expected_raw': expected_raw, 'closed': False,
                     'last_hook_count': None,
                     'final_cpu': architecture_snapshot(uc)})


class _ObserverIdentityError(Exception):
    def __init__(self, reason, detail):
        super().__init__(reason)
        self.reason = reason
        self.detail = detail


def _refusal(runner, binding, record, observer, stage, projected):
    binding['closed'] = True
    detail = record_bound.observer_refusal(stage=stage, latched_bytes=record_bytes(record),
                                           projected_bytes=projected)
    observer['capacity_refusal'] = detail
    observer['native_guest_executed_by_owner'] = False
    observer['native_execution_witness'] = 'incomplete_not_witnessed'
    runner.stop('primary_cycle_release_observer_record_capacity',
                {'terminal': True, 'transaction_committed': True,
                 'guest_continued': False, 'capacity_refusal': dict(detail)})


def _projected(record, observer, instructions):
    original = observer['instructions']
    observer['instructions'] = instructions
    try:
        return record_bytes(record)
    finally:
        observer['instructions'] = original


def _verify_binding(runner, binding, uc):
    """Strong binding check: every actual root, the slot geometry and the live state."""
    kernel = runner.kernel
    if kernel is None or binding['kernel'] is not kernel:
        raise _ObserverIdentityError('kernel_identity_lost', {'same_kernel': False})
    manager = kernel.thread_manager
    if manager is None or binding['manager'] is not manager:
        raise _ObserverIdentityError('manager_identity_changed', {'same_manager': False})
    if binding['uc'] is not uc:
        raise _ObserverIdentityError('uc_identity_changed', {'same_uc': False})
    thread = binding['owner']
    if (kernel.thread_state is not thread or not manager.owns(thread)
            or manager.current_id != thread.thread_id):
        raise _ObserverIdentityError(
            'primary_not_current',
            {'registered_thread_id': thread.thread_id,
             'kernel_thread_id': getattr(kernel.thread_state, 'thread_id', None),
             'current_id': manager.current_id})
    if manager.status.get(thread.thread_id) != 'Running':
        raise _ObserverIdentityError('primary_not_running',
                                     {'status': manager.status.get(thread.thread_id)})
    if (thread.slot_base, thread.slot_index, thread.slot_size) != binding['slot']:
        raise _ObserverIdentityError(
            'primary_slot_geometry_changed',
            {'slot': [thread.slot_base, thread.slot_index, thread.slot_size],
             'frozen': list(binding['slot'])})
    live_tpidruro = uc.cpr_read(15, 0, 13, 0, 3, 0, False)
    if live_tpidruro != binding['tls']:
        raise _ObserverIdentityError('live_tpidruro_mismatch',
                                     {'live_tpidruro': live_tpidruro, 'frozen': binding['tls']})
    registry = binding['registry']
    profile = registry.get('release_profile') if isinstance(registry, dict) else None
    failures = _root_failures(kernel, uc, {'handle': binding['handle'], 'bindings': registry},
                              runner, profile)
    # The registry view was staged with the mutex ref/backing already bound, so a
    # re-derived view must match it object for object (no numeric ids involved).
    if failures:
        raise _ObserverIdentityError('strong_roots_changed', {'failures': failures[:8]})
    return thread, live_tpidruro


def observe(runner, uc, pc, size):
    """Strong-identity native observation for a committed primary-cycle release record.

    Every hook must land on the frozen instruction bytes, mode and size, with a
    STRICTLY increasing hook counter and unchanged strong roots.  The first hook
    only proves the SVC-return ``bx lr`` is present with the committed full CPU;
    execution is claimed only when a SECOND real same-owner hook lands on the
    caller frozen from the first hook's actual LR.  A missing or capacity-refused
    second hook stays ``not_witnessed``.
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
        if all(item is not record for item in getattr(runner, 'release_transactions', ())):
            binding['closed'] = True
            continue
        observer = record['observers'][0]
        try:
            thread, live_tpidruro = _verify_binding(runner, binding, uc)
            if binding['last_hook_count'] is not None and runner.count <= binding['last_hook_count']:
                raise _ObserverIdentityError('hook_counter_not_increasing',
                                             {'hook_count': runner.count,
                                              'previous': binding['last_hook_count']})
            mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
            instructions = observer['instructions']
            if not instructions:
                if pc != binding['expected_pc']:
                    raise _ObserverIdentityError('next_hook_pc_mismatch',
                                                 {'hook_pc': pc, 'expected_pc': binding['expected_pc']})
                if mode != binding['mode'] or size != binding['size']:
                    raise _ObserverIdentityError(
                        'next_hook_mode_or_size_mismatch',
                        {'hook_mode': mode, 'hook_size': size,
                         'expected_mode': binding['mode'], 'expected_size': binding['size']})
                if bytes(uc.mem_read(pc, size)) != binding['expected_raw']:
                    raise _ObserverIdentityError('expected_instruction_bytes_changed', {'pc': pc})
                before = architecture_snapshot(uc)
                if before != binding['final_cpu']:
                    raise _ObserverIdentityError('first_hook_architecture_differs_from_commit',
                                                 {'committed': list(binding['final_cpu']),
                                                  'live': list(before)})
                entry = {'pc': pc, 'raw_hex': bytes(uc.mem_read(pc, size)).hex(),
                         'thread_id': thread.thread_id, 'mode': mode, 'size': size,
                         'hook_count': runner.count, 'before': before,
                         'frozen_lr': before['gpr']['lr'], 'owner_verified': True,
                         'tpidruro': live_tpidruro,
                         'frozen_raw_hex': binding['expected_raw'].hex()}
                projected = _projected(record, observer, [entry])
                if projected + OBSERVER_HEADROOM_BYTES >= MAX_RECORD_BYTES:
                    _refusal(runner, binding, record, observer, 'first_hook', projected)
                    return
                instructions.append(entry)
                binding['last_hook_count'] = runner.count
            elif len(instructions) == 1 and 'next_readback' not in instructions[-1]:
                readback = architecture_snapshot(uc)
                frozen = instructions[0]['frozen_lr']
                if readback['gpr']['lr'] != frozen:
                    raise _ObserverIdentityError('second_hook_lr_changed',
                                                 {'lr': readback['gpr']['lr'],
                                                  'frozen_lr': frozen})
                expected_pc = frozen & 0xFFFFFFFE
                expected_mode = 'thumb' if frozen & 1 else 'arm'
                if pc != expected_pc or mode != expected_mode:
                    raise _ObserverIdentityError('second_hook_lr_target_or_mode_mismatch',
                                                 {'hook_pc': pc, 'expected_pc': expected_pc,
                                                  'hook_mode': mode, 'expected_mode': expected_mode})
                if readback['tpidruro'] != binding['tls']:
                    raise _ObserverIdentityError('second_hook_tpidruro_mismatch',
                                                 {'tpidruro': readback['tpidruro']})
                source = bytes(uc.mem_read(pc, size))
                patch = {'next_readback': readback, 'next_pc': pc, 'next_mode': mode}
                entry = {'pc': pc, 'raw_hex': source.hex(), 'thread_id': thread.thread_id,
                         'mode': mode, 'size': size, 'hook_count': runner.count,
                         'before': readback, 'source_bytes_exact': True, 'owner_verified': True}
                candidate = owner_boot.deepcopy(instructions)
                candidate[-1].update(patch)
                candidate.append(entry)
                projected = _projected(record, observer, candidate)
                if projected + OBSERVER_HEADROOM_BYTES >= MAX_RECORD_BYTES:
                    _refusal(runner, binding, record, observer, 'second_hook', projected)
                    return
                instructions[-1].update(patch)
                instructions.append(entry)
                binding['last_hook_count'] = runner.count
                binding['closed'] = True
            observer['same_owner_verified'] = True
            observer['live_tpidruro_matches'] = True
            witnessed = bool(instructions) and 'next_readback' in instructions[0]
            observer['native_guest_executed_by_owner'] = witnessed
            observer['native_execution_witness'] = ('next_readback_confirmed' if witnessed
                                                    else 'not_witnessed')
        except _ObserverIdentityError as error:
            binding['closed'] = True
            observer['identity_failure'] = error.reason
            observer['identity_failure_detail'] = error.detail
            runner.stop('primary_cycle_release_observer_identity_mismatch',
                        {'terminal': True, 'transaction_committed': True,
                         'reason': error.reason, **error.detail,
                         'native_hooks_observed': len(observer['instructions']),
                         'guest_continued': False})
            return
        except Exception as error:  # noqa: BLE001 - committed; never invent evidence
            binding['closed'] = True
            observer['identity_failure'] = 'observer_read_failed'
            text = bounded_error(error)
            recorded = record_bound.error_metadata_fits(record, text)
            if recorded:
                observer['identity_failure_error'] = text
            runner.stop('primary_cycle_release_observer_failed',
                        {'terminal': True, 'transaction_committed': True, 'error': text,
                         'identity_failure_recorded': recorded, 'guest_continued': False})
            return


def _restore_cpu(uc, manager, plan, recovery, pre):
    """Restore/verify the CPU (never raises); only a fresh readback can return True."""
    trap = pre.get('cpu_architecture') if isinstance(pre, dict) else None
    if not isinstance(trap, dict):
        return False, 'trap_snapshot_unavailable', False, 'boundary_pre has no cpu_architecture'
    errors = []
    try:
        if architecture_snapshot(uc) == trap:
            return True, 'verified_unchanged', False, None
    except Exception as error:  # noqa: BLE001 - unreadable scene is unconfirmed
        errors.append('read_before=' + bounded_error(error))
    try:
        uc.reg_write(arm.UC_ARM_REG_R0, trap['gpr']['r0'])
        uc.reg_write(arm.UC_ARM_REG_PC, trap['gpr']['pc'])
    except Exception as error:  # noqa: BLE001
        errors.append('register_restore=' + bounded_error(error))
    try:
        if architecture_snapshot(uc) == trap:
            return True, 'verified_register_restore', False, None
    except Exception as error:  # noqa: BLE001
        errors.append('read_after_registers=' + bounded_error(error))
    attempted = False
    try:
        try:
            uc.context_restore(recovery)
        finally:
            attempted = True
            exclusive_boot.context_loaded(
                manager, plan['owner_thread_id'],
                'primary cycle rollback context restore attempted; monitor clear unverified')
        for restore in (lambda: uc.cpr_write(15, 0, 13, 0, 3, 0, False, trap['tpidruro']),
                        lambda: uc.cpr_write(15, 0, 13, 0, 2, 0, False, trap['tpidrurw']),
                        lambda: uc.cpr_write(15, 0, 1, 0, 2, 0, False, trap['cpacr']),
                        lambda: uc.reg_write(arm.UC_ARM_REG_SPSR, trap['spsr'])):
            try:
                restore()
            except Exception as error:  # noqa: BLE001 - keep restoring the rest
                errors.append('cp15_restore=' + bounded_error(error))
        try:
            restored = architecture_snapshot(uc) == trap
        except Exception as error:  # noqa: BLE001 - unreadable readback is never True
            errors.append('read_after_context=' + bounded_error(error))
            restored = False
        return (restored, 'verified_restored' if restored else 'readback_mismatch',
                attempted, _detail(errors))
    except Exception as restore_error:  # noqa: BLE001 - CPU restore unconfirmed
        errors.append('context_restore=' + bounded_error(restore_error))
        try:
            restored = architecture_snapshot(uc) == trap
        except Exception as read_error:  # noqa: BLE001
            errors.append('read_after_context=' + bounded_error(read_error))
            restored = False
        return (restored, 'verified_after_partial_restore' if restored else 'restore_failed',
                attempted, _detail(errors))


def _detail(errors):
    if not errors:
        return None
    return bounded_text('; '.join(errors))


def apply_transition(runner, uc, pending):
    """Stopped-engine transaction: validate, commit, linearize, observe, or fully roll back."""
    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND, 'guest_resumed': False, **extra}

    plan = pending.get('plan') if isinstance(pending, dict) else None
    if (not isinstance(plan, dict) or plan.get('ok') is not True or plan.get('kind') != KIND
            or pending.get('uc') is not uc or not isinstance(plan.get('bindings'), dict)):
        return fail('invalid_primary_cycle_plan', transaction_committed=False, terminal=True)
    kernel = runner.kernel
    profile = getattr(runner, 'mutex_release', 'none')
    if plan['bindings'].get('release_profile') != profile or profile != PROFILE:
        # The configured release profile changed between request and apply.
        return fail('stale_profile', transaction_committed=False, terminal=True)
    trap = {'pc': plan['trap_pc'], 'raw_hex': plan['trap_raw_hex'], 'mode': plan['trap_mode'],
            'size': plan['trap_size'], 'architecture': plan['trap_architecture']}
    try:
        fresh = model.prepare(kernel, plan.get('handle'), trap)
    except Exception:  # noqa: BLE001 - a malformed live graph is a refusal, not a commit
        fresh = {'ok': False}
    identities = ('manager', 'owner', 'ref', 'backing')
    values = ('handle', 'trap_pc', 'trap_raw_hex', 'trap_mode', 'trap_size', 'owner_thread_id',
              'owner_nominal', 'owner_effective_before', 'mutex_priority_before',
              'recursion_before', 'guest_refs_before', 'blocked_peer_ids',
              'blocked_peer_kinds', 'ready_competitors', 'next_pc')
    if (not fresh.get('ok') or fresh.get('kind') != KIND
            or any(plan.get(key) is not fresh.get(key) for key in identities)
            or any(plan.get(key) != fresh.get(key) for key in values)
            or plan['trap_architecture'] != fresh['trap_architecture']):
        return fail('stale_plan', transaction_committed=False)
    try:
        model.bind_runtime(fresh, uc, runner, profile)
    except Exception as error:  # noqa: BLE001 - unreadable roots are a refusal
        return fail('stale_plan', transaction_committed=False, error=bounded_error(error))
    root_failures = _root_failures(kernel, uc, plan, runner, profile)
    fresh_root_failures = _root_failures(kernel, uc, fresh, runner, profile)
    if root_failures or fresh_root_failures:
        return fail('stale_plan', transaction_committed=False,
                    binding_failures=(root_failures + fresh_root_failures)[:8])
    try:
        live = architecture_snapshot(uc)
        if (live != plan['trap_architecture']
                or uc.reg_read(arm.UC_ARM_REG_PC) != plan['trap_pc']
                or uc.reg_read(arm.UC_ARM_REG_R0) != plan['handle']
                or bytes(uc.mem_read(plan['trap_pc'], 4)).hex() != plan['trap_raw_hex']):
            return fail('invalid_live_trap', transaction_committed=False)
    except Exception as error:  # noqa: BLE001 - refuse rather than trust an unreadable trap
        return fail('invalid_live_trap', transaction_committed=False, error=bounded_error(error))
    try:
        pre = boundary_snapshot(runner, uc, plan, 'pre_primary_cycle_release_trap')
    except Exception as error:  # noqa: BLE001 - observer precedes every model/CPU write
        return fail('primary_cycle_precommit_observation_failed', transaction_committed=False,
                    terminal=True, error=bounded_error(error))
    try:
        recovery_context = uc.context_save()
        if not isinstance(recovery_context, UcContext):
            raise TypeError('invalid recovery context')
        undo = owner_boot._snapshot_model(kernel, plan, runner)
        root_slots = _snapshot_roots(kernel, plan)
        if architecture_snapshot(uc) != pre['cpu_architecture']:
            raise RuntimeError('live CPU changed during recovery capture')
    except Exception as error:  # noqa: BLE001 - nothing was written yet
        return fail('primary_cycle_recovery_capture_failed', transaction_committed=False,
                    terminal=True, restoration_confirmed=False, error=bounded_error(error))
    owner, backing, manager = plan['owner'], plan['backing'], plan['manager']
    owner_id = plan['owner_thread_id']
    registered = _BINDINGS.get(runner)
    bindings_before = None if registered is None else list(registered)
    stage = 'model'
    try:
        # Mutex::Release source order: lock_count-- first, then the held erase, then
        # the UpdatePriority effect (nominal 48 over an empty set), then
        # holding_owner = nullptr, then the empty WakeupAllWaitingThreads (0
        # iterations) and the requested reschedule that keeps the Running owner.
        backing.recursion = 0
        _checkpoint('model_clear_recursion')
        owner.held_mutexes.remove(backing)  # existing container, in place
        _checkpoint('model_release_owner_hold')
        manager.priorities[owner_id] = plan['owner_effective_after']
        _checkpoint('model_priority_unchanged')
        backing.holding_owner = None
        _checkpoint('model_clear_holding_owner')
        _checkpoint('model_empty_wakeup_noop')
        if any(manager.status[tid] == 'Ready' for tid in manager.threads if tid != owner_id):
            raise RuntimeError('a Ready competitor appeared during the release')
        _checkpoint('model_no_ready_competitor')
        stage = 'cpu_return'
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, plan['next_pc'])
        _checkpoint('cpu_return_write')
        actual_cpu = architecture_snapshot(uc)
        if actual_cpu != _cpu_expected(pre['cpu_architecture'], plan):
            raise RuntimeError('primary cycle release CPU readback mismatch')
        _checkpoint('cpu_readback')
        stage = 'post_observe'
        post_failures = _root_failures(kernel, uc, plan, runner, profile)
        if post_failures:
            raise RuntimeError('strong roots replaced during the transaction: '
                               + ','.join(post_failures[:8]))
        post = boundary_snapshot(runner, uc, plan, 'post_primary_cycle_release_before_guest')
        checks = boundary_checks(pre, post, plan)
        if not all(value for key, value in checks.items() if key != 'stable_components'):
            raise RuntimeError('primary cycle boundary invariant failed: ' + str(checks))
        if not checks['stable_fields_equal']:
            raise RuntimeError('primary cycle release touched a stable component')
        _checkpoint('post_observe')
        stage = 'record'
        record = _fit_record(plan, pre, post, checks, actual_cpu,
                             len(runner.release_transactions))
        if len(runner.release_transactions) >= HISTORY_CAPACITY:
            raise RuntimeError('primary cycle release evidence capacity exceeded')
        _checkpoint('record')
        runner.release_transactions.append(record)
        stage = 'linearization'
        final_cpu = architecture_snapshot(uc)
        if final_cpu != post['cpu_architecture']:
            raise RuntimeError('primary cycle post-record CPU changed')
        final_boundary = boundary_snapshot(runner, uc, plan, 'post_record_before_guest')
        if not owner_boot._boundary_equal(post, final_boundary):
            raise RuntimeError('primary cycle post-record boundary changed')
        if not _containers_intact(manager, runner, undo):
            raise RuntimeError('primary cycle post-record container identity changed')
        final_failures = _root_failures(kernel, uc, plan, runner, profile)
        if final_failures:
            raise RuntimeError('strong roots changed after the record append: '
                               + ','.join(final_failures[:8]))
        record['history']['linearization'].update({
            'post_record_boundary_verified': True, 'post_record_cpu_verified': True,
            'container_identities_verified': True, 'strong_roots_verified': True,
            'record_appended_before_verification_withdrawable': True})
        record['history']['final_readback'] = _final_readback(final_boundary, post, runner.count)
        _seal_record_size(record)
        if record_bytes(record) + OBSERVER_HEADROOM_BYTES >= MAX_RECORD_BYTES:
            raise RuntimeError('primary cycle record exceeds the 64KiB bound after the final '
                               f'readback (bytes={record_bytes(record)})')
        _checkpoint('post_record_linearization')
        _register_observer(runner, record, plan, uc)
        _checkpoint('observer_registered')
        return {'ok': True, 'kind': KIND, 'recorded': True, 'guest_resumed': False,
                'context_switched': False, 'selected_thread_id': owner_id,
                'history': record['history'], 'boundary_pre': pre, 'boundary_post': post,
                'boundary_checks': checks, 'record_bytes': record_bytes(record),
                'transaction_committed': True}
    except Exception as error:  # noqa: BLE001 - unified, CONTAINED rollback for every stage
        # The original error is bounded and preserved; every recovery step below is
        # individually contained so a second exception can never replace it and can
        # never be reported as a successful restore.
        bounded = bounded_error(error)
        rollback_errors = []
        model_restored, records_restored, containers_restored = False, False, False
        try:
            restore = owner_boot._restore_model(kernel, plan, runner, undo)
            model_restored = restore.get('model') is True
            records_restored = restore.get('records') is True
            containers_restored = restore.get('containers') is True
        except Exception as rollback_error:  # noqa: BLE001 - restoration cannot escape
            rollback_errors.append('restore_model=' + bounded_error(rollback_error))
        roots_restored, roots_error = False, None
        try:
            roots_restored, roots_error = _restore_roots(root_slots)
        except Exception as rollback_error:  # noqa: BLE001
            rollback_errors.append('restore_roots=' + bounded_error(rollback_error))
        if roots_error:
            rollback_errors.append('roots=' + bounded_error(roots_error))
        try:
            if bindings_before is None:
                _BINDINGS.pop(runner, None)
            else:
                _BINDINGS.setdefault(runner, [])[:] = bindings_before
        except Exception as rollback_error:  # noqa: BLE001 - registry restore is best effort
            rollback_errors.append('observer_registry=' + bounded_error(rollback_error))
        cpu_verified, cpu_state, cpu_attempted, cpu_error = False, 'restore_skipped', False, None
        try:
            cpu_verified, cpu_state, cpu_attempted, cpu_error = _restore_cpu(
                uc, manager, plan, recovery_context, pre)
        except Exception as rollback_error:  # noqa: BLE001 - CPU restore cannot escape
            rollback_errors.append('restore_cpu=' + bounded_error(rollback_error))
            cpu_state = 'restore_exception'
        if cpu_error:
            rollback_errors.append('cpu=' + bounded_error(cpu_error))
        recovery = None
        recovery_confirmed = False
        recovery_failures = []
        try:
            recovery = boundary_snapshot(runner, uc, plan, 'post_rollback_recovery')
            recovery_failures = _root_failures(kernel, uc, plan, runner, profile)
            recovery_confirmed = (owner_boot._recovery_confirmed(pre, recovery, cpu_attempted)
                                  and not recovery_failures)
        except Exception as boundary_error:  # noqa: BLE001 - verification failure is not a restore
            rollback_errors.append('recovery_boundary=' + bounded_error(boundary_error))
            recovery = None
            recovery_confirmed = False
        if recovery_failures:
            rollback_errors.append('recovery_roots=' + ','.join(recovery_failures[:8]))
        restored = bool(model_restored and records_restored and containers_restored
                        and roots_restored and cpu_verified and recovery_confirmed)
        return fail('primary_cycle_transaction_rolled_back' if restored
                    else 'primary_cycle_transaction_rollback_failed',
                    stage=stage, error=bounded, original_error=bounded, terminal=True,
                    rollback_error=_detail(rollback_errors),
                    restoration_confirmed=restored,
                    transaction_committed=False if restored else None,
                    model_restored=model_restored, records_restored=records_restored,
                    containers_restored=containers_restored, roots_restored=roots_restored,
                    cpu_restored=cpu_verified, cpu_state=cpu_state, cpu_error=cpu_error,
                    recovery_confirmed=recovery_confirmed,
                    recovery_roots_intact=not recovery_failures,
                    context_restore_attempted=cpu_attempted,
                    exclusive_monitor_clear_verified=False,
                    boundary_pre=pre, boundary_post_after_rollback=recovery)


def _seal_record_size(record):
    """Record the honest serialized size at commit (converges; value is a small int)."""
    linearization = record.get('history', {}).get('linearization')
    if not isinstance(linearization, dict):
        return None
    size = None
    for _ in range(4):
        measured = record_bytes(record)
        if size == measured:
            break
        size = measured
        linearization['record_serialized_bytes_before_observers'] = size
    linearization['record_cap_bytes'] = MAX_RECORD_BYTES
    linearization['observer_headroom_bytes'] = OBSERVER_HEADROOM_BYTES
    linearization['record_mode'] = record.get('history', {}).get('record_mode')
    return size
