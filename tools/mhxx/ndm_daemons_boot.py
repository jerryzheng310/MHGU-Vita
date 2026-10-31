"""Deferred (stopped-engine) transaction for the ONE host-state-only NDM command.

Flow (the accepted ndm:u lifecycle pattern, applied to a business command):

1. ``request`` runs INSIDE the real SVC 0x32 hook and is READ-ONLY: it proves the
   live trap/session/endpoint scene, the exact 8 guest-written request bytes
   ``[0x00140040, 0xF]`` and the real continuation bytes after the svc, freezes
   the private strong roots and the full ``pre`` boundary, then calls
   ``uc.emu_stop()``.  No daemon field, reply byte or counter is touched here.
   The receive fact (``session.requests_seen``) was already charged by the
   runner's request reader and is NOT charged again.
2. ``apply_transition`` runs OUTSIDE ``emu_start`` and re-validates the staged
   plan against the LIVE objects (identity ``is`` checks and frozen values),
   freezes an independent ``pre`` boundary, takes the opaque UC recovery context
   and the model/root undo tables, then performs the source action exactly once:
   the controller's REAL state assignment (``default_daemon_mask`` and
   ``daemon_mask`` -> 0xF, the four ``daemon_status`` -> ``Idle`` = 1, application
   counter + 1), the real 8-byte reply ``[0x00140040, 0]`` with a fresh readback,
   the kernel-written TLS provenance of those 8 bytes, ``R0 = 0`` /
   ``PC = svc + 4`` and the completion counters exactly once.
3. Every failure after the ``pre`` boundary is rolled back completely (daemon
   state/counters, model counters, TLS masks and write history, the 8 reply
   bytes, CPU/CP15) and CONTAINED: the original error is bounded and never
   replaced, ``context_restore`` runs in a ``finally``, the recovery boundary is
   re-read, and the verdict is ``transaction_committed = False`` only when that
   restore is confirmed -- otherwise ``None`` (unknown).  No rollback is invented
   after a post-commit observer failure.
4. On success ONE bounded record (<= 8 live, < 64KiB) is appended after the
   commit with a fresh post-record readback, then the strong native observer is
   published for the REAL continuation ``0x12CAF0..0x12CAFC`` (``and`` / ``cmp`` /
   ``ldrge reply word 1`` / ``pop``) read-only from the pinned image.

**Host-state-only**: no daemon process, socket, network or hardware daemon state
is involved.  See :mod:`ndm_daemons_3ds`.
"""
from __future__ import annotations

import copy
import struct
from typing import cast
from weakref import WeakKeyDictionary

import handle_boot
import ndm_daemons_3ds
import ndm_service_3ds
import ndm_service_boot as svc_boot
import service_handles_3ds

# The Unicorn types this module needs are the SAME objects the accepted ndm:u
# transaction already imports; re-using them keeps this module's import block
# purely local (one ordering under every isort source-root configuration).
arm = svc_boot.arm
UcContext = svc_boot.UcContext
UcError = svc_boot.UcError

KIND = ndm_daemons_3ds.KIND_OVERRIDE
RECORD_CAPACITY = 8
BINDING_CAPACITY = 8
MAX_RECORD_BYTES = svc_boot.MAX_RECORD_BYTES
OBSERVER_HEADROOM_BYTES = svc_boot.OBSERVER_HEADROOM_BYTES
record_bytes = svc_boot.record_bytes
bounded_error = svc_boot.bounded_error
canonical_sha256 = svc_boot.canonical_sha256
architecture_snapshot = svc_boot.architecture_snapshot

SVC32_RAW = bytes.fromhex('320000ef')
#: The REAL continuation after the pinned ``svc #0x32`` at pc 0x12CAEC
#: (``references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin``,
#: read-only decode; pc = file_off + 0x100000):
#:   0x12CAF0 and r1, r0, #0x80000000
#:   0x12CAF4 cmp r1, #0
#:   0x12CAF8 ldrge r0, [r4, #4]      (reply word 1 = service Result)
#:   0x12CAFC pop {r4, pc}
CONTINUATION_ADDRESS = 0x12CAF0
CONTINUATION_WORDS = (0xE2001102, 0xE3510000, 0xA5940004, 0xE8BD8010)
CONTINUATION_RAW = b''.join(word.to_bytes(4, 'little') for word in CONTINUATION_WORDS)
CONTINUATION_SOURCE = ('references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin '
                       'pc 0x12CAF0-0x12CAFC (read-only decode: and/cmp/ldrge/pop, '
                       'NOT guessed bytes)')
#: The REAL wrapper instructions BEFORE the svc (pc 0x12CAD0..0x12CAEC), in order.
WRAPPER_PROLOGUE = (
    (0xE92D4010, 'push {r4, lr}'),
    (0xEE1D4F70, 'mrc p15,0,r4,c13,c0,3 (own TLS base)'),
    (0xE59F1020, 'ldr r1,[pc,#0x20] = 0x00140040'),
    (0xE5A41080, 'str r1,[r4,#0x80]! (header; pre-indexed writeback moves r4 to TLS+0x80)'),
    (0xE5840004, 'str r0,[r4,#4] (mask parameter)'),
    (0xE59F0018, 'ldr r0,[pc,#0x18] = session-handle pointer literal'),
    (0xE5900000, 'ldr r0,[r0] (the real ndm:u session handle)'),
)
WRAPPER_SOURCE = ('references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin '
                  'pc 0x12CAD0-0x12CAEC (read-only decode of the real '
                  'OverrideDefaultDaemons wrapper)')
#: The two literal words sit at trap_pc+0x14 (header) / +0x18 (handle pointer).
WRAPPER_HEADER_LITERAL_OFFSET = 0x14
WRAPPER_POINTER_LITERAL_OFFSET = 0x18
#: Per-plan reply words live in the accepted decision (``reply_words``): the plan,
#: not this module, decides which 8-byte header/Result-0 pair is written.


def _checkpoint(stage):
    """Fault-injection boundary; never touches model, CPU or guest memory."""


def _sha(data) -> str:
    return svc_boot._sha(data)


def _ndm_user_backend_type():
    import kernel_3ds
    return kernel_3ds.NdmUserBackend


def boundary(runner, uc, plan) -> dict:
    """Full data-only boundary (accepted ndm:u parts + daemon state/counters)."""
    record = svc_boot.boundary(runner, uc, plan)
    record['daemon'] = plan['controller'].record()
    record['kernel_sync'] = {'answered': plan['kernel'].sync_requests_answered,
                             'refused': plan['kernel'].sync_requests_refused}
    record['request_memory_sha'] = _sha(uc.mem_read(plan['address'], 8))
    return record


def live_roots(kernel, runner, uc, plan, handle=None) -> dict:
    """Accepted strong roots PLUS the controller/state identities of the LIVE backend.

    The backend is re-read from the accepted ``svc_boot.live_roots`` graph (not
    from the staged plan), and the controller/state are taken from THAT object, so
    a replaced controller is detected by the private identity checks.
    """
    roots = svc_boot.live_roots(kernel, runner, uc, plan, handle=handle)
    backend = roots['objects'].get('backend')
    controller = getattr(backend, 'daemon_controller', None)
    roots['objects']['controller'] = controller
    roots['objects']['daemon_state'] = getattr(controller, 'state', None)
    return roots


def _live_roots(kernel, runner, uc, plan):
    try:
        return live_roots(kernel, runner, uc, plan)
    except Exception as error:  # noqa: BLE001 - unreadable roots are never intact
        return {'objects': {}, 'values': {'read': 'roots_read=' + bounded_error(error)}}


def root_mismatches(frozen, live) -> list[str]:
    return svc_boot.root_mismatches(frozen, live)


