"""Deferred stopped-engine transaction: ``fs:USER`` SetPriority (0x862).

This module implements ONE narrow command of the typed ``fs:USER`` service:
azahar ``fs_user.cpp:1106-1115`` ``SetPriority`` at the pinned commit
``01623d2fb707317410225c0eced82e3e0c84edc1``, and nothing else.  It is the
service-object counterpart of :mod:`fs_registration_boot` (which owns the
per-session 0x861 ``ClientSlot.program_id`` registration) and it REUSES that
reviewed transaction machinery instead of copying it:

  * the snapshot / strong-root / undo / full-CPU / exclusive-monitor / bounded
    error / readonly-contract helpers all live in ``fs_registration_boot`` and are
    called here unchanged (``_roots``/``_boundary``/``_undo_slots``/
    ``_restore_undo``/``_restore_cpu``/``_unchanged_since``/
    ``_recovery_matches``/``_record_bound_ok``/``_fail``/``_public_record``);
  * the READ-ONLY native witness is the SAME observer registry, driven by the
    second ALLOWLISTED pinned wrapper (``PRIORITY_WRAPPER_SPEC``, pc
    0x12C5F0..0x12C61F: 11 words + the ``0x08620040`` literal at 0x12C61C).  It
    keeps the accepted five roles and the same public observer schema, so the two
    wrappers can never be substituted for one another.

Flow (identical to the accepted deferred design):

1. ``request`` runs INSIDE the real SVC 0x32 hook and is READ-ONLY: it
   re-validates the exact 8-byte request, re-derives the typed plan from the live
   kernel graph, proves the live trap / TLS command buffer / guest-written mask /
   owned client session / pinned wrapper registers, freezes the strong roots and
   stops the engine.  No controller method mutates anything here.
2. ``apply_transition`` runs OUTSIDE ``emu_start``: it re-checks the frozen
   roots, re-derives the plan, calls the controller's ONE real ``apply`` (the
   shared service-object field ``None -> 0``), builds an INDEPENDENT expected post
   boundary from the frozen plan, writes and reads back the 8-byte reply
   ``[0x08620040, 0]`` (BYTE-IDENTICAL to the request), marks the kernel-written
   TLS bytes, sets ``R0 = 0`` / ``PC = svc + 4`` and charges each host counter
   exactly once.
3. Any failure after the pre boundary is rolled back exactly once and the
   verdict is ``transaction_committed=False`` only when the restore is CONFIRMED
   by fresh reads, otherwise ``None``.  These categories are TOOL ERRORS
   (``main()`` exit 2), never an accepted platform stop and never a fabricated
   Success Result.

NOT implemented (deliberately): GetPriority (0x863), any other priority value,
command 0x801, any SDK-version/caller-program-id requirement (the pinned handler
needs neither), thread/scheduler priority, archives/RomFS/file I/O and any
guest-visible Result code for another command.
"""
from __future__ import annotations

import contextlib
import copy

import fs_registration_boot as shared
import fs_service_3ds
import kernel_3ds
from unicorn import arm_const as arm
from unicorn.unicorn import UcError

KIND = 'fs_user_set_priority'
OPERATION = KIND
COMMAND_ID = fs_service_3ds.SET_PRIORITY
REQUEST_BYTES = fs_service_3ds.SET_PRIORITY_DECLARED_SPAN
REPLY_BYTES = fs_service_3ds.SET_PRIORITY_REPLY_BYTES
SPEC = shared.PRIORITY_WRAPPER_SPEC
RECORD_CAPACITY = shared.RECORD_CAPACITY
MAX_RECORD_BYTES = shared.MAX_RECORD_BYTES
OBSERVER_HEADROOM_BYTES = shared.OBSERVER_HEADROOM_BYTES
record_bytes = shared.record_bytes
bounded_error = shared.bounded_error
canonical_sha256 = shared.canonical_sha256
SVC32_RAW = shared.SVC32_RAW
BINDING_CAPACITY = shared.BINDING_CAPACITY


def _plan_type():
    return kernel_3ds.FsUserPriorityPlan


def is_priority_plan(kernel, plan) -> bool:
    """True only for the LIVE typed 0x862 plan of this kernel's shared backend."""
    return (kernel is not None and type(plan) is _plan_type()
            and plan.backend is kernel.fs_user_backend)


class _BackendContractError(Exception):
    """A replaceable controller violated its typed protocol (TOOL error)."""

    def __init__(self, reason: str, detail: str, error_text: str) -> None:
        super().__init__(reason)
        self.reason = reason
        self.detail = detail
        self.error_text = error_text


def _bounded_text(value, fallback: str) -> str:
    """Hostile-safe, JSON-400-byte bounded text for a business refusal."""
    try:
        text = value if isinstance(value, str) else str(value)
    except Exception:  # noqa: BLE001 - unprintable text is replaced, never raised
        return fs_service_3ds.record_bound.bounded_text(fallback)
    return fs_service_3ds.record_bound.bounded_text(
        text[:fs_service_3ds.HOSTILE_STR_CHAR_LIMIT])