def roots_sha256(roots) -> str:
    return svc_boot.roots_sha256(roots)


def _stale(plan, kernel, runner, uc):
    """Identity/value staleness against LIVE lookups; only documented deltas pass."""
    live = _live_roots(kernel, runner, uc, plan)
    mismatches = root_mismatches(plan['roots'], live)
    if plan.get('post_masks') is not None:
        mismatches = [item for item in mismatches if item != 'value:masks']
        if live['values'].get('masks') != plan['post_masks']:
            mismatches.append('value:masks_after_commit')
    return mismatches


def _fail(runner, pc, raw, rec, reason, reply_sent: bool | None = False, **extra) -> None:
    detail = {'pc': pc, 'raw_hex': raw if isinstance(raw, str) else raw.hex(),
              'reason': reason, 'reply_sent': reply_sent, 'terminal': True,
              'guest_resumed': False, 'transaction_committed': None,
              'host_state_only': True, **extra}
    if rec is not None:
        rec['reason'] = reason
        rec['reply_sent'] = reply_sent
        detail['ipc_request'] = rec
    runner.stop('ndm_daemons_failclosed', detail)


def wrapper_proof(uc, trap_pc, header=None) -> dict:
    """Verify the REAL wrapper instructions before the svc (literals read separately).

    The instruction words must be byte-identical to the pinned image.  The two
    literal words are DATA: the header literal must still be ``0x00140040``; the
    session-handle pointer literal is recorded but may differ in a relocated
    synthetic-VA fixture (the typed CFG is identical, only the data pointer moves).
    """
    failures = []
    rows = []
    base = trap_pc - len(WRAPPER_PROLOGUE) * 4
    for index, (expected, role) in enumerate(WRAPPER_PROLOGUE):
        address = base + index * 4
        try:
            actual = int.from_bytes(bytes(uc.mem_read(address, 4)), 'little')
        except UcError as error:
            failures.append(f'wrapper_word_{index}_unreadable:{bounded_error(error)}')
            continue
        rows.append({'pc': hex(address), 'expected': hex(expected), 'actual': hex(actual),
                     'role': role})
        if actual != expected:
            failures.append(f'wrapper_word_{index}_changed')
    literals = {}
    for name, offset in (('header', WRAPPER_HEADER_LITERAL_OFFSET),
                         ('handle_pointer', WRAPPER_POINTER_LITERAL_OFFSET)):
        try:
            literals[name] = int.from_bytes(bytes(uc.mem_read(trap_pc + offset, 4)),
                                            'little')
        except UcError as error:
            failures.append(f'wrapper_literal_{name}_unreadable:{bounded_error(error)}')
    expected_header = (ndm_daemons_3ds.OVERRIDE_HEADER if header is None
                       else header)
    if literals.get('header') != expected_header:
        failures.append('wrapper_header_literal_changed')
    return {'ok': not failures, 'failures': failures, 'base': base, 'words': rows,
            'literals': {key: (None if value is None else hex(value))
                         for key, value in literals.items()},
            'source': WRAPPER_SOURCE,
            'note': ('the instruction stream is the pinned wrapper; the session-handle '
                     'pointer literal is data and is recorded, not required to equal a '
                     'firmware global address in a relocated typed-CFG fixture')}


def _saved_caller(uc, sp) -> dict:
    """The wrapper's own ``push {r4, lr}`` frame: the real caller LR is [sp+4]."""
    try:
        raw = bytes(uc.mem_read(sp, 8))
    except UcError as error:
        return {'readable': False, 'error': bounded_error(error), 'sp': sp}
    return {'readable': True, 'sp': sp, 'r4': int.from_bytes(raw[:4], 'little'),
            'lr': int.from_bytes(raw[4:], 'little')}


def _request_scene(runner, uc, answer, session):
    """Read-only proof of the live ndm:u business-request scene (no writes)."""
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None or kernel.handles is None:
        return None, 'ndm_override_missing_kernel'
    plan = answer.ndm_override if answer is not None else None
    if not isinstance(plan, dict):
        return None, 'ndm_override_missing_plan'
    entry, backend, owned = kernel._ndm_endpoint(session)
    controller = plan.get('controller')
    if (not isinstance(controller, ndm_daemons_3ds.DaemonController)
            or not service_handles_3ds.ndm_enabled(kernel.service_handles)
            or entry is None or entry is not plan.get('entry')
            or kernel.service_registry.get(ndm_service_3ds.SERVICE_NAME) is not entry
            or backend is not plan.get('backend') or backend is not kernel.ndm_backend
            or not isinstance(backend, _ndm_user_backend_type())
            or controller is not backend.daemon_controller
            or controller.policy not in ndm_daemons_3ds.HOST_STATE_POLICIES
            or not owned):
        return None, 'ndm_override_not_the_owned_endpoint'
    decision = plan.get('decision')
    if (not isinstance(decision, dict) or decision.get('ok') is not True
            or decision.get('kind') not in (ndm_daemons_3ds.KIND_OVERRIDE,
                                           ndm_daemons_3ds.KIND_SUSPEND)
            or type(decision.get('command_id')) is not int
            or type(decision.get('header')) is not int
            or type(decision.get('param')) is not int
            or not isinstance(decision.get('request_bytes'), bytes)
            or len(decision['request_bytes']) != 8
            or tuple(decision.get('reply_words') or ()) != (decision['header'], 0)):
        return None, 'ndm_override_plan_not_accepted'
    return {'kernel': kernel, 'entry': entry, 'backend': backend,
            'controller': controller, 'decision': decision}, None


def request(runner, uc, pc, raw, mode, size, rec, answer, session) -> None:
    """Read-only validation inside the real SVC 0x32 hook; then stop the engine."""
    scene, reason = _request_scene(runner, uc, answer, session)
    if scene is None:
        _fail(runner, pc, raw, rec, reason)
        return
    kernel, entry, backend, controller = (scene['kernel'], scene['entry'],
                                          scene['backend'], scene['controller'])
    decision = scene['decision']
    decision_header = decision['header']
    ts = kernel.thread_state
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != pc or bytes(uc.mem_read(pc, 4)) != SVC32_RAW
                or bytes(raw) != SVC32_RAW):
            _fail(runner, pc, raw, rec, 'ndm_override_invalid_live_trap')
            return
        if uc.reg_read(arm.UC_ARM_REG_R0) != session.handle:
            _fail(runner, pc, raw, rec, 'ndm_override_session_handle_mismatch')
            return
        engine = cast('object', uc)
        if uc.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
            _fail(runner, pc, raw, rec, 'ndm_override_current_tls_mismatch')
            return
        address = ts.slot_base + 0x80
        request_bytes = bytes(uc.mem_read(address, 8))
        reply16_before = bytes(uc.mem_read(address, 16))
        next_raw = bytes(uc.mem_read(pc + 4, len(CONTINUATION_RAW)))
        prologue = wrapper_proof(uc, pc, decision_header)
        sp = uc.reg_read(arm.UC_ARM_REG_SP)
        caller = _saved_caller(uc, sp)
    except UcError as error:
        _fail(runner, pc, raw, rec, 'ndm_override_live_scene_unreadable',
              reply_sent=None, error=bounded_error(error))
        return
    del engine
    expected_words = scene['decision']['request_bytes']
    if request_bytes != expected_words:
        _fail(runner, pc, raw, rec, 'ndm_override_request_bytes_changed')
        return
    offset = address - ts.slot_base
    if [ts.initialized[offset + index] for index in range(8)] != [1] * 8:
        _fail(runner, pc, raw, rec, 'ndm_override_request_not_fully_guest_known')
        return
    snapshot = scene['decision'].get('snapshot')
    del snapshot
    if next_raw != CONTINUATION_RAW:
        rec['next_raw_hex'] = next_raw.hex()
        _fail(runner, pc, raw, rec, 'ndm_override_unsupported_continuation',
              expected_continuation_hex=CONTINUATION_RAW.hex())
        return
    if not prologue['ok']:
        _fail(runner, pc, raw, rec, 'ndm_override_wrapper_bytes_changed',
              failures=prologue['failures'])
        return
    if not caller.get('readable') or not caller.get('lr'):
        _fail(runner, pc, raw, rec, 'ndm_override_caller_return_unknown')
        return
    frozen = {'r0': uc.reg_read(arm.UC_ARM_REG_R0), 'r1': uc.reg_read(arm.UC_ARM_REG_R1),
              'r4': uc.reg_read(arm.UC_ARM_REG_R4), 'r5': uc.reg_read(arm.UC_ARM_REG_R5),
              'lr': uc.reg_read(arm.UC_ARM_REG_LR), 'sp': sp}
    pending = {
        'kind': decision['kind'], 'kernel': kernel, 'runner': runner, 'uc': uc,
        'manager': kernel.thread_manager, 'primary': ts, 'handles': kernel.handles,
        'process_identity': kernel.process_identity,
        'srv_service': kernel.srv_service(), 'entry': entry, 'backend': backend,
        'controller': controller, 'decision': decision,
        'reply_words': tuple(decision['reply_words']),
        'command': {'id': hex(decision['command_id']),
                    'header': hex(decision['header']),
                    'label': decision.get('command_label'),
                    'normal_params': 1, 'translate_params': 0, 'span_bytes': 8,
                    'param': hex(decision['param']),
                    'param_mask': hex(decision['param']),
                    'request_hex': decision['request_bytes'].hex(),
                    'reply_words': tuple(decision['reply_words']),
                    'source': decision.get('source'),
                    'source_mask_rule': decision.get('source_mask_rule'),
                    'implemented_commands': list(
                        decision.get('implemented_commands') or ())},
        'session': session, 'session_server': session.server_session,
        'address': address, 'trap_pc': pc, 'trap_raw': bytes(raw),
        'trap_mode': mode, 'trap_size': size, 'next_pc': pc + size,
        'next_raw': next_raw, 'request_bytes': request_bytes,
        'reply16_before': reply16_before, 'frozen': frozen,
        'caller': caller, 'rec': rec, 'prologue': prologue,
        'traced': True,
    }
    rec['registers_before'] = handle_boot.registers(uc)
    rec['trap'] = {'pc': pc, 'raw_hex': raw.hex(), 'next_pc': pc + size,
                   'next_raw_hex': next_raw.hex(), 'mode': mode, 'size': size,
                   'caller_lr_from_guest_stack': caller.get('lr')}
    rec['request'] = {'address': hex(address), 'raw_hex': request_bytes.hex(),
                      'fully_guest_known': True,
                      'words': [hex(word) for word in struct.unpack('<II', request_bytes)],
                      'header': hex(decision['header']),
                      'normal_params': 1, 'translate_params': 0, 'span_bytes': 8,
                      'command_id': hex(decision['command_id']),
                      'command_label': decision.get('command_label'),
                      'host_state_only': True}
    rec['deferred'] = {'engine_stopped_in_hook': True, 'daemon_state_written_in_hook': False,
                       'guest_bytes_written_in_hook': False,
                       'continuation_source': CONTINUATION_SOURCE,
                       'wrapper_source': WRAPPER_SOURCE,
                       'host_state_only': True}
    try:
        pending['roots'] = live_roots(kernel, runner, uc, pending)
    except Exception as error:  # noqa: BLE001 - unfreezable roots are a refusal
        _fail(runner, pc, raw, rec, 'ndm_override_roots_unreadable_at_request',
              reply_sent=None, error=bounded_error(error))
        return
    runner._pending_ndm_daemons = pending
    uc.emu_stop()


def _cpu_expected(pre_cpu, plan):
    expected = copy.deepcopy(pre_cpu)
    expected['gpr']['r0'] = 0
    expected['gpr']['pc'] = plan['next_pc']
    return expected


def _expected(pre, plan):
    """The exact expected post boundary for a committed OverrideDefaultDaemons."""
    expected = copy.deepcopy(pre)
    expected['cpu'] = _cpu_expected(pre['cpu'], plan)
    # Public, backend-provided, independent expectation (no state-only helper and
    # no NdmDaemonState attribute is used here).
    expected['daemon'] = plan['controller'].expected_after(plan['decision'],
                                                          pre['daemon'])
    expected['kernel_sync']['answered'] = pre['kernel_sync']['answered'] + 1
    expected['backend']['counters'] = (pre['backend']['counters'][0],
                                       pre['backend']['counters'][1] + 1,
                                       pre['backend']['counters'][2],
                                       pre['backend']['counters'][3])
    expected['session']['replies_sent'] += 1
    expected['session']['requests_serviced'] += 1
    expected['tls']['kernel_written_sha'] = _sha(plan['post_kernel_written'])
    expected['tls']['reply16_sha'] = _sha(plan['reply_payload']
                                         + plan['reply16_before'][8:])
    expected['request_memory_sha'] = _sha(plan['reply_payload'])
    return expected


def _snapshot_model(kernel, plan):
    """Every model slot the transaction can touch (owner, attribute, value)."""
    backend = plan['backend']
    session, server = plan['session'], plan['session_server']
    primary = plan['primary']
    return {
        'controller': plan['controller'].snapshot(),
        'backend': [(backend, 'requests_received', backend.requests_received),
                    (backend, 'replies_sent', backend.replies_sent),
                    (backend, 'refused_requests', backend.refused_requests),
                    (backend, 'disconnect_count', backend.disconnect_count),
                    (backend, 'session_high_water', backend.session_high_water)],
        'kernel': [(kernel, 'sync_requests_answered', kernel.sync_requests_answered),
                   (kernel, 'sync_requests_refused', kernel.sync_requests_refused)],
        'session': [(session, 'replies_sent', session.replies_sent)],
        'server': [(server, 'requests_serviced', server.requests_serviced)],
        'masks': [(primary.initialized, bytes(primary.initialized)),
                  (primary.kernel_written, bytes(primary.kernel_written))],
        'kernel_writes': (primary.kernel_writes, list(primary.kernel_writes)),
    }


def _containers_identity(kernel, plan, undo):
    return plan['primary'].kernel_writes is undo['kernel_writes'][0]


def _containers_intact(kernel, plan, undo):
    del kernel
    primary = plan['primary']
    return (_containers_identity(None, plan, undo)
            and len(primary.kernel_writes) == len(undo['kernel_writes'][1])
            and bytes(primary.kernel_written) == undo['masks'][1][1]
            and bytes(primary.initialized) == undo['masks'][0][1])


def _restore_model(kernel, plan, undo):
    """Restore every captured slot by identity; returns booleans (never raises)."""
    report = {'model': True, 'containers': True}
    try:
        for key in ('backend', 'kernel', 'session', 'server'):
            for owner, attr, value in undo[key]:
                setattr(owner, attr, value)
        for target_mask, saved_mask in undo['masks']:
            target_mask[:] = saved_mask
        target_list, saved_list = undo['kernel_writes']
        target_list[:] = saved_list
    except Exception:  # noqa: BLE001 - a field restore failure is reported, not raised
        report['model'] = False
    try:
        plan['controller'].restore(undo['controller'])
        report['containers'] = _containers_intact(kernel, plan, undo)
    except Exception:  # noqa: BLE001
        report['containers'] = False
    return report