def _validated_refusal(decision) -> tuple[str, str] | None:
    """Accept ONLY a well-typed business refusal; everything else is a host defect.

    A non-dict decision, a non-bool ``ok``, a missing/non-str refusal reason or a
    non-str ``detail`` (a hostile object whose ``str`` may raise) can NEVER be
    turned into a legitimate business refusal by truthiness or a default value.
    """
    if not isinstance(decision, dict):
        raise _BackendContractError(
            'fs_user_priority_backend_invalid_decision',
            'the priority controller returned no decision dict',
            'a priority decision must be a dict')
    ok = decision.get('ok')
    if type(ok) is not bool:
        raise _BackendContractError(
            'fs_user_priority_backend_invalid_decision',
            "a priority decision must carry a real bool 'ok'",
            "the priority decision's 'ok' is not a bool")
    if ok:
        return None
    reason = decision.get('reason')
    detail = decision.get('detail')
    if not isinstance(reason, str) or not reason:
        raise _BackendContractError(
            'fs_user_priority_backend_invalid_decision',
            'a priority refusal needs a non-empty string reason',
            'a priority refusal carried no string reason')
    if detail is not None and not isinstance(detail, str):
        raise _BackendContractError(
            'fs_user_priority_backend_invalid_decision',
            'a priority refusal detail must be a string (or absent)',
            'a priority refusal detail was not a string and is not trusted')
    return (_bounded_text(reason, 'fs_user_priority_controller_refused'),
            _bounded_text(detail if detail is not None else 'priority refused',
                          'priority refused'))


def _reply_payload() -> bytes:
    payload = b''.join((word & 0xFFFFFFFF).to_bytes(4, 'little')
                       for word in fs_service_3ds.SET_PRIORITY_REPLY_WIRE_WORDS)
    if len(payload) != REPLY_BYTES:
        raise RuntimeError('the pinned 0x862 reply is not 8 bytes')
    return payload


def _expected(pre: dict, plan) -> dict:
    """The INDEPENDENT expected post boundary (pure arithmetic on the pre read).

    The expected priority is the value FROZEN in the sealed plan when the typed
    plan was built (the validated request word, i.e. the pinned 0x862 value 0) -
    never the value the controller's ``apply`` returned and never a copy of the
    actual post read, so a controller that writes a different value (or skips the
    write) cannot make its own answer the expectation.
    """
    expected = copy.deepcopy(pre)
    priority = plan['plan'].expected_priority
    payload = _reply_payload()
    expected['cpu']['gpr']['r0'] = 0
    expected['cpu']['gpr']['pc'] = plan['next_pc']
    expected['priority'] = {'value': priority,
                            'writes': pre['priority']['writes'] + 1}
    expected['backend']['replies_sent'] = pre['backend']['replies_sent'] + 1
    expected['backend']['rpc_received'] = pre['backend']['rpc_received'] + 1
    expected['kernel_sync']['answered'] = pre['kernel_sync']['answered'] + 1
    expected['session']['replies_sent'] = pre['session']['replies_sent'] + 1
    expected['server']['requests_serviced'] = pre['server']['requests_serviced'] + 1
    base = pre['tls']['slot_base']
    raw = pre['tls']['slots'].get(str(base))
    if raw is None:
        raise RuntimeError('the primary TLS slot was not readable at the pre boundary')
    slot = bytearray(bytes.fromhex(raw))
    offset = plan['address'] - base
    if not 0 <= offset <= len(slot) - REPLY_BYTES:
        raise RuntimeError('the reply address is outside the primary TLS slot')
    slot[offset:offset + REPLY_BYTES] = payload
    expected['tls']['slots'][str(base)] = bytes(slot).hex()
    cmd = bytearray(bytes.fromhex(pre['tls']['cmd_buffer_hex']))
    command_offset = plan['address'] - base - kernel_3ds.IPC_COMMAND_BUFFER_OFFSET
    if not 0 <= command_offset <= len(cmd) - REPLY_BYTES:
        raise RuntimeError('the reply address is outside the TLS command buffer')
    cmd[command_offset:command_offset + REPLY_BYTES] = payload
    expected['tls']['cmd_buffer_hex'] = bytes(cmd).hex()
    return expected