def _snapshot_roots(kernel, plan):
    slots = [(kernel, 'handles', kernel.handles),
             (kernel, 'thread_manager', kernel.thread_manager),
             (kernel, 'service_registry', kernel.service_registry),
             (kernel, 'thread_state', kernel.thread_state),
             (kernel, 'ndm_backend', kernel.ndm_backend)]
    entry = kernel.service_registry.get(ndm_service_3ds.SERVICE_NAME)
    transport = entry.transport
    slots.append((transport, 'server_backend', transport.server_backend))
    slots.append((plan['backend'], 'daemon_controller', plan['backend'].daemon_controller))
    slots.append((plan['backend'], 'daemon_state', plan['backend'].daemon_state))
    return slots


def _restore_roots(slots):
    try:
        for owner, attr, original in slots:
            if getattr(owner, attr, None) is not original:
                setattr(owner, attr, original)
        intact = all(getattr(owner, attr, None) is original for owner, attr, original in slots)
    except Exception as error:  # noqa: BLE001 - restoration cannot be attested
        return False, bounded_error(error)
    return intact, (None if intact else 'root_slot_verification_mismatch')


def _commit_override(runner, uc, plan):
    """The real state write + reply + counters, exactly once."""
    del runner
    kernel = plan['kernel']
    controller = plan['controller']
    decision = plan['decision']
    before = bytes(uc.mem_read(plan['address'], 8))
    if before != plan['request_bytes']:
        return {'ok': False, 'reason': 'ndm_override_request_buffer_changed'}
    applied = controller.apply(decision)
    if not isinstance(applied, dict) or not isinstance(applied.get('record'), dict):
        raise TypeError('the daemon controller returned no standard record')
    state_after = applied['record']
    payload = struct.pack('<II', *plan['reply_words'])
    uc.mem_write(plan['address'], payload)
    if bytes(uc.mem_read(plan['address'], 8)) != payload:
        raise RuntimeError('ndm override reply readback mismatch')
    marked = plan['primary'].record_kernel_write(
        plan['address'], 8,
        f"ndm:u {plan['command']['id']} {plan['command']['label']} host-state-only "
        '8-byte reply (header / Result 0)', plan['trap_pc'])
    session, server = plan['session'], plan['session_server']
    session.replies_sent += 1
    server.requests_serviced += 1
    kernel.sync_requests_answered += 1
    plan['backend'].replies_sent += 1
    uc.reg_write(arm.UC_ARM_REG_R0, 0)
    uc.reg_write(arm.UC_ARM_REG_PC, plan['next_pc'])
    return {'ok': True, 'payload': payload, 'marked_kernel_bytes': marked,
            'state_after': state_after,
            'state_counter': applied.get('counter'),
            'changed_fields': applied.get('changed_fields')}


def _expected_precheck(pre, plan, kernel):
    del pre
    if plan['primary'] is not kernel.thread_state:
        return 'ndm_override_thread_state_changed'
    if plan['handles'] is not kernel.handles:
        return 'ndm_override_handle_table_changed'
    entry = kernel.service_registry.get(ndm_service_3ds.SERVICE_NAME)
    if entry is not plan['entry'] or entry.transport.server_backend is not plan['backend']:
        return 'ndm_override_endpoint_changed'
    if plan['backend'].daemon_controller is not plan['controller']:
        return 'ndm_override_controller_changed'
    return None