def _record(plan, applied: dict, pre: dict, post: dict, checks: dict,
            receipt: dict) -> dict:
    """The standard, bounded record of one committed 0x862 SetPriority."""
    return {
        'kind': KIND,
        'command': {
            'id': hex(COMMAND_ID), 'header': hex(plan['plan'].header),
            'expected_priority': plan['plan'].expected_priority,
            'request_hex': plan['request_bytes'].hex(),
            'declared_span_bytes': REQUEST_BYTES,
            'request_sha256': shared._sha(plan['request_bytes']),
            'request_equals_reply_bytes': True,
        },
        'service_state': {
            'priority_before': pre['priority']['value'],
            'priority_after': post['priority']['value'],
            'priority_after_is_the_sealed_expectation': (
                post['priority']['value'] == plan['plan'].expected_priority),
            'host_writes': applied.get('host_writes'),
            'controller_readback': applied.get('readback'),
            'shared_service_object_state': True,
            'not_a_thread_priority': True,
            'not_a_client_slot_field': True,
            'source_initial_is_unknown': True,
            'source_sentinel_adopted': False,
            'getter_implemented': False,
        },
        'reply': {
            'address': hex(plan['address']),
            'wire_words': [hex(word) for word
                           in fs_service_3ds.SET_PRIORITY_REPLY_WIRE_WORDS],
            'payload_hex': _reply_payload().hex(), 'byte_length': REPLY_BYTES,
            'written_and_readback_verified': True,
            'request_equals_reply_bytes': True,
            'kernel_write_receipt': receipt,
            'write_proven_by': ('uc.mem_write + readback + the appended '
                                'kernel-write ledger entry + the independent model '
                                'delta; NOT by a byte difference, which is impossible '
                                'because the reply equals the request'),
        },
        'unchanged': {
            'sdk_program_id': [pre['process']['program_id'],
                               post['process']['program_id']],
            'program_id_bindings': [pre['backend']['program_id_bindings'],
                                    post['backend']['program_id_bindings']],
            'typed_session_refs_compared': len(pre['refs']),
            'tls_slots_compared': len(pre['tls']['slots']),
            'filesystem_ready': False,
            'initialized_set': False,
        },
        'counters': {
            'backend': {key: [pre['backend'][key], post['backend'][key]]
                        for key in ('rpc_received', 'replies_sent')},
            'priority_writes': [pre['priority']['writes'],
                                post['priority']['writes']],
            'kernel_sync': {key: [pre['kernel_sync'][key], post['kernel_sync'][key]]
                            for key in ('answered', 'refused')},
            'session': {key: [pre['session'][key], post['session'][key]]
                        for key in ('requests_seen', 'replies_sent')},
            'server': {key: [pre['server'][key], post['server'][key]]
                       for key in ('requests_serviced',)},
            'requests_seen_charged_by_the_runner_only': True,
        },
        'boundary': {
            'pre_sha256': canonical_sha256(pre),
            'post_sha256': canonical_sha256(post),
            'post_is_expected': checks['post_is_expected'],
            'cpu_exact': checks['cpu_exact'],
            'full_tls_page_bytes_verified': checks['full_tls_page_bytes_verified'],
            'tls_page_sha256': canonical_sha256(pre['tls']['slots']),
            'cmd_buffer_sha256': canonical_sha256(pre['tls']['cmd_buffer_hex']),
            'handles_transport_srv_changed': False,
            'cpu_other_registers_unchanged': True,
            'full_gp_cpsr_spsr_preserved': True,
        },
        'native_spec': SPEC.as_record(),
        'source': fs_service_3ds.SET_PRIORITY_SOURCE,
    }


def request(runner, uc, pc, raw, mode, size, rec, answer, session) -> None:
    """Read-only hook proof for one 0x862 request; then stop the engine."""
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None or kernel.handles is None:
        shared._fail(runner, pc, raw, rec, 'fs_user_priority_missing_kernel')
        return
    plan = getattr(answer, 'fs_user_priority', None)
    if plan is None:
        shared._fail(runner, pc, raw, rec, 'fs_user_priority_missing_plan')
        return
    if type(plan) is not _plan_type() or plan.backend is not kernel.fs_user_backend:
        shared._fail(runner, pc, raw, rec, 'fs_user_priority_plan_not_typed')
        return
    if (getattr(kernel, 'fs_user_priority_policy', 'none') == 'none'
            or plan.session is not session
            or plan.server_session is not session.server_session
            or plan.controller is not kernel.fs_user_backend.priority_controller):
        shared._fail(runner, pc, raw, rec, 'fs_user_priority_plan_mismatch')
        return
    checked = fs_service_3ds.validate_set_priority(plan.snapshot)
    if (not checked['ok'] or checked['address'] != plan.address
            or checked['words'] != plan.words
            or checked['priority'] != plan.expected_priority):
        shared._fail(runner, pc, raw, rec,
                     checked.get('reason') or 'fs_user_priority_plan_changed')
        return
    rebuilt = kernel.prepare_fs_user_priority(session, plan.snapshot)
    if (not rebuilt['ok'] or rebuilt['plan'].address != plan.address
            or rebuilt['plan'].ref is not plan.ref
            or rebuilt['plan'].controller is not plan.controller
            or rebuilt['plan'].expected_priority != plan.expected_priority
            or rebuilt['plan'].request_bytes != plan.request_bytes):
        shared._fail(runner, pc, raw, rec, 'fs_user_priority_plan_stale')
        return
    ts = kernel.thread_state
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != pc
                or bytes(uc.mem_read(pc, 4)) != raw
                or bytes(raw) != SVC32_RAW):
            shared._fail(runner, pc, raw, rec, 'fs_user_priority_invalid_live_trap')
            return
        if uc.reg_read(arm.UC_ARM_REG_R0) != session.handle:
            shared._fail(runner, pc, raw, rec,
                         'fs_user_priority_session_handle_mismatch')
            return
        if uc.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
            shared._fail(runner, pc, raw, rec, 'fs_user_priority_current_tls_mismatch')
            return
        # The pinned wrapper itself: `str r2,[r4,#0x80]!` leaves r4 = TLS+0x80,
        # `str r1,[r4,#4]` leaves r1 = the priority value and `ldr r0,[r0]` leaves
        # r0 = the session handle.  These are READ-ONLY register observations of
        # the real trap scene, never a fabricated second write.
        if uc.reg_read(arm.UC_ARM_REG_R4) != ts.slot_base + kernel_3ds.IPC_COMMAND_BUFFER_OFFSET:
            shared._fail(runner, pc, raw, rec,
                         'fs_user_priority_wrapper_r4_not_the_command_buffer')
            return
        if uc.reg_read(arm.UC_ARM_REG_R1) != plan.expected_priority:
            shared._fail(runner, pc, raw, rec,
                         'fs_user_priority_wrapper_value_not_the_sealed_expectation')
            return
        request_bytes = bytes(uc.mem_read(plan.address, REQUEST_BYTES))
        next_raw = bytes(uc.mem_read(pc + size, 8))
    except UcError as error:
        shared._fail(runner, pc, raw, rec,
                     'fs_user_priority_live_scene_unreadable',
                     error=bounded_error(error))
        return
    expected = b''.join(int(word).to_bytes(4, 'little') for word in plan.words)
    if request_bytes != expected or request_bytes != plan.request_bytes:
        shared._fail(runner, pc, raw, rec, 'fs_user_priority_request_bytes_changed')
        return
    offset = plan.address - ts.slot_base
    if [ts.initialized[offset + index]
            for index in range(REQUEST_BYTES)] != [1] * REQUEST_BYTES:
        shared._fail(runner, pc, raw, rec,
                     'fs_user_priority_request_not_fully_guest_known')
        return
    pending = {
        'kind': KIND, 'operation': OPERATION, 'endpoint': None,
        'kernel': kernel, 'runner': runner, 'uc': uc,
        'manager': kernel.thread_manager, 'primary': ts, 'handles': kernel.handles,
        'process_identity': kernel.process_identity,
        'srv_service': kernel.srv_service(),
        'entry': plan.entry, 'backend': plan.backend, 'ref': plan.ref,
        'registration': getattr(plan.backend, 'registration_backend', None),
        'controller': plan.controller,
        'session': session, 'server_session': session.server_session,
        'address': plan.address, 'plan': plan, 'spec': SPEC,
        'request_bytes': request_bytes, 'next_raw': next_raw,
        'trap_pc': pc, 'trap_raw': raw, 'trap_mode': mode, 'trap_size': size,
        'next_pc': pc + size, 'rec': rec, 'traced': True,
    }
    rec['registers_before'] = {name: uc.reg_read(rid) for name, rid in (
        ('r0', arm.UC_ARM_REG_R0), ('r1', arm.UC_ARM_REG_R1),
        ('r2', arm.UC_ARM_REG_R2), ('r3', arm.UC_ARM_REG_R3),
        ('r4', arm.UC_ARM_REG_R4), ('r5', arm.UC_ARM_REG_R5),
        ('r6', arm.UC_ARM_REG_R6), ('lr', arm.UC_ARM_REG_LR),
        ('sp', arm.UC_ARM_REG_SP))}
    rec['trap'] = {'pc': pc, 'raw_hex': raw.hex(),
                   'next_raw_hex': next_raw.hex(), 'mode': mode, 'size': size}
    pending['frozen_lr'] = uc.reg_read(arm.UC_ARM_REG_LR)
    pending['frozen_sp'] = uc.reg_read(arm.UC_ARM_REG_SP)
    rec['request'] = {'address': hex(plan.address), 'raw_hex': request_bytes.hex(),
                      'fully_guest_known': True,
                      'words': [hex(word) for word in plan.words],
                      'priority': plan.expected_priority,
                      'expected_priority_is_u32_zero': (
                          plan.expected_priority == fs_service_3ds.SET_PRIORITY_ZERO),
                      'request_equals_reply_bytes': True,
                      'declared_span_bytes': REQUEST_BYTES}
    try:
        pending['roots'] = shared._roots(kernel, runner, uc, pending)
    except Exception as error:  # noqa: BLE001 - unfreezable roots are a refusal
        shared._fail(runner, pc, raw, rec, 'fs_user_priority_roots_unreadable',
                     error=bounded_error(error))
        return
    runner._pending_fs_user_priority = pending
    rec['deferred'] = {'engine_stopped_in_hook': True,
                       'controller_method_called_in_hook': 'prepare_only',
                       'controller_mutated_in_hook': False,
                       'service_state_written_in_hook': False,
                       'guest_bytes_written': False}
    uc.emu_stop()