def apply_transition(runner, uc, pending=None):
    """Stopped-engine transaction for the ONE host-state-only NDM command."""
    pending = pending if pending is not None else getattr(runner, '_pending_ndm_daemons', None)
    if not isinstance(pending, dict) or pending.get('uc') is not uc:
        return {'ok': False, 'reason': 'invalid_ndm_daemons_pending_plan',
                'transaction_committed': False, 'terminal': True}
    kernel = pending['kernel']
    plan = dict(pending)
    plan['runner'] = runner

    def fail(reason, **extra):
        return {'ok': False, 'reason': reason,
                'kind': plan.get('kind', KIND), 'guest_resumed': False,
                'terminal': True, 'host_state_only': True, **extra}

    manager_ok = ((plan['manager'] is None and kernel.thread_manager is None)
                  or plan['manager'] is kernel.thread_manager)
    if (kernel is not runner.kernel or not manager_ok
            or not service_handles_3ds.ndm_enabled(kernel.service_handles)):
        return fail('stale_ndm_daemons_plan', transaction_committed=False)
    frozen = plan.get('roots')
    if not isinstance(frozen, dict) or 'objects' not in frozen:
        return fail('ndm_daemons_roots_missing', transaction_committed=False)
    precheck = _expected_precheck(plan.get('pre_boundary'), plan, kernel)
    if precheck:
        return fail(precheck, transaction_committed=False)
    try:
        live_now = _live_roots(kernel, runner, uc, plan)
    except Exception as error:  # noqa: BLE001 - unreadable roots cannot be attested
        return fail('ndm_daemons_roots_unreadable', transaction_committed=False,
                    error=bounded_error(error))
    stale = root_mismatches(frozen, live_now)
    if stale:
        return fail('stale_ndm_daemons_plan', transaction_committed=False,
                    binding_failures=stale[:8], publication='none')
    try:
        if (uc.reg_read(arm.UC_ARM_REG_PC) != plan['trap_pc']
                or bytes(uc.mem_read(plan['trap_pc'], 4)) != plan['trap_raw']
                or bytes(uc.mem_read(plan['trap_pc'] + plan['trap_size'],
                                     len(plan['next_raw']))) != plan['next_raw']):
            return fail('invalid_ndm_daemons_trap', transaction_committed=False)
        if (bytes(uc.mem_read(plan['address'], 8)) != plan['request_bytes']
                or uc.reg_read(arm.UC_ARM_REG_R0) != plan['session'].handle):
            return fail('ndm_override_request_changed', transaction_committed=False)
        if uc.cpr_read(15, 0, 13, 0, 3, 0, False) != plan['primary'].slot_base:
            return fail('ndm_override_tls_changed', transaction_committed=False)
    except Exception as error:  # noqa: BLE001
        return fail('invalid_ndm_daemons_trap', transaction_committed=False,
                    error=bounded_error(error))
    _checkpoint('apply_entry')
    try:
        pre = boundary(runner, uc, plan)
        plan['pre_boundary'] = pre
    except Exception as error:  # noqa: BLE001 - observation precedes every write
        return fail('ndm_daemons_precommit_observation_failed',
                    transaction_committed=False, error=bounded_error(error))
    try:
        recovery_context = uc.context_save()
        if not isinstance(recovery_context, UcContext):
            raise TypeError('invalid recovery context')
        undo = _snapshot_model(kernel, plan)
        root_slots = _snapshot_roots(kernel, plan)
        if architecture_snapshot(uc) != pre['cpu']:
            raise RuntimeError('live CPU changed during recovery capture')
    except Exception as error:  # noqa: BLE001 - nothing was written yet
        return fail('ndm_daemons_recovery_capture_failed', transaction_committed=False,
                    restoration_confirmed=False, error=bounded_error(error))
    bindings_before = list(_OBSERVERS.get(runner, ()))
    records_before = list(getattr(runner, 'ndm_daemons_records', ()))
    stage = 'model'
    try:
        _checkpoint('model_snapshot')
        result = _commit_override(runner, uc, plan)
        if not result.get('ok'):
            raise RuntimeError(result.get('reason', 'ndm_daemons_commit_failed'))
        plan['staged'] = result
        plan['post_kernel_written'] = bytes(plan['primary'].kernel_written)
        plan['post_masks'] = _sha(bytes(plan['primary'].initialized) + b'|'
                                  + bytes(plan['primary'].kernel_written))
        plan['reply_payload'] = result['payload']
        _checkpoint('model')
        stage = 'cpu_return'
        if (uc.reg_read(arm.UC_ARM_REG_R0) != 0
                or uc.reg_read(arm.UC_ARM_REG_PC) != plan['next_pc']):
            raise RuntimeError('ndm override return registers not committed')
        _checkpoint('cpu_return_write')
        if architecture_snapshot(uc) != _cpu_expected(pre['cpu'], plan):
            raise RuntimeError('ndm override return CPU readback mismatch')
        _checkpoint('cpu_readback')
        stage = 'post_observe'
        after_stale = _stale(plan, kernel, runner, uc)
        if after_stale:
            raise RuntimeError('strong roots replaced during the transaction: '
                               + ','.join(after_stale[:8]))
        post = boundary(runner, uc, plan)
        expected = _expected(pre, plan)
        checks = {'post_is_expected': post == expected,
                  'cpu_exact': post['cpu'] == expected['cpu'],
                  'daemon_exact': post['daemon'] == expected['daemon'],
                  'stable_components': {key: pre[key] == post[key]
                                        for key in ('scheduler', 'group', 'registry',
                                                    'handles', 'transport', 'srv')
                                        if key in pre}}
        if not checks['post_is_expected']:
            raise RuntimeError('ndm daemons boundary delta mismatch: '
                               + ','.join(key for key in pre if pre[key] != post.get(key)))
        _checkpoint('post_observe')
        stage = 'record'
        if len(getattr(runner, 'ndm_daemons_records', ())) >= RECORD_CAPACITY:
            raise RuntimeError('ndm daemons evidence capacity exceeded')
        record = _record_transaction(plan, pre, post, checks, result)
        _seal_record_size(record)
        if record_bytes(record) + OBSERVER_HEADROOM_BYTES >= MAX_RECORD_BYTES:
            raise RuntimeError('ndm daemons record exceeds the 64KiB bound '
                               f'(bytes={record_bytes(record)})')
        _checkpoint('record')
        runner.ndm_daemons_records.append(record)
        stage = 'linearization'
        final_cpu = architecture_snapshot(uc)
        if final_cpu != post['cpu']:
            raise RuntimeError('ndm daemons post-record CPU changed')
        final_boundary = boundary(runner, uc, plan)
        if final_boundary != post:
            raise RuntimeError('ndm daemons post-record boundary changed')
        final_stale = _stale(plan, kernel, runner, uc)
        if final_stale:
            raise RuntimeError('strong roots changed after the record append: '
                               + ','.join(final_stale[:8]))
        record['linearization'] = {
            'post_record_boundary_verified': True, 'post_record_cpu_verified': True,
            'container_identities_verified': _containers_identity(kernel, plan, undo),
            'strong_roots_verified': True, 'record_appended_before_verification': True,
            'final_readback': {
                'parts': {key: canonical_sha256(final_boundary[key])
                          for key in ('cpu', 'handles', 'transport', 'backend', 'srv',
                                      'scheduler', 'group', 'session', 'tls', 'daemon',
                                      'kernel_sync')},
                'whole_sha256': canonical_sha256(final_boundary),
                'post_sha256': canonical_sha256(post),
                'final_equals_post': True, 'fresh_read_after_append': True,
                'guest_instructions_after_append': 0},
            'record_bytes': record_bytes(record)}
        _seal_record_size(record)
        if record_bytes(record) + OBSERVER_HEADROOM_BYTES >= MAX_RECORD_BYTES:
            raise RuntimeError('ndm daemons record exceeds the 64KiB bound after the '
                               'final readback')
        if not record['linearization']['container_identities_verified']:
            raise RuntimeError('ndm daemons container identity changed')
        _checkpoint('post_record_linearization')
        _register_observer(runner, record, plan, uc)
        _checkpoint('observer_registered')
        return {'ok': True, 'kind': plan.get('kind', KIND), 'recorded': True,
                'guest_resumed': False,
                'history': record, 'staged': result, 'transaction_committed': True,
                'record_bytes': record_bytes(record), 'host_state_only': True}
    except Exception as error:  # noqa: BLE001 - one CONTAINED rollback for every stage
        bounded = bounded_error(error)
        rollback_errors = []
        model_restored = containers_restored = False
        try:
            restore = _restore_model(kernel, plan, undo)
            model_restored = restore['model'] is True
            containers_restored = restore['containers'] is True
        except Exception as rollback_error:  # noqa: BLE001
            rollback_errors.append('restore_model=' + bounded_error(rollback_error))
        roots_restored, roots_error = False, None
        try:
            roots_restored, roots_error = _restore_roots(root_slots)
        except Exception as rollback_error:  # noqa: BLE001
            rollback_errors.append('restore_roots=' + bounded_error(rollback_error))
        if roots_error:
            rollback_errors.append('roots=' + bounded_error(roots_error))
        try:
            runner.ndm_daemons_records[:] = records_before
            _OBSERVERS[runner] = bindings_before
        except Exception as rollback_error:  # noqa: BLE001
            rollback_errors.append('records=' + bounded_error(rollback_error))
        bytes_restored = True
        try:
            if plan['uc'] is not uc:
                raise RuntimeError('uc_identity_changed')
            uc.mem_write(plan['address'], plan['request_bytes'])
            bytes_restored = bytes(uc.mem_read(plan['address'], 8)) == plan['request_bytes']
        except Exception as rollback_error:  # noqa: BLE001
            bytes_restored = False
            rollback_errors.append('reply_bytes=' + bounded_error(rollback_error))
        cpu_verified, cpu_state, cpu_attempted, cpu_error = False, 'restore_skipped', False, None
        try:
            cpu_verified, cpu_state, cpu_attempted, cpu_error = svc_boot._restore_cpu(
                uc, plan, recovery_context, pre)
        except Exception as rollback_error:  # noqa: BLE001 - CPU restore cannot escape
            rollback_errors.append('restore_cpu=' + bounded_error(rollback_error))
            cpu_state = 'restore_exception'
        if cpu_error:
            rollback_errors.append('cpu=' + bounded_error(cpu_error))
        recovery = None
        recovery_confirmed = False
        recovery_failures = []
        plan.pop('post_masks', None)
        try:
            recovery = boundary(runner, uc, plan)
            recovery_failures = _stale(plan, kernel, runner, uc)
            recovery_confirmed = (recovery == pre and not recovery_failures)
        except Exception as boundary_error:  # noqa: BLE001
            rollback_errors.append('recovery_boundary=' + bounded_error(boundary_error))
            recovery = None
            recovery_confirmed = False
        if recovery_failures:
            rollback_errors.append('recovery_roots=' + ','.join(recovery_failures[:8]))
        restored = bool(model_restored and containers_restored and roots_restored
                        and bytes_restored and cpu_verified and recovery_confirmed)
        return fail('ndm_daemons_transaction_rolled_back' if restored
                    else 'ndm_daemons_transaction_rollback_failed',
                    stage=stage, original_error=bounded,
                    rollback_error=_detail(rollback_errors),
                    restoration_confirmed=restored,
                    transaction_committed=False if restored else None,
                    model_restored=model_restored, containers_restored=containers_restored,
                    roots_restored=roots_restored, reply_bytes_restored=bytes_restored,
                    cpu_restored=cpu_verified, cpu_state=cpu_state, cpu_error=cpu_error,
                    context_restore_attempted=cpu_attempted,
                    recovery_confirmed=recovery_confirmed,
                    recovery_roots_intact=not recovery_failures,
                    boundary_pre_sha256=canonical_sha256(pre),
                    boundary_post_after_rollback_sha256=(canonical_sha256(recovery)
                                                         if recovery is not None else None))