def apply_transition(runner, uc, pending=None) -> dict:
    """Stopped-engine transaction: exactly one 0x862 SetPriority."""
    pending = pending if pending is not None else getattr(
        runner, '_pending_fs_user_priority', None)
    if not isinstance(pending, dict) or pending.get('uc') is not uc:
        return {'ok': False, 'reason': 'invalid_fs_user_priority_pending_plan',
                'transaction_committed': False, 'terminal': True}
    kernel = pending['kernel']
    plan = dict(pending)

    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND,
                'guest_resumed': False, 'terminal': True, **extra}

    # The ORIGINAL SVC request record of this deferred operation.  Its
    # ``reply_sent`` must describe the REAL reply state of this outcome: True for
    # a confirmed commit, False only for a fully verified rollback/pure refusal,
    # and None when a written reply's rollback could not be confirmed.
    rec = pending.get('rec') if isinstance(pending.get('rec'), dict) else None

    def report_reply(value, state=None) -> None:
        if rec is None:
            return
        rec['reply_sent'] = value
        if state is None:
            rec.pop('reply_state', None)
        else:
            rec['reply_state'] = state

    backend = pending['backend']
    if (kernel is not runner.kernel
            or pending['manager'] is not kernel.thread_manager
            or pending['primary'] is not kernel.thread_state
            or pending['handles'] is not kernel.handles
            or pending.get('ref') is not shared._ref_of(backend,
                                                        pending['server_session'])
            or pending.get('controller') is not getattr(backend,
                                                        'priority_controller', None)
            or getattr(kernel, 'fs_user_priority_policy', 'none') == 'none'):
        return fail('stale_fs_user_priority_transaction_plan',
                    transaction_committed=False)
    try:
        live = shared._roots(kernel, runner, uc, plan)
        stale = shared._mismatches(pending['roots'], live)
    except Exception as error:  # noqa: BLE001 - unreadable roots cannot be attested
        return fail('fs_user_priority_roots_unreadable', transaction_committed=False,
                    error=bounded_error(error))
    if stale:
        return fail('stale_fs_user_priority_transaction_plan',
                    transaction_committed=False, binding_failures=stale[:8])
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != plan['trap_pc']
                or bytes(uc.mem_read(plan['trap_pc'], 4)) != plan['trap_raw']
                or bytes(uc.mem_read(plan['address'], REQUEST_BYTES))
                != plan['request_bytes']):
            return fail('invalid_fs_user_priority_live_trap',
                        transaction_committed=False)
    except Exception as error:  # noqa: BLE001
        return fail('invalid_fs_user_priority_live_trap',
                    transaction_committed=False, error=bounded_error(error))
    rebuilt = kernel.prepare_fs_user_priority(plan['session'], plan['plan'].snapshot)
    if (not rebuilt['ok'] or rebuilt['plan'].address != plan['address']
            or rebuilt['plan'].ref is not plan['ref']
            or rebuilt['plan'].controller is not plan['controller']
            or rebuilt['plan'].expected_priority != plan['plan'].expected_priority
            or rebuilt['plan'].request_bytes != plan['request_bytes']):
        return fail('stale_fs_user_priority_transaction_plan',
                    transaction_committed=False)
    # The shared service value this transaction starts from is the FROZEN one: it
    # must be the explicit unknown None (first SetPriority) or the one REAL u32
    # zero this round can write.  A ``bool`` (``False`` == 0 in Python) is NOT a
    # legal u32 and neither is a bool host counter: no truthiness/equality coercion
    # may turn an invalid initial state into a committed success.
    frozen_priority = pending['roots']['values'].get('priority')
    if not (frozen_priority is None
            or (type(frozen_priority) is int
                and frozen_priority == fs_service_3ds.SET_PRIORITY_ZERO)):
        return fail('fs_user_priority_state_invalid',
                    transaction_committed=False, restoration_confirmed=True,
                    priority_type=type(frozen_priority).__name__,
                    detail=('the shared FS service priority is neither the explicit '
                            'unknown None nor a real u32 zero; nothing is written'))
    frozen_writes = pending['roots']['values'].get('priority_writes')
    if type(frozen_writes) is not int or frozen_writes < 0:
        return fail('fs_user_priority_state_invalid',
                    transaction_committed=False, restoration_confirmed=True,
                    counter_type=type(frozen_writes).__name__,
                    detail=('the shared FS service write counter is not a real '
                            'non-negative int; nothing is written'))
    try:
        pre = shared._boundary(kernel, uc, plan)
    except Exception as error:  # noqa: BLE001 - an unreadable pre boundary is a refusal
        return fail('fs_user_priority_recovery_capture_failed',
                    transaction_committed=False, restoration_confirmed=False,
                    error=bounded_error(error))
    try:
        recovery_context = uc.context_save()
        if not isinstance(recovery_context, shared.UcContext):
            raise TypeError('invalid recovery context')
    except Exception as error:  # noqa: BLE001 - nothing has been written yet
        return fail('fs_user_priority_recovery_capture_failed',
                    transaction_committed=False, restoration_confirmed=False,
                    error=bounded_error(error))
    try:
        if shared._cpu(uc) != pre['cpu']:
            raise RuntimeError('live CPU changed during recovery capture')
        undo = shared._undo_slots(
            kernel, uc, plan, provider=plan['controller'],
            inactive=(getattr(backend, 'registration_backend', None),))
    except Exception as error:  # noqa: BLE001 - no reliable recovery state exists
        return fail('fs_user_priority_recovery_capture_failed',
                    transaction_committed=None, restoration_confirmed=False,
                    error=bounded_error(error),
                    detail=('the recovery state itself could not be captured, so no '
                            'transaction is claimed to be not-committed'))
    records = getattr(runner, 'fs_user_priority_records', None)
    if not isinstance(records, list) or len(records) >= RECORD_CAPACITY:
        return fail('fs_user_priority_evidence_capacity', transaction_committed=False)
    records_before = list(records)
    reply_before = None
    reply_written = False
    receipt: dict = {}
    internal_error = False
    error_text = None
    stage = 'prepare'
    refusal_pure = False
    try:
        # The sealed expectation is a static plan fact: validate it BEFORE any
        # replaceable method runs (a tampered ``False`` is not the u32 zero).
        expected_priority = plan['plan'].expected_priority
        if (type(expected_priority) is not int
                or expected_priority != fs_service_3ds.SET_PRIORITY_ZERO):
            raise shared._ControlledRefusal(
                'fs_user_priority_value_unsupported',
                'the sealed expectation is not the accepted u32 zero; nothing is written')
        # ---- the replaceable controller protocol, INSIDE the protected region ----
        # The engine has already stopped and the full CPU/graph/TLS recovery
        # baseline (``pre`` + recovery context + ``undo``) exists above, so every
        # method below may be exercised even by a hostile controller: a refusal
        # is declared only after a fresh unchanged proof, and any real mutation is
        # rolled back by the ONE contained recovery path.
        available = plan['controller'].available()
        if type(available) is not bool:
            raise _BackendContractError(
                'fs_user_priority_backend_invalid_decision',
                "the priority controller's available() did not return a bool",
                'available() returned a non-bool value')
        if not available:
            raise shared._ControlledRefusal(
                'fs_user_priority_backend_unavailable',
                'the injected priority controller is not available; no reply and no '
                'service state write')
        supported = plan['controller'].supports(plan['plan'].command_id)
        if type(supported) is not bool:
            raise _BackendContractError(
                'fs_user_priority_backend_invalid_decision',
                "the priority controller's supports() did not return a bool",
                'supports() returned a non-bool value')
        if not supported:
            raise shared._ControlledRefusal(
                'fs_user_priority_backend_unimplemented',
                'the injected priority controller implements no 0x862 SetPriority; '
                'no reply and no service state write')
        decision = plan['controller'].prepare(plan['plan'])
        refusal = _validated_refusal(decision)
        if refusal is not None:
            raise shared._ControlledRefusal(*refusal)
        expected = _expected(pre, plan)
        stage = 'apply'
        applied = plan['controller'].apply(plan['plan'])
        if (not isinstance(applied, dict) or type(applied.get('ok')) is not bool
                or applied.get('ok') is not True):
            raise _BackendContractError(
                'fs_user_priority_backend_contract_violation',
                'the priority controller did not return a successful apply receipt',
                'apply() returned no ok=True dict')
        written = applied.get('written')
        readback = applied.get('readback')
        previous = applied.get('previous')
        host_writes = applied.get('host_writes')
        before_priority = pre['priority']['value']
        if before_priority is None:
            if previous is not None:
                raise _BackendContractError(
                    'fs_user_priority_backend_contract_violation',
                    'the apply receipt started from a value the prepare step changed',
                    'apply() reported a non-None previous value for an unknown field')
        elif type(previous) is not int or previous != before_priority:
            raise _BackendContractError(
                'fs_user_priority_backend_contract_violation',
                'the apply receipt did not start from the frozen service value',
                'apply() reported a previous value that is not the frozen field')
        if type(written) is not int or written != expected_priority:
            raise _BackendContractError(
                'fs_user_priority_backend_contract_violation',
                'the applied write receipt is not the sealed u32 int',
                'the written receipt was not the sealed u32 int')
        if type(readback) is not int or readback != expected_priority:
            raise _BackendContractError(
                'fs_user_priority_backend_contract_violation',
                'the applied readback receipt is not the sealed u32 int',
                'the readback receipt was not the sealed u32 int')
        if type(host_writes) is not int or host_writes != 1:
            raise _BackendContractError(
                'fs_user_priority_backend_contract_violation',
                'the host_write receipt is not the ONE real int write',
                'the host_write receipt was not the int 1')
        if (type(backend.fs_user_priority) is not int
                or backend.fs_user_priority != expected_priority):
            raise _BackendContractError(
                'fs_user_priority_backend_contract_violation',
                'the ACTUAL shared service field is not the sealed u32 int',
                'the actual owner field was not the sealed u32 int')
        verified_receipt = {'ok': True, 'written': written,
                            'readback': readback, 'host_writes': host_writes}
        reply_before = bytes(uc.mem_read(plan['address'], REQUEST_BYTES))
        if reply_before != plan['request_bytes']:
            raise RuntimeError('request bytes changed between pre and apply')
        payload = _reply_payload()
        uc.mem_write(plan['address'], payload)
        if bytes(uc.mem_read(plan['address'], REPLY_BYTES)) != payload:
            raise RuntimeError('8-byte reply readback mismatch')
        reply_written = True
        newly_marked = plan['primary'].record_kernel_write(
            plan['address'], REPLY_BYTES,
            'fs:USER SetPriority (0x862) 8B [0x08620040, Result0] reply '
            '(byte-identical to the request)', plan['trap_pc'])
        receipt = {'address': hex(plan['address']), 'size': REPLY_BYTES,
                   'newly_marked_bytes': newly_marked,
                   'reason': 'fs:USER SetPriority (0x862) 8B reply',
                   'appended_entries': 1,
                   'request_equals_reply_bytes': True}
        plan['controller'].record_completion()
        backend.rpc_received += 1
        backend.replies_sent += 1
        plan['session'].replies_sent += 1
        plan['server_session'].requests_serviced += 1
        kernel.sync_requests_answered += 1
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, plan['next_pc'])
        stage = 'post_observe'
        if shared._cpu(uc) != expected['cpu']:
            raise RuntimeError('0x862 return CPU readback mismatch')
        after_stale = shared._mismatches(
            pending['roots'], shared._roots(kernel, runner, uc, plan),
            ignore=('masks_sha', 'priority', 'priority_writes'))
        if after_stale:
            raise RuntimeError('strong roots replaced during the transaction: '
                               + ','.join(after_stale[:8]))
        post = shared._boundary(kernel, uc, plan)
        checks = {'post_is_expected': False,
                  'cpu_exact': post['cpu'] == expected['cpu'],
                  'tls_reply_write_exact': False,
                  'full_tls_page_bytes_verified': False,
                  'differing_parts': []}
        differing = [key for key in pre if not shared._part_matches(key, post, expected)]
        checks['differing_parts'] = differing
        if not differing and checks['cpu_exact']:
            checks['tls_reply_write_exact'] = shared._kernel_write_exact(pre, post, plan)
            checks['full_tls_page_bytes_verified'] = True
            checks['post_is_expected'] = checks['tls_reply_write_exact']
        if not checks['post_is_expected']:
            raise RuntimeError('fs:USER SetPriority boundary delta mismatch: '
                               + (','.join(differing) if differing
                                  else 'tls_kernel_write_history_not_exact'))
        record = _record(plan, verified_receipt, pre, post, checks, receipt)
        if not shared._record_bound_ok(record):
            raise RuntimeError('fs:USER priority record exceeds the 64KiB bound '
                               f'(bytes={record_bytes(record)})')
        stage = 'append'
        records.append(record)
        final = shared._boundary(kernel, uc, plan)
        if final != post or shared._cpu(uc) != post['cpu']:
            raise RuntimeError('fs:USER priority boundary changed after the append')
        final_roots = shared._mismatches(
            pending['roots'], shared._roots(kernel, runner, uc, plan),
            ignore=('masks_sha', 'priority', 'priority_writes'))
        if final_roots:
            raise RuntimeError('strong roots changed after the record append: '
                               + ','.join(final_roots[:8]))
        record['linearization'] = {
            'post_record_boundary_verified': True,
            'post_record_cpu_verified': True,
            'strong_roots_verified': True,
            'record_appended_before_verification': True,
            'final_equals_post': True, 'fresh_read_after_append': True,
            'guest_instructions_after_append': 0,
            'boundary_final_sha256': canonical_sha256(final),
            'boundary_post_sha256': canonical_sha256(post),
            'record_bytes': None,
        }
        if not shared._record_bound_ok(record, ('linearization', 'record_bytes')):
            raise RuntimeError('fs:USER priority record exceeds the 64KiB bound '
                               'after the final readback')
        try:
            shared._register_observer(runner, uc, record, plan, SPEC)
        except Exception as error:  # noqa: BLE001 - POST-COMMIT: never roll back
            # The record is COMMITTED (the write and the reply really happened) but
            # the native witness never started: say so on the record itself, but
            # only after a prospective budget check, and re-seal BOTH mirrors from
            # the FINAL JSON bytes so the committed record never carries a stale
            # byte count.
            recorded = shared._postcommit_mutate(
                record, lambda target: target.update({
                    'native_execution_witness': 'incomplete',
                    'observer_truncated': True}))
            report_reply(True)
            return fail('fs_user_priority_postcommit_observation_failed',
                        stage='post_commit_observer', transaction_committed=True,
                        guest_resumed=True, native_witness='incomplete',
                        reply_sent=True,
                        metadata_recorded=recorded,
                        record_bound_ok=shared._record_bound_ok(record),
                        detail=('the ONE shared FS-service priority write and the 8B '
                                'reply are committed; the native witness could not be '
                                'started, so the run stops instead of claiming it'),
                        error=bounded_error(error),
                        record_sha256=canonical_sha256(record))
        if not shared._seal_record(record):
            # The observer metadata started; if its growth cannot be sealed inside
            # the 64KiB bound the run stops honestly (never a stale byte count).
            report_reply(True)
            return fail('fs_user_priority_postcommit_observation_failed',
                        stage='post_commit_observer', transaction_committed=True,
                        guest_resumed=True, reply_sent=True,
                        native_witness='observer_started_record_over_budget',
                        metadata_recorded=False, record_bound_ok=False,
                        detail=('the native witness started but the committed record '
                                'cannot be re-sealed inside the 64KiB bound; the run '
                                'stops instead of reporting a stale byte count'),
                        error=None, record_sha256=canonical_sha256(record))
        report_reply(True)
        return {'ok': True, 'kind': KIND, 'recorded': True, 'guest_resumed': False,
                'history': record, 'transaction_committed': True,
                'reply_sent': True,
                'record_bytes': record['serialized_bytes']}
    except _BackendContractError as violation:
        original = violation.reason
        detail = violation.detail
        internal_error = True
        error_text = violation.error_text
    except shared._ControlledRefusal as refusal:
        original = refusal.reason
        detail = refusal.detail
        refusal_pure = stage == 'prepare'
    except Exception as error:  # noqa: BLE001 - one CONTAINED rollback for every stage
        original = 'fs_user_priority_backend_error'
        detail = ('the deferred fs:USER SetPriority transaction failed and was '
                  'rolled back')
        internal_error = True
        error_text = bounded_error(error)
    unchanged_detail: dict = {}
    if refusal_pure:
        unchanged, detail_out = shared._unchanged_since(kernel, runner, uc, plan,
                                                        undo, pre)
        unchanged_detail = dict(detail_out)
        if unchanged:
            report_reply(False)
            return fail(original, stage=stage, original_error=original, detail=detail,
                        transaction_committed=False, restoration_confirmed=True,
                        reply_sent=False,
                        restoration='verified_unchanged_no_restore_needed',
                        provider_restore_calls=0, resolver_restore_calls=0,
                        **unchanged_detail)
    rollback = shared._restore_undo(undo)
    reply_restored = True
    try:
        if reply_before is not None:
            uc.mem_write(plan['address'], reply_before[:REPLY_BYTES])
            reply_restored = (bytes(uc.mem_read(plan['address'], REPLY_BYTES))
                              == reply_before[:REPLY_BYTES])
    except Exception:  # noqa: BLE001
        reply_restored = False
    cpu_restored, cpu_state, monitor = shared._restore_cpu(
        uc, recovery_context, pre['cpu'], kernel.thread_manager, kernel.thread_state,
        graph_recovery_attempted=True, pre_monitor=pre.get('exclusive'))
    with contextlib.suppress(Exception):
        records[:] = records_before
    try:
        recovery = shared._boundary(kernel, uc, plan)
        recovery_confirmed = shared._recovery_matches(recovery, pre, monitor) and cpu_restored
    except Exception:  # noqa: BLE001 - an unreadable recovery is not a confirmation
        recovery, recovery_confirmed = None, False
    provider_restored = (rollback['provider'] is True
                         and rollback['provider_record'] is True)
    resolver_restored = (undo['resolver'][0] is None
                         or (rollback['resolver'] is True
                             and rollback['resolver_record'] is True))
    restored = bool(rollback['attrs'] and rollback['containers'] and rollback['masks']
                    and rollback['tls'] and rollback['monitor'] and reply_restored
                    and cpu_restored and recovery_confirmed and provider_restored
                    and resolver_restored and rollback['inactive'])
    # Reply tri-state: a verified rollback really removed the reply (False); an
    # unconfirmed rollback of a WRITTEN reply is unknown (None), never False; a
    # failure before the reply was written is honestly False either way.
    if restored:
        reply_final, reply_state = False, None
    elif reply_written:
        reply_final, reply_state = None, 'unknown_after_unconfirmed_rollback'
    else:
        reply_final, reply_state = False, None
    report_reply(reply_final, reply_state)
    return fail('fs_user_priority_transaction_rolled_back' if restored
                else 'fs_user_priority_transaction_rollback_failed',
                stage=stage, original_error=original, detail=detail,
                internal_error=internal_error, error=error_text,
                transaction_committed=False if restored else None,
                restoration_confirmed=restored, reply_sent=reply_final,
                counters_restored=rollback['attrs'],
                containers_restored=rollback['containers'],
                masks_restored=rollback['masks'], tls_bytes_restored=rollback['tls'],
                monitor_restored=rollback['monitor'],
                reply_bytes_restored=reply_restored,
                cpu_restored=cpu_restored, cpu_state=cpu_state, monitor=monitor,
                provider_restored=rollback['provider'],
                provider_record_restored=rollback['provider_record'],
                resolver_restored=rollback['resolver'],
                provider_restore_calls=rollback['provider_restore_calls'],
                resolver_restore_calls=rollback['resolver_restore_calls'],
                inactive_providers_restored=rollback['inactive'],
                inactive_restore_calls=rollback['inactive_restore_calls'],
                recovery_confirmed=recovery_confirmed,
                recovery_errors=rollback['errors'][:8],
                capture_errors=undo['errors'][:8],
                refusal_unchanged=unchanged_detail,
                boundary_pre_sha256=canonical_sha256(pre),
                boundary_recovery_sha256=(canonical_sha256(recovery)
                                          if recovery is not None else None))


def observe(runner, uc, pc, size) -> None:
    """Per-code-hook READ-ONLY witness (the SAME registry/dispatch as 0x861)."""
    shared.observe(runner, uc, pc, size)


def finalize(runner) -> None:
    """A run that stops before the follow hook must NOT claim a native witness."""
    shared.finalize(runner)


def record(runner) -> dict | None:
    """The bounded 0x862 transaction history of this run (or None)."""
    records = getattr(runner, 'fs_user_priority_records', None)
    if not records:
        return None
    backend = runner.kernel.fs_user_backend if runner.kernel is not None else None
    return {
        'kind': 'fs_user_service_priority',
        'profile': getattr(getattr(runner, 'kernel', None),
                           'fs_user_priority_policy', 'none'),
        'priority_backend': (None if backend is None else
                             fs_service_3ds.priority_record(
                                 backend.priority_controller)),
        'service_priority': (None if backend is None else
                             backend.fs_user_priority),
        'priority_writes': (None if backend is None else backend.priority_writes),
        'transactions': [copy.deepcopy(item) for item in records],
        'transaction_count': len(records),
        'capacity': RECORD_CAPACITY,
        'source': fs_service_3ds.SET_PRIORITY_SOURCE,
        'note': ('one record per committed 0x862 SetPriority of the exact u32 zero; '
                 'the value lives on the ONE shared FS service object (never a '
                 'ClientSlot, thread or archive priority) and GetPriority 0x863 is '
                 'NOT implemented'),
    }