def _detail(errors):
    if not errors:
        return None
    return svc_boot.record_bound.bounded_text('; '.join(errors))


def _record_transaction(plan, pre, post, checks, staged):
    state_before, state_after = pre['daemon'], post['daemon']
    fields_before, fields_after = state_before['fields'], state_after['fields']
    command = plan['command']
    return {
        'kind': plan.get('kind', KIND), 'stage': 'committed', 'committed': True,
        'profile': plan['kernel'].service_handles,
        'service_name': ndm_service_3ds.SERVICE_NAME,
        'host_state_only': True, 'real_daemon_process': False, 'network_io': False,
        'command': dict(command, address=hex(plan['address']),
                        guest_known_bytes=8,
                        unsupported_commands_are_refused=True),
        'state': {
            # ONLY standard-record keys are read here (RECORD_CONTRACT); the
            # NDM-shaped conveniences below are optional and may be absent for a
            # different backend.
            'policy': state_after.get('policy'),
            'initialized': state_after.get('initialized'),
            'fields_before': copy.deepcopy(fields_before),
            'fields_after': copy.deepcopy(fields_after),
            'default_daemon_mask': [fields_before.get('default_daemon_mask'),
                                    fields_after.get('default_daemon_mask')],
            'daemon_mask': [fields_before.get('daemon_mask'),
                            fields_after.get('daemon_mask')],
            'daemon_status': [copy.deepcopy(fields_before.get('daemon_status')),
                              copy.deepcopy(fields_after.get('daemon_status'))],
            'suspend_counters': [copy.deepcopy(fields_before.get('suspend_counters')),
                                 copy.deepcopy(fields_after.get('suspend_counters'))],
            'birth_policy': state_after.get('birth_policy'),
            'status_idle_value': state_after.get('status_idle_value'),
            'status_count': state_after.get('status_count'),
            'unknown_fields_before': list(state_before.get('unknown_fields') or ()),
            'unknown_fields_after': list(state_after.get('unknown_fields') or ()),
            'unknown_fields_still_none': [fields_after.get(name) for name in
                                          (state_after.get('unknown_fields') or ())],
            'knownness_after': copy.deepcopy(state_after.get('knownness')),
            'applied_counter': [state_before.get('commands_applied'),
                                state_after.get('commands_applied')],
            'last_application': copy.deepcopy(state_after.get('last_application')),
            'hardware_observed': state_after.get('hardware_observed', False),
            'daemon_process': state_after.get('daemon_process'),
            'network': state_after.get('network'),
            'changed_fields': list(staged.get('changed_fields') or ()),
        },
        'reply': {'wire_words': [hex(word) for word in plan['reply_words']],
                  'payload_hex': staged['payload'].hex(),
                  'written_and_readback_verified': True,
                  'kernel_written_bytes_marked': staged['marked_kernel_bytes'],
                  'guest_service_result_read_required': True,
                  'host_consumed_reply_for_the_guest': False},
        'counters': {'requests_seen': [pre['session']['requests_seen'],
                                       post['session']['requests_seen']],
                     'replies_sent': [pre['session']['replies_sent'],
                                      post['session']['replies_sent']],
                     'requests_serviced': [pre['session']['requests_serviced'],
                                           post['session']['requests_serviced']],
                     'kernel_answered': [pre['kernel_sync']['answered'],
                                         post['kernel_sync']['answered']],
                     'backend_replies': [pre['backend']['counters'][1],
                                         post['backend']['counters'][1]],
                     'applied_commands': [pre['daemon'].get('commands_applied'),
                                          post['daemon'].get('commands_applied')],
                     'completion_charged_once': True},
        'transport': {'r0_after': 0, 'pc_after': hex(plan['next_pc']),
                      'other_registers_unchanged': True,
                      'continuation_source': CONTINUATION_SOURCE},
        'boundary': {'pre_sha256': canonical_sha256(pre), 'post_sha256': canonical_sha256(post),
                     'exact_expected_post': checks['post_is_expected'],
                     'daemon_exact': checks['daemon_exact'],
                     'checks': checks},
        'roots': {'stale_before_apply': False, 'intact_after_apply': True,
                  'pre_sha256': roots_sha256(plan['roots']),
                  'object_roots': sorted(plan['roots']['objects']),
                  'peer_roots': len(plan['roots']['objects'].get('peers', ()) or ())},
        'observers': [],
    }


# ---------------------------------------------------------------------------
# Strong native observer (post-commit, true stop on any inconsistency)
# ---------------------------------------------------------------------------
_OBSERVERS = WeakKeyDictionary()


def binding_count(runner) -> int:
    try:
        return sum(1 for binding in _OBSERVERS.get(runner, ()) if not binding['closed'])
    except TypeError:
        return 0


class _ObserverIdentityError(Exception):
    pass


def _register_observer(runner, record, plan, uc):
    bindings = _OBSERVERS.setdefault(runner, [])
    if len(bindings) >= BINDING_CAPACITY:
        raise RuntimeError('ndm daemons observer registry capacity exceeded')
    record.setdefault('observers', []).append(
        {'instructions': [], 'native_execution_witness': 'pending',
         'continuation_source': CONTINUATION_SOURCE,
         'frozen_continuation_words': [hex(word) for word in CONTINUATION_WORDS]})
    binding = {'record': record, 'kind': plan.get('kind', KIND), 'closed': False,
               'plan': plan,
               'kernel': runner.kernel, 'manager': plan['manager'],
               'primary': plan['primary'], 'uc': uc,
               'expected_pc': plan['next_pc'], 'expected_raw': CONTINUATION_RAW,
               'caller_lr': plan['caller']['lr'], 'stage': 0,
               'last_hook_count': None, 'final_cpu': architecture_snapshot(uc),
               'instructions': [], 'memread_hook_count': None}
    bindings.append(binding)
    _checkpoint('observer_binding_before')
    watch = {'base': plan['address'], 'size': 8, 'captures': [],
             'role': 'reply_word1_result'}
    runner.watch_scope.bind(watch, runner.count,
                            (plan['next_pc'] + 8, CONTINUATION_RAW[8:12]),
                            (plan['next_pc'], plan['next_pc'] + 24),
                            kind='read', key=('ndm override read', runner.count))
    binding['read_watch'] = watch
    runner.reply_read_watches.append(watch)
    _checkpoint('observer_binding')


def _append(observer, entry, binding):
    candidate = observer['instructions'] + [entry]
    prospective = _prospective_record(binding, observer, candidate)
    if record_bytes(prospective) + OBSERVER_HEADROOM_BYTES >= MAX_RECORD_BYTES:
        raise _ObserverIdentityError('observer_record_capacity')
    observer['instructions'] = candidate


def _prospective_record(binding, observer, instructions=None) -> dict:
    record = copy.deepcopy(binding['record'])
    observers = record.get('observers') or [{}]
    projected = observers[0]
    projected['instructions'] = (list(instructions) if instructions is not None
                                 else list(observer.get('instructions') or ()))
    watch = binding.get('read_watch') or {}
    projected['dataloads'] = [{'role': watch.get('role'), 'base': watch.get('base'),
                               'size': watch.get('size'),
                               'captures': copy.deepcopy(list(watch.get('captures', ())[:4]))}]
    projected['native_execution_witness'] = observer.get('native_execution_witness')
    projected['incomplete_reason'] = observer.get('incomplete_reason')
    record['serialized_bytes'] = None
    return record


def _seal_record_size(record):
    for _ in range(4):
        size = record_bytes(record)
        if record.get('serialized_bytes') == size:
            return
        record['serialized_bytes'] = size


def observe(runner, uc, pc, size):
    """Per-code-hook strong witness: identity, frozen bytes, real reads/counters."""
    bindings = _OBSERVERS.get(runner)
    if not bindings:
        return
    for binding in bindings:
        if binding['closed']:
            continue
        record = binding['record']
        if all(item is not record for item in getattr(runner, 'ndm_daemons_records', ())):
            binding['closed'] = True
            continue
        observer = record['observers'][0]
        try:
            manager = runner.kernel.thread_manager
            if (binding['kernel'] is not runner.kernel or binding['uc'] is not uc
                    or binding['manager'] is not manager
                    or binding['primary'] is not runner.kernel.thread_state
                    or (manager is not None
                        and manager.current_id != binding['primary'].thread_id)):
                raise _ObserverIdentityError('observer_strong_identity_changed')
            live = _live_roots(runner.kernel, runner, uc, binding['plan'])
            frozen_objects = binding['plan']['roots']['objects']
            if live['objects'].get('controller') is not frozen_objects.get('controller'):
                raise _ObserverIdentityError('observer_controller_replaced')
            if live['objects'].get('daemon_state') is not frozen_objects.get('daemon_state'):
                raise _ObserverIdentityError('observer_daemon_state_replaced')
            if live['objects'].get('backend') is not frozen_objects.get('backend'):
                raise _ObserverIdentityError('observer_backend_replaced')
            if (live['values'].get('tls_base_programmed') is not True
                    or live['values'].get('geometry')
                    != binding['plan']['roots']['values']['geometry']):
                raise _ObserverIdentityError('observer_geometry_or_tls_changed')
            if manager is not None and live['values'].get('primary_status') != 'Running':
                raise _ObserverIdentityError('observer_primary_not_running')
            frozen_peers = binding['plan']['roots']['values'].get('peer_projection')
            if (frozen_peers is not None
                    and live['values'].get('peer_projection') != frozen_peers):
                raise _ObserverIdentityError('observer_peer_roots_changed')
            current = runner.count
            if binding['last_hook_count'] is not None and current <= binding['last_hook_count']:
                raise _ObserverIdentityError('code_hook_counter_not_increasing')
            binding['last_hook_count'] = current
            _observe_continuation(runner, uc, pc, size, binding, observer)
        except _ObserverIdentityError as error:
            _observer_stop(runner, uc, binding, observer, str(error))
            return
        except Exception as error:  # noqa: BLE001 - an unreadable witness is incomplete
            _observer_stop(runner, uc, binding, observer, 'observer_error:' + bounded_error(error))
            return


def _observe_continuation(runner, uc, pc, size, binding, observer):
    base = binding['expected_pc']
    stage = binding['stage']
    if stage == 0:
        if pc != base or size != 4:
            raise _ObserverIdentityError('first_hook_pc_mismatch')
        actual = bytes(uc.mem_read(pc, 4))
        if actual != CONTINUATION_RAW[:4]:
            raise _ObserverIdentityError('first_hook_bytes_changed')
        live = architecture_snapshot(uc)
        if live != binding['final_cpu']:
            raise _ObserverIdentityError('first_hook_cpu_differs_from_committed_final')
        if uc.reg_read(arm.UC_ARM_REG_R0) != 0:
            raise _ObserverIdentityError('first_hook_transport_result_not_zero')
        if live['tpidruro'] != binding['primary'].slot_base:
            raise _ObserverIdentityError('first_hook_tls_changed')
        if binding['primary'].thread_id != (runner.kernel.thread_manager.current_id
                                            if runner.kernel.thread_manager is not None
                                            else binding['primary'].thread_id):
            raise _ObserverIdentityError('first_hook_owner_thread_changed')
        _append(observer, {'role': 'transport_result_test', 'pc': pc,
                           'raw_hex': actual.hex(), 'frozen_raw_hex': CONTINUATION_RAW[:4].hex(),
                           'mode': 'arm', 'hook_count': runner.count,
                           'opcode': hex(int.from_bytes(actual, 'little')),
                           'owner_thread_id': binding['primary'].thread_id,
                           'r0_transport_result': 0,
                           'tls_base': live['tpidruro'],
                           'architecture_sha256': canonical_sha256(live),
                           'committed_final_cpu_sha256': canonical_sha256(binding['final_cpu']),
                           'first_hook_only': True,
                           'execution_not_yet_claimed': True}, binding)
        binding['stage'] = 1
        return
    if stage == 1:
        if pc != base + 4 or size != 4:
            raise _ObserverIdentityError('second_hook_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != CONTINUATION_RAW[4:8]:
            raise _ObserverIdentityError('second_hook_bytes_changed')
        if uc.reg_read(arm.UC_ARM_REG_R1) != 0:
            raise _ObserverIdentityError('ands_result_is_not_zero')
        cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
        _append(observer, {'role': 'transport_mask_test', 'pc': pc,
                           'raw_hex': CONTINUATION_RAW[4:8].hex(), 'mode': 'arm',
                           'hook_count': runner.count,
                           'r1_after_and': 0,
                           'flags_before_cmp': {'cpsr': cpsr, 'n': (cpsr >> 31) & 1,
                                                'z': (cpsr >> 30) & 1,
                                                'v': (cpsr >> 28) & 1},
                           'branch_is_conditional_fallthrough': True,
                           'and_execution_proven_by_r1': True}, binding)
        binding['stage'] = 2
        return
    if stage == 2:
        if pc != base + 8 or size != 4:
            raise _ObserverIdentityError('reply_word1_load_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != CONTINUATION_RAW[8:12]:
            raise _ObserverIdentityError('reply_word1_load_bytes_changed')
        cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
        ge = (((cpsr >> 31) & 1) == ((cpsr >> 28) & 1))
        if not ge:
            raise _ObserverIdentityError('conditional_load_would_not_execute')
        _append(observer, {'role': 'reply_word1_load', 'pc': pc,
                           'raw_hex': CONTINUATION_RAW[8:12].hex(), 'mode': 'arm',
                           'hook_count': runner.count, 'tls_offset': 0x4,
                           'condition_ge': True,
                           'r4_is_the_frozen_tls_command_buffer': (
                               uc.reg_read(arm.UC_ARM_REG_R4)
                               == binding['primary'].slot_base + 0x80),
                           'expected_loaded_value': 0,
                           'read_observed_after_this_hook': True}, binding)
        binding['stage'] = 3
        return
    if stage == 3:
        if pc != base + 12 or size != 4:
            raise _ObserverIdentityError('post_load_pc_mismatch')
        if bytes(uc.mem_read(pc, 4)) != CONTINUATION_RAW[12:16]:
            raise _ObserverIdentityError('closing_pop_bytes_changed')
        if uc.reg_read(arm.UC_ARM_REG_R0) != 0:
            raise _ObserverIdentityError('reply_word1_result_is_not_zero')
        address = binding['plan']['address']
        reply_words = tuple(binding['plan'].get('reply_words') or (0, 0))
        if int.from_bytes(bytes(uc.mem_read(address + 4, 4)), 'little') != reply_words[1]:
            raise _ObserverIdentityError('reply_bytes_changed_after_commit')
        if int.from_bytes(bytes(uc.mem_read(address, 4)), 'little') != reply_words[0]:
            raise _ObserverIdentityError('reply_header_changed_after_commit')
        watch = binding.get('read_watch') or {}
        captures = [capture for capture in watch.get('captures', ())
                    if capture.get('writer_verified') and capture.get('pc') == base + 8
                    and capture.get('value') == 0 and capture.get('size') == 4]
        if len(captures) != 1:
            raise _ObserverIdentityError('native_reply_word1_read_missing')
        binding['memread_hook_count'] = runner.count
        _append(observer, {'role': 'reply_word1_load_completed',
                           'pc': pc, 'raw_hex': CONTINUATION_RAW[12:16].hex(),
                           'mode': 'arm', 'hook_count': runner.count,
                           'r0_loaded_from_reply': 0,
                           'native_read_capture': {
                               'pc': captures[0].get('pc'),
                               'address': captures[0].get('address'),
                               'size': captures[0].get('size'),
                               'value': captures[0].get('value'),
                               'word_index_in_reply': captures[0].get('word_index_in_reply'),
                               'writer_verified': True,
                               'instruction_bytes': captures[0].get('instruction_bytes')},
                           'load_execution_proven_by_pc_and_r0': True,
                           'program_counter_advanced_past_the_load': True}, binding)
        binding['stage'] = 4
        return
    if stage == 4:
        expected_pc = binding['caller_lr'] & 0xFFFFFFFE
        expected_mode = 'thumb' if binding['caller_lr'] & 1 else 'arm'
        if pc != expected_pc:
            raise _ObserverIdentityError('caller_return_pc_mismatch')
        mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
        if mode != expected_mode:
            raise _ObserverIdentityError('caller_return_mode_mismatch')
        if size != (2 if mode == 'thumb' else 4):
            raise _ObserverIdentityError('caller_return_size_mismatch')
        watch = binding.get('read_watch') or {}
        captures = [capture for capture in watch.get('captures', ())
                    if capture.get('writer_verified') and capture.get('value') == 0]
        if len(captures) != 1:
            raise _ObserverIdentityError('native_reply_word1_read_unconfirmed')
        capture = captures[0]
        if (capture.get('destination_holds_the_read_value') is not True
                or capture.get('destination_register') != 'r0'
                or capture.get('destination_value_after') != 0):
            raise _ObserverIdentityError('reply_result_not_loaded_into_r0')
        memread_count = binding.get('memread_hook_count')
        if memread_count is None or runner.count <= memread_count:
            raise _ObserverIdentityError('observer_close_counter_not_greater')
        _append(observer, {'role': 'caller_return', 'pc': pc, 'mode': mode, 'size': size,
                           'raw_hex': bytes(uc.mem_read(pc, size)).hex(),
                           'hook_count': runner.count,
                           'caller_lr_from_guest_stack': binding['caller_lr'],
                           'returned_to_frozen_caller': True,
                           'pop_execution_proven_by_pc': True,
                           'memread_hook_count': memread_count,
                           'close_hook_count_is_greater': True,
                           'service_result_word': 0,
                           'reply_result_loaded_by_the_guest': True}, binding)
        observer['native_execution_witness'] = (
            'real_continuation_and_reply_read_and_caller_return_confirmed')
        observer['all_code_bytes_match_pinned_continuation'] = True
        observer['read_watch_captures'] = copy.deepcopy(list(watch.get('captures', ())[:2]))
        observer['dataloads'] = [{'role': watch.get('role'), 'base': watch.get('base'),
                                  'size': watch.get('size'),
                                  'captures': copy.deepcopy(list(watch.get('captures', ())[:4]))}]
        observer['dataloads_are_real_mem_reads'] = True
        # Seal the declared size against the FINAL serialized record (the
        # observer added its witness/dataloads after the commit-time seal).
        _seal_record_size(binding['record'])
        binding['stage'] = 5
        binding['closed'] = True


def _observer_stop(runner, uc, binding, observer, reason):
    del uc
    binding['closed'] = True
    try:
        bounded_reason = svc_boot.record_bound.bounded_text(str(reason))[:400]
    except Exception:  # noqa: BLE001 - a hostile __str__ cannot become a second exception
        bounded_reason = 'observer_reason_unprintable'
    observer['incomplete_reason'] = bounded_reason
    record = binding['record']
    record['observer_truncated'] = True
    _seal_record_size(record)
    try:
        projected = record_bytes(_prospective_record(binding, observer))
    except Exception:  # noqa: BLE001 - a measurement failure is reported as unknown
        projected = None
    runner.stop('ndm_daemons_postcommit_observation_failed',
                {'terminal': True, 'transaction_committed': True, 'guest_resumed': True,
                 'reason': bounded_reason, 'kind': binding['kind'],
                 'prospective_record_bytes': projected,
                 'record_bound_ok': (projected is not None
                                     and projected < MAX_RECORD_BYTES),
                 'record_sha256': canonical_sha256(record),
                 'host_state_only': True,
                 'note': ('the transaction is committed; the native witness could not be '
                          'completed, so the run stops instead of claiming it')})


def session_binding(runner) -> dict:
    """Explicit PID-binding annotation for the NEW report (old records untouched).

    The historical ndm:u ``pair.server_pid_bound`` is the ORIGINAL ``srv:``
    ``RegisterClient`` session's PID; it is NOT an NDM binding.  The typed
    ``ndm:u`` server sessions stay UNBOUND (``0xffffffff``) and no binding is
    created here.  The deprecated alias is kept and explained instead of being
    silently reinterpreted.
    """
    kernel = getattr(runner, 'kernel', None)
    backend = getattr(kernel, 'ndm_backend', None) if kernel is not None else None
    srv_bound = None
    for txn in getattr(runner, 'ndm_service_records', ()) or ():
        pair = txn.get('pair') or {}
        if pair.get('server_pid_bound') is not None:
            srv_bound = pair['server_pid_bound']
    bounds = [peer.bound_pid for peer in backend.server_sessions.values()
              ] if backend is not None else []
    return {
        'srv_session_pid_bound': srv_bound,
        'srv_session_pid_bound_source': ('the ORIGINAL srv: RegisterClient session '
                                         'bound by srv command 1; NOT an NDM binding'),
        'new_ndm_server_bound': hex(bounds[0]) if bounds else None,
        'new_ndm_server_bound_is_unbound': bool(bounds) and all(
            bound == 0xffffffff for bound in bounds),
        'new_ndm_server_session_count': len(bounds),
        'new_pid_binding_created': False,
        'deprecated_alias': {
            'field': 'ndm_service.transactions[*].pair.server_pid_bound',
            'meaning': ('historical alias = the srv: session PID, NOT the ndm:u '
                        'server session; an NDM server session stays 0xffffffff and '
                        'no PID binding is fabricated'),
            'same_value_as': 'srv_session_pid_bound',
        },
        'note': ('the NEW report separates the srv: session PID from the ndm:u server '
                 'session binding; no new binding is created and no old capture/'
                 'validator is modified'),
    }


def record(runner) -> dict | None:
    records = list(getattr(runner, 'ndm_daemons_records', ()))
    controller = None
    kernel = getattr(runner, 'kernel', None)
    backend = getattr(kernel, 'ndm_backend', None) if kernel is not None else None
    if backend is not None:
        controller = backend.daemon_controller.record()
    binding = session_binding(runner)
    if not records:
        return (None if controller is None else
                {'kind': 'ndm_daemons_controller', 'transactions': [],
                 'controller': controller, 'session_binding': binding,
                 'host_state_only': True,
                 'note': ('no host-state-only ndm:u transaction ran; the controller '
                          'state is exactly what its declared birth policy established '
                          '(all-unknown counters for the state-only policy, KNOWN 0 '
                          'counters for the explicit counter-zero policy)')})
    return {'kind': 'ndm_daemons_transactions', 'capacity': RECORD_CAPACITY,
            'count': len(records), 'transactions': records,
            'controller': controller,
            'session_binding': binding,
            'observer_bindings_open': binding_count(runner),
            'host_state_only': True,
            'note': ('deferred stopped-engine transactions of this host-state-only ndm:u '
                     'controller; every reply is the real 8-byte header/Result-0 word '
                     'pair. No daemon process, socket/network or hardware daemon state '
                     'is involved')}
