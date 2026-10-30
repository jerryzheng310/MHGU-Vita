"""Deferred stopped-engine APT:A command 0x55 transaction (SetScreenCapturePostPermission).

The real ARM ``svc #0x32`` code hook only does read-only work:
:func:`request` re-validates the frozen typed plan and the ACTUAL 8 request bytes
in the current thread's TLS command buffer, verifies the original caller's typed
reply-reader bytes, freezes the full architecture + trap + TLS slot geometry,
binds the private strong objects and stops the engine -- it writes no register,
no memory, no mask and no counter.

:func:`apply_transition` runs OUTSIDE ``emu_start`` on the SAME live
Kernel3DS/ThreadManager/UC/ThreadState/TLS slot and performs one linearized
transaction:

1. re-validate the plan against the live trap/bytes/architecture and refuse any
   same-valued clone (kernel / handle namespace / service registry / backend /
   session / peer context / manager map / TLS slot) as ``stale_plan``;
2. take independent live ``boundary_pre`` + opaque recovery context + undo state;
3. apply in source order: absolute shared-module field 0, real 8B reply write +
   fresh readback, kernel-written mask/provenance, transport ``R0=0`` /
   ``PC=svc+4``, then each completion counter exactly once (the request-seen
   charge already made by the accepted SVC entry is preserved, never repeated);
4. take an independent live ``boundary_post`` and require EVERY check to be
   exactly True: the full GP/CPSR/SPSR/CPACR/TPIDRURO/TPIDRURW/VFP architecture
   delta, the 8 reply bytes, both TLS masks, the shared field, all counters, the
   SM registry/semaphore, the group refs/reverse containers, the service mutex,
   every peer context and every manager handle/root/container identity;
5. append ONE bounded operation record, read a fresh ``boundary_final``, verify it
   differs from post only by the appended record and that all strong roots and
   container identities still hold, seal the size and enforce the 64KiB cap;
6. register the native continuation observer (prospective cap checks) and only
   then publish ``committed``/``reply_sent``.

Any failure before that commit is rolled back completely (actual 8B, masks,
module field, counters, model container identities, actual CPU/CP15 context) and
only reports ``transaction_committed=False`` when the rollback itself re-reads
and verifies; a rollback read/verification error can never escape and yields
``None``/``None``. A ``context_restore`` attempt is always wrapped in
``try/finally`` and leaves the exclusive-monitor guard conservatively untrusted.
An observer fault after the commit is a real terminal stop with
``transaction_committed=True``: no rollback and no invented guest step.
"""
from __future__ import annotations

import copy
import hashlib
import json
import struct
from typing import Any, cast
from weakref import WeakKeyDictionary

from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcContext, UcError

import apt_screen_capture_3ds as model
import apt_screen_capture_record as record_bound
import event_wait_retention
import exclusive_boot
import handle_boot
import kernel_3ds
import notification_boot
import service_handles_boot
import thread_boot
import wait_n_block_3ds
import watch_boot

KIND = model.KIND
RECORD_SCHEMA = record_bound.RECORD_SCHEMA
HISTORY_CAPACITY = record_bound.OPERATION_CAPACITY
OBSERVER_CAPACITY = 8
R0 = arm.UC_ARM_REG_R0
PC = arm.UC_ARM_REG_PC
SP = arm.UC_ARM_REG_SP
LR = arm.UC_ARM_REG_LR
SPSR = arm.UC_ARM_REG_SPSR
SVC32_RAW = bytes.fromhex('320000ef')
CONTINUATION_RAW = bytes.fromhex('1eff2fe1')
_MANAGER_CONTAINERS = ('priorities', 'nominal_priorities', 'status', 'waits',
                       'backing_waiters', 'contexts', 'threads', 'exclusive')
_CONSERVED_KEYS = ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                   'resource_backing_sha256', 'physical_pool_sha256',
                   'mutex_registry_sha256', 'tid_allocator')
_COUNTER_KEYS = ('requests_seen', 'requests_received', 'replies_sent',
                 'session_replies_sent', 'server_requests_serviced',
                 'sync_requests_answered', 'screen_capture_commits')


def architecture_snapshot(uc):
    """Full ARM11/VFPv2 projection plus SPSR, every read taken live from this UC."""
    record = thread_boot.snapshot(uc)
    record['spsr'] = uc.reg_read(SPSR)
    return record


def _sha(data) -> str:
    return hashlib.sha256(bytes(data)).hexdigest()


def write_reply_verified(uc, address: int, payload: bytes) -> bytes:
    """Write the reply into real guest memory and require an EXACT readback."""
    uc.mem_write(address, payload)
    readback = bytes(uc.mem_read(address, len(payload)))
    if readback != payload:
        raise RuntimeError('apt_screen_capture_reply_readback_mismatch')
    return readback


def reply_reader_witness(uc, ts, address: int) -> dict:
    """Verify the original typed reply reader from the FROZEN LR; no execution claim.

    The pinned original bytes are ``cmp r0,#0`` / ``blt`` / ``ldr rx,[sp,#imm]`` /
    ``ldr ry,[rx,#4]`` at caller+0/2/4/6. Thumb BLT's PC base is the instruction
    address + 4 (caller+6) plus signed imm8*2, so ``01db`` (imm=1) targets
    caller+8 and exactly skips the two reply loads. Only a real LT conditional
    branch with that exact signed target is accepted: any other condition (SVC
    included), a negative/zero/too-far offset or a different target is refused.
    """
    lr = uc.reg_read(LR)
    sp = uc.reg_read(SP)
    out: dict = {'lr': hex(lr), 'sp': hex(sp), 'ok': False, 'reason': None}
    if not lr & 1:
        out['reason'] = 'apt_screen_capture_caller_not_thumb'
        return out
    caller = lr & ~1
    raw_cmp = watch_boot.read(uc, caller, 2)
    raw_blt = watch_boot.read(uc, caller + 2, 2)
    raw_stack = watch_boot.read(uc, caller + 4, 2)
    raw_reply = watch_boot.read(uc, caller + 6, 2)
    out.update({'caller': hex(caller), 'cmp_bytes': raw_cmp.hex(), 'blt_bytes': raw_blt.hex(),
                'stack_load_bytes': raw_stack.hex(), 'reply_load_bytes': raw_reply.hex()})
    if len(raw_cmp) != 2 or int.from_bytes(raw_cmp, 'little') != 0x2800:
        out['reason'] = 'apt_screen_capture_caller_shape_unverified'
        out['unexpected'] = 'cmp r0,#0 (0x2800) expected at caller+0'
        return out
    if len(raw_blt) != 2:
        out['reason'] = 'apt_screen_capture_caller_shape_unverified'
        return out
    blt = int.from_bytes(raw_blt, 'little')
    # 1101 cond imm8: cond must be 1011 (LT). 0xDxxx also covers SVC/branch-exchange
    # encodings in this space; only 0xDBxx is the real BLT condition.
    out['condition'] = (blt >> 8) & 0xF
    if (blt & 0xFF00) != 0xDB00:
        out['reason'] = 'apt_screen_capture_caller_blt_condition_unverified'
        out['unexpected'] = f'0x{blt:04x} is not a Thumb BLT (0xDBxx)'
        return out
    imm8 = blt & 0xFF
    signed = imm8 if imm8 < 0x80 else imm8 - 0x100
    target = caller + 6 + signed * 2
    out['blt_offset_bytes'] = signed * 2
    out['blt_target'] = hex(target)
    if target != caller + 8:
        out['reason'] = 'apt_screen_capture_caller_blt_target_unverified'
        out['unexpected'] = ('BLT must skip EXACTLY the two reply loads and land on '
                             'caller+8 (the original 01db)')
        return out
    if len(raw_stack) != 2 or len(raw_reply) != 2:
        out['reason'] = 'apt_screen_capture_caller_shape_unverified'
        return out
    stack_load = int.from_bytes(raw_stack, 'little')
    reply_load = int.from_bytes(raw_reply, 'little')
    if (stack_load & 0xF800) != 0x9800:
        out['reason'] = 'apt_screen_capture_caller_shape_unverified'
        out['unexpected'] = 'ldr rx,[sp,#imm] expected at caller+4'
        return out
    frame = (stack_load >> 8) & 0x07
    imm = (stack_load & 0xFF) * 4
    if (reply_load & 0xFE00) != 0x6800 or ((reply_load >> 6) & 0x1F) != 1:
        out['reason'] = 'apt_screen_capture_caller_shape_unverified'
        out['unexpected'] = 'ldr ry,[rx,#4] expected at caller+6'
        return out
    if ((reply_load >> 3) & 0x07) != frame:
        out['reason'] = 'apt_screen_capture_caller_shape_unverified'
        out['unexpected'] = 'reply load base register is not the stack load destination'
        return out
    slot = watch_boot.read(uc, sp + imm, 4)
    out.update({'stack_offset': imm, 'stack_word_hex': slot.hex(),
                'reply_pc': hex(caller + 6), 'destination_register': f'r{reply_load & 0x07}',
                'frame_register': f'r{frame}',
                'blt_skips': ['caller+4 stack load', 'caller+6 reply load'],
                'blt_not_taken_continuation': hex(caller + 4)})
    if len(slot) != 4 or struct.unpack('<I', slot)[0] != address:
        out['reason'] = 'apt_screen_capture_caller_stack_slot_not_command_buffer'
        return out
    out['ok'] = True
    out['typed_dataflow'] = ('bx lr -> cmp r0,#0 -> blt 01db (skip two loads on the '
                             'error path; NOT taken on success) -> '
                             'ldr frame,[sp,#imm] holding the command buffer -> '
                             'ldr dest,[frame,#4]')
    out['note'] = ('bytes verified in the ORIGINAL guest code; this is a shape check, NOT an '
                   'execution claim -- the load execution is proven by the native read hook '
                   'and the following same-owner code hook')
    return out


def _fail(runner, pc, raw, rec, reason, reply_sent: bool | None = False) -> None:
    rec.update({'reply_sent': reply_sent, 'reason': reason})
    runner.srv_ipc_request = rec
    runner.srv_ipc_stop_detail = {'pc': pc, 'bytes': raw.hex(), 'mode': rec.get('mode'),
                                  'svc_immediate': 0x32, 'reason': reason,
                                  'ipc_request': rec, 'reply_sent': reply_sent}
    runner.stop('srv_ipc_failclosed', runner.srv_ipc_stop_detail)


def request(runner, uc, pc, raw, mode, size, rec, answer, session) -> None:
    """Read-only validation inside the real SVC 0x32 hook; then stop the engine."""
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None or kernel.handles is None:
        _fail(runner, pc, raw, rec, 'apt_screen_capture_missing_kernel')
        return
    plan = answer.apt_screen_capture
    if plan is None or not isinstance(uc, Uc):
        _fail(runner, pc, raw, rec, 'apt_screen_capture_missing_plan')
        return
    engine = cast(Any, uc)
    checked = model.prepare(kernel, session, plan.snapshot)
    same_plan = (checked.get('ok') and checked['plan'].address == plan.address
                 and checked['plan'].backend is plan.backend
                 and checked['plan'].kernel is plan.kernel
                 and checked['plan'].session is plan.session
                 and checked['plan'].thread is plan.thread
                 and checked['plan'].manager is plan.manager
                 and checked['plan'].old_value == plan.old_value
                 and checked['plan'].new_value == plan.new_value
                 and checked['plan'].payload == plan.payload)
    if not same_plan or size != 4 or mode != 'arm':
        _fail(runner, pc, raw, rec, checked.get('reason') or 'apt_screen_capture_plan_changed')
        return
    ts = kernel.thread_state
    try:
        if uc.reg_read(PC) != pc or raw != SVC32_RAW or bytes(uc.mem_read(pc, 4)) != SVC32_RAW:
            _fail(runner, pc, raw, rec, 'apt_screen_capture_invalid_live_trap')
            return
        next_raw = bytes(uc.mem_read(pc + 4, 4))
        if engine.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
            _fail(runner, pc, raw, rec, 'apt_screen_capture_current_tls_mismatch')
            return
        if uc.reg_read(R0) != session.handle:
            _fail(runner, pc, raw, rec, 'apt_screen_capture_session_handle_mismatch')
            return
        if next_raw != CONTINUATION_RAW:
            rec['next_raw_hex'] = next_raw.hex()
            _fail(runner, pc, raw, rec, 'apt_screen_capture_unsupported_continuation')
            return
        before_bytes = bytes(uc.mem_read(plan.address, model.DECLARED_SPAN))
    except UcError as error:
        _fail(runner, pc, raw, rec, 'apt_screen_capture_live_scene_unreadable',
              reply_sent=None)
        rec['error'] = record_bound.bounded_error(error)
        return
    if before_bytes != plan.request_bytes:
        _fail(runner, pc, raw, rec, 'apt_screen_capture_request_bytes_changed')
        return
    offset = plan.address - ts.slot_base
    # The strict reader's rule: every request byte must be GUEST-initialized.
    # A byte that was ALSO a previous reply (kernel-written) is still guest input
    # when the guest re-stores it; the union mask is not used to accept an
    # unknown byte.
    if ([ts.initialized[offset + i] for i in range(model.DECLARED_SPAN)]
            != [1] * model.DECLARED_SPAN):
        _fail(runner, pc, raw, rec, 'apt_screen_capture_request_not_fully_guest_known')
        return
    witness = reply_reader_witness(uc, ts, plan.address)
    rec['registers_before'] = handle_boot.registers(uc)
    rec['request'] = {'address': hex(plan.address), 'bytes_hex': before_bytes.hex(),
                      'words': [hex(w) for w in struct.unpack('<II', before_bytes)],
                      'declared_span': plan.declared_span,
                      'fully_guest_known': True}
    rec['native_reply_reader'] = witness
    rec['trap'] = {'pc': pc, 'raw_hex': raw.hex(), 'next_raw_hex': next_raw.hex(),
                   'mode': mode, 'size': size}
    if not witness['ok']:
        _fail(runner, pc, raw, rec, witness['reason'])
        return
    try:
        plan.architecture = architecture_snapshot(uc)
        plan.trap_pc = pc
        plan.trap_raw = raw.hex()
        plan.trap_next_raw = next_raw.hex()
        plan.frozen_lr = uc.reg_read(LR)
        plan.frozen_sp = uc.reg_read(SP)
        model.bind_runtime(plan, uc, runner)
    except Exception as error:  # noqa: BLE001 - an unreadable scene is a refusal
        _fail(runner, pc, raw, rec, 'apt_screen_capture_scene_capture_failed',
              reply_sent=None)
        rec['error'] = record_bound.bounded_error(error)
        return
    runner._pending_screen_capture = {'kind': KIND, 'plan': plan, 'uc': uc, 'pc': pc,
                                      'raw': raw.hex(), 'session': session, 'rec': rec}
    uc.emu_stop()


def _root_failures(kernel, uc, plan, runner, values=True):
    """Strong-root identity/value failures against the private staged bindings."""
    try:
        live = model.roots(kernel, plan.session, uc=uc, runner=runner)
        return model.root_mismatches(plan.bindings, live, values=values)
    except Exception as error:  # noqa: BLE001 - unreadable roots are not intact
        return ['roots_read=' + record_bound.bounded_error(error)]


def _mask_record(ts) -> dict:
    offset = model.COMMAND_BUFFER_OFFSET
    return {
        'initialized_sha256': _sha(ts.initialized),
        'kernel_written_sha256': _sha(ts.kernel_written),
        'initialized_bytes': sum(ts.initialized),
        'kernel_written_bytes': sum(ts.kernel_written),
        'reply_guest_mask': list(ts.initialized[offset:offset + model.DECLARED_SPAN]),
        'reply_kernel_mask': list(ts.kernel_written[offset:offset + model.DECLARED_SPAN]),
        'kernel_writes': copy.deepcopy(ts.kernel_writes),
    }


def _module_record(backend) -> dict:
    return {'field': backend.screen_capture_post_permission,
            'commits': backend.screen_capture_commits}


def _counters(kernel, session, backend) -> dict:
    server_session = getattr(session, 'server_session', None)
    return {'requests_seen': session.requests_seen,
            'requests_received': backend.requests_received,
            'replies_sent': backend.replies_sent,
            'session_replies_sent': session.replies_sent,
            'server_requests_serviced': (server_session.requests_serviced
                                         if server_session is not None else None),
            'sync_requests_answered': kernel.sync_requests_answered,
            'screen_capture_commits': backend.screen_capture_commits}


def _sm_record(registry):
    if registry is None:
        return None
    record = registry.as_record()
    return {'sha256': _sha(json.dumps(record, sort_keys=True).encode()),
            'records': [{'pid': item.get('pid'),
                         'notification_enabled': item.get('notification_enabled'),
                         'queue_count': item.get('queue_count'),
                         'subscribed_count': item.get('subscribed_count')}
                        for item in record.get('records') or ()]}


def _mutex_record(backing):
    if backing is None:
        return None
    return {'object_key': 'service:APT_U:Lock',
            'owner_thread_id': (backing.holding_owner.thread_id
                                if backing.holding_owner is not None else None),
            'owner_identity': (id(backing.holding_owner)
                               if backing.holding_owner is not None else None),
            'recursion': backing.recursion, 'priority': backing.priority,
            'guest_refs': backing.guest_refs, 'service_owned': backing.service_owned,
            'destroyed': backing.destroyed, 'waiters': len(backing.waiters)}


def _slot_digest(uc, thread, plan):
    """Opaque TLS slot digest with the transaction's own 8B reply range excluded."""
    data = bytearray(uc.mem_read(thread.slot_base, thread.slot_size))
    if thread is plan.thread:
        offset = plan.address - thread.slot_base
        data[offset:offset + model.DECLARED_SPAN] = b'\x00' * model.DECLARED_SPAN
    return _sha(bytes(data))


def _peer_record(runner, uc, manager, plan):
    peers = {}
    for tid, thread in manager.threads.items():
        wait = manager.waits.get(tid)
        entry = {
            'thread_identity': id(thread), 'priority': manager.priorities.get(tid),
            'nominal_priority': manager.nominal_priorities.get(tid),
            'status': manager.status.get(tid), 'slot_base': thread.slot_base,
            'slot_index': thread.slot_index, 'slot_size': thread.slot_size,
            'tls_opaque_sha256': _slot_digest(uc, thread, plan),
            'held_identities': sorted(id(item) for item in thread.held_mutexes),
            'pending_identities': sorted(id(item) for item in thread.pending_mutexes),
            'wait_identity': id(wait) if wait is not None else None,
            'context_identity': id(manager.contexts.get(tid)),
            'context_sha256': (None if manager.contexts.get(tid) is None
                               else _sha(manager.contexts[tid])),
            'refs': [], 'backings': [], 'reverse': [],
        }
        if isinstance(wait, wait_n_block_3ds.GroupEventWaitState):
            entry['refs'] = [id(item) for item in wait.refs]
            entry['backings'] = [id(item) for item in wait.backings]
            entry['reverse'] = [{'backing_identity': id(item),
                                 'waiters_identity': id(manager.backing_waiters.get(item)),
                                 'waiter_ids': sorted(id(v) for v in
                                                      (manager.backing_waiters.get(item) or {}).values())}
                                for item in wait.backings]
        elif wait is not None:
            backing = getattr(wait, 'backing', None)
            entry['backings'] = [id(backing)]
            entry['reverse'] = [{'backing_identity': id(backing),
                                 'waiters_identity': id(manager.backing_waiters.get(backing)),
                                 'waiter_ids': sorted(id(v) for v in
                                                      (manager.backing_waiters.get(backing) or {}).values())}]
        peers[str(tid)] = entry
    return peers


def _group_retentions(manager, plan):
    """Retentions from the ACTUAL validated group wait state, never from JSON."""
    bindings = plan.bindings
    peers = bindings.get('peers') if isinstance(bindings, dict) else None
    if not isinstance(peers, dict):
        raise TypeError('screen capture plan has no strong peer bindings')
    retentions = {}
    for tid, peer in peers.items():
        if type(tid) is not int:
            raise RuntimeError('strong peer tid is not an integer')
        state = peer.get('wait')
        if not isinstance(state, wait_n_block_3ds.GroupEventWaitState):
            continue
        if manager.waits.get(tid) is not state:
            raise RuntimeError('group wait is not the live ThreadManager wait')
        for index, backing in enumerate(state.backings):
            retentions[str(index)] = event_wait_retention.count(backing)
    return retentions


def boundary_snapshot(runner, uc, plan) -> dict:
    """Bounded, cycle-free live boundary; only primitives, ids and hashes."""
    kernel = plan.kernel
    manager = plan.manager
    shared = notification_boot.conserved_state(runner, uc)
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    semaphore = None
    if registry is not None and kernel.process_identity is not None:
        process_record = registry.records.get(kernel.process_identity.pid)
        semaphore = process_record.semaphore if process_record is not None else None
    handles = kernel.handles
    ts = plan.thread
    scope = runner.watch_scope
    stack_word = watch_boot.read(uc, plan.frozen_sp + 4, 4)
    return {
        'stable': {
            'conserved': {key: shared.get(key) for key in _CONSERVED_KEYS},
            'handles': {'created': handles.created, 'closed': handles.closed,
                        'open': handles.open_count, 'next_handle': handles._next_handle,
                        'objects': [{'handle': key, 'type': type(ref).__name__,
                                     'identity': id(ref), 'closed': ref.closed,
                                     'backing_identity': (id(ref.backing)
                                                          if getattr(ref, 'backing', None) is not None
                                                          else None)}
                                    for key, ref in sorted(handles.objects.items())]},
            'sm_registry': _sm_record(registry),
            'sm_semaphore_identity': id(semaphore) if semaphore is not None else None,
            'peers': _peer_record(runner, uc, manager, plan),
            'guest_memory': {'thread_tls_sha256': {str(tid): _slot_digest(uc, thread, plan)
                                                   for tid, thread in manager.threads.items()},
                             'reply_range_excluded': [hex(plan.address),
                                                      hex(plan.address + model.DECLARED_SPAN)]},
            'archives': {str(tid): _sha(context) for tid, context in
                         manager.creation_context_archives_by_child.items()},
            'service_mutex': _mutex_record(plan.backend.lock),
            'module_field': _module_record(plan.backend),
            'masks': _mask_record(ts),
            'counters': _counters(kernel, plan.session, plan.backend),
            'blocked_threads': service_handles_boot.blocked_state(kernel, uc),
            'stack_slot': {'address': hex(plan.frozen_sp + 4), 'bytes_hex': stack_word.hex()},
            'tls_provenance': runner._tls_provenance(ts),
            'reply_bytes_hex': watch_boot.read(uc, plan.address, model.DECLARED_SPAN).hex(),
        },
        'scheduler': {
            'current_id': manager.current_id,
            'kernel_thread_id': ts.thread_id,
            'kernel_thread_identity': id(ts),
            'active_thread_identity': id(kernel.thread_state),
            'status': dict(manager.status),
            'priorities': dict(manager.priorities),
            'nominal_priorities': dict(manager.nominal_priorities),
            'waits': {str(tid): getattr(wait, 'wait_kind', 'single_backing')
                      for tid, wait in manager.waits.items()},
            'contexts': {str(tid): id(context) for tid, context in manager.contexts.items()},
            'retentions': _group_retentions(manager, plan),
            'candidate_threads': sorted(manager.call_candidates_by_thread),
        },
        'observations': {
            'records': len(getattr(runner, 'apt_screen_capture_calls', ())),
            'handled_svcs': len(runner.handled_svcs),
            'count': runner.count,
            'events': len(runner.events),
            'watch_owner': scope.owner_thread_id,
            'watch_active': len(scope.active),
            'exclusive_generation': manager.exclusive_generation,
            'exclusive_thread': manager.exclusive.get('thread_id'),
            'exclusive_trusted': manager.exclusive.get('trusted'),
            'exclusive_reason': manager.exclusive.get('reason'),
        },
        'cpu_architecture': architecture_snapshot(uc),
    }


def boundary_checks(pre, post, plan, roots_ok) -> dict:
    """Exact memory/mask/model/counter/CPU delta plus unchanged everything else."""
    stable_keys = [key for key in pre['stable'] if key not in
                   ('masks', 'module_field', 'counters', 'reply_bytes_hex',
                    'tls_provenance')]
    components = {key: pre['stable'][key] == post['stable'][key] for key in stable_keys}
    before_masks, after_masks = pre['stable']['masks'], post['stable']['masks']
    kernel_writes_added = after_masks['kernel_writes'][len(before_masks['kernel_writes']):]
    expected_new_marks = (0 if all(before_masks['reply_kernel_mask'])
                          else model.DECLARED_SPAN)
    mask_delta = (after_masks['initialized_sha256'] == before_masks['initialized_sha256']
                  and after_masks['reply_guest_mask'] == [1] * model.DECLARED_SPAN
                  and after_masks['reply_kernel_mask'] == [1] * model.DECLARED_SPAN
                  and after_masks['kernel_written_bytes']
                  == before_masks['kernel_written_bytes'] + expected_new_marks
                  and len(kernel_writes_added) == 1
                  and kernel_writes_added[0].get('newly_marked_bytes') == expected_new_marks
                  and kernel_writes_added[0].get('size') == model.DECLARED_SPAN
                  and kernel_writes_added[0].get('address') == hex(plan.address))
    before_module, after_module = pre['stable']['module_field'], post['stable']['module_field']
    module_delta = (after_module['field'] == plan.new_value
                    and type(after_module['field']) is int
                    and after_module['commits'] == before_module['commits'] + 1
                    and (before_module['field'] is None or before_module['field'] == 0))
    before_counters, after_counters = pre['stable']['counters'], post['stable']['counters']
    counter_delta = (after_counters['requests_seen'] == before_counters['requests_seen']
                     and all(after_counters[key] == before_counters[key] + 1
                             for key in _COUNTER_KEYS if key != 'requests_seen'))
    expected_arch = copy.deepcopy(pre['cpu_architecture'])
    expected_arch['gpr']['r0'] = model.RESULT_SUCCESS
    expected_arch['gpr']['pc'] = plan.trap_pc + 4
    return {'stable_components': components,
            'stable_fields_equal': all(components.values()),
            'reply_bytes_exact': post['stable']['reply_bytes_hex'] == plan.payload.hex(),
            'mask_exact_delta': mask_delta,
            'module_exact_delta': module_delta,
            'counter_exact_delta': counter_delta,
            'scheduler_unchanged': post['scheduler'] == pre['scheduler'],
            'observations_unchanged': post['observations'] == pre['observations'],
            'cpu_exact_two_register_delta': post['cpu_architecture'] == expected_arch,
            'strong_roots_intact': roots_ok is True}


def _operation_record(plan, pre, post, checks, operation_index, readback, witness,
                      marked) -> dict:
    ts = plan.thread
    return {
        'kind': KIND, 'record_schema': RECORD_SCHEMA,
        'operation_index': operation_index,
        'field': model.FIELD_NAME,
        'command_id': model.COMMAND_ID,
        'trap': {'pc': plan.trap_pc, 'raw_hex': plan.trap_raw,
                 'next_raw_hex': plan.trap_next_raw, 'mode': 'arm', 'size': 4},
        'owner_thread_id': ts.thread_id,
        'slot': {'base': ts.slot_base, 'index': ts.slot_index, 'size': ts.slot_size},
        'request': {'address': hex(plan.address), 'bytes_hex': plan.request_bytes.hex(),
                    'header': hex(model.REQUEST_HEADER), 'parameter': model.SUPPORTED_INPUT,
                    'guest_known_bytes': model.DECLARED_SPAN},
        'reply': {'payload_hex': plan.payload.hex(), 'readback_hex': readback.hex(),
                  'header': hex(model.REPLY_HEADER),
                  'service_result': model.RESULT_SUCCESS,
                  'written_to_guest_memory': True,
                  'kernel_written_bytes_newly_marked': marked,
                  'reply_range_kernel_written_bytes': model.DECLARED_SPAN,
                  'request_and_reply_bytes_identical': plan.request_bytes == plan.payload,
                  'transport_result': 0,
                  'transport_and_service_result_proven_separately': True},
        'transport_result': 0,
        'service_result': model.RESULT_SUCCESS,
        'bound_pid_after': hex(plan.server_session.bound_pid),
        'module_field': {'name': model.FIELD_NAME,
                         'before': None if plan.old_value is None else hex(plan.old_value),
                         'after': hex(plan.new_value),
                         'before_known': plan.old_value is not None,
                         'after_known': True,
                         'assignment_is_absolute': True,
                         'depends_on_previous_value': False,
                         'module_shared_across_sessions': True,
                         'source_order': 'field assignment precedes the reply builder'},
        'native_reply_reader': copy.deepcopy(witness),
        'graph': {
            'kernel_identity': id(plan.kernel),
            'handle_namespace_identity': id(plan.handles),
            'service_registry_identity': id(plan.kernel.service_registry),
            'transport_identity': id(plan.transport),
            'backend_identity': id(plan.backend),
            'session_identity': id(plan.session),
            'server_session_identity': id(plan.server_session),
            'manager_identity': id(plan.manager),
            'thread_identity': id(plan.thread),
            'slot_geometry': [ts.slot_base, ts.slot_index, ts.slot_size],
            'peer_contexts': {str(tid): id(peer.get('context'))
                              for tid, peer in (plan.bindings.get('peers') or {}).items()},
            'peer_waits': {str(tid): id(peer.get('wait'))
                           for tid, peer in (plan.bindings.get('peers') or {}).items()},
            'note': ('actual live object identities only; no original object is serialized, '
                     'and a same-valued clone is refused before this record exists'),
        },
        'boundary_pre': pre, 'boundary_post': post, 'boundary_checks': checks,
        'observers': [{
            'thread_id': ts.thread_id,
            'expected_initial_pc': plan.trap_pc + 4,
            'expected_initial_raw_hex': CONTINUATION_RAW.hex(),
            'expected_initial_mode': 'arm',
            'expected_caller_pc': int(witness['caller'], 16),
            'expected_caller_bytes': {'cmp': witness['cmp_bytes'], 'blt': witness['blt_bytes'],
                                      'stack_load': witness['stack_load_bytes'],
                                      'reply_load': witness['reply_load_bytes']},
            'instructions': [], 'reads': [], 'blt': None,
            'same_owner_verified': False,
            'native_guest_executed_by_owner': False,
            'native_execution_witness': 'incomplete_not_witnessed',
            'binding': ('strong live Kernel3DS + ThreadManager + this UC + current '
                        'ThreadState + frozen TLS slot/TPIDRURO geometry'),
        }],
    }


def _snapshot_state(runner, plan, uc):
    """Capture live containers/observations AND their contents for a faithful undo."""
    kernel = plan.kernel
    manager = plan.manager
    ts = plan.thread
    containers = {}
    for name in _MANAGER_CONTAINERS:
        container = getattr(manager, name)
        containers[name] = (container, dict(container))
    inner = {}
    for backing, waiters in manager.backing_waiters.items():
        inner[id(backing)] = (backing, waiters, dict(waiters))
    records = getattr(runner, 'apt_screen_capture_calls', None)
    observers = _OBSERVERS.get(runner)
    root_slots = [(runner, 'kernel', kernel)]

    def capture(owner, attr):
        root_slots.append((owner, attr, getattr(owner, attr, None)))

    capture(kernel, 'handles')
    capture(kernel, 'thread_manager')
    capture(kernel, 'service_registry')
    capture(kernel, 'named_ports')
    handles = kernel.handles
    if handles is not None:
        capture(handles, 'objects')
        capture(handles, '_next_handle')
        capture(handles, 'created')
        capture(handles, 'closed')
    transport = plan.transport
    if transport is not None:
        capture(transport, 'server_backend')
    return {
        'containers': containers, 'inner': inner, 'root_slots': root_slots,
        'records': (records, None if records is None else list(records)),
        'observers': (observers, None if observers is None else list(observers)),
        'current_id': manager.current_id, 'thread_state': kernel.thread_state,
        'exclusive_generation': manager.exclusive_generation,
        'exclusive_pending': manager.exclusive_pending,
        'events': (runner.events, list(runner.events)),
        'watch_owner': runner.watch_scope.owner_thread_id,
        'watch_active': len(runner.watch_scope.active),
        'module': (plan.backend.screen_capture_post_permission,
                   plan.backend.screen_capture_commits),
        'counters': _counters(kernel, plan.session, plan.backend),
        'masks': (bytes(ts.initialized), bytes(ts.kernel_written),
                  copy.deepcopy(ts.kernel_writes)),
        'plan_committed': plan.committed,
    }


def _restore_state(runner, plan, undo):
    """Restore the live graph/roots; returns ``(restored, bounded_error)``, never raises."""
    kernel = plan.kernel
    manager = plan.manager
    ts = plan.thread
    try:
        for name in _MANAGER_CONTAINERS:
            container, contents = undo['containers'][name]
            if getattr(manager, name) is not container:
                setattr(manager, name, container)
            container.clear()
            container.update(contents)
        for backing_key, waiters, contents in undo['inner'].values():
            if manager.backing_waiters.get(backing_key) is not waiters:
                manager.backing_waiters[backing_key] = waiters
            waiters.clear()
            waiters.update(contents)
        records, record_contents = undo['records']
        if records is None:
            if hasattr(runner, 'apt_screen_capture_calls'):
                del runner.apt_screen_capture_calls
        else:
            if getattr(runner, 'apt_screen_capture_calls', None) is not records:
                runner.apt_screen_capture_calls = records
            records.clear()
            records.extend(record_contents)
        observers, observer_contents = undo['observers']
        if observers is None:
            _OBSERVERS.pop(runner, None)
        else:
            if _OBSERVERS.get(runner) is not observers:
                _OBSERVERS[runner] = observers
            observers[:] = observer_contents
        manager.current_id = undo['current_id']
        kernel.thread_state = undo['thread_state']
        manager.exclusive_generation = undo['exclusive_generation']
        manager.exclusive_pending = undo['exclusive_pending']
        events, event_contents = undo['events']
        if runner.events is not events:
            runner.events = events
        events.clear()
        events.extend(event_contents)
        runner.watch_scope.owner_thread_id = undo['watch_owner']
        plan.backend.screen_capture_post_permission = undo['module'][0]
        plan.backend.screen_capture_commits = undo['module'][1]
        before_initialized, before_kernel_written, before_writes = undo['masks']
        ts.initialized[:] = before_initialized
        ts.kernel_written[:] = before_kernel_written
        ts.kernel_writes[:] = before_writes
        server_session = getattr(plan.session, 'server_session', None)
        counters = undo['counters']
        plan.session.requests_seen = counters['requests_seen']
        plan.backend.requests_received = counters['requests_received']
        plan.backend.replies_sent = counters['replies_sent']
        plan.session.replies_sent = counters['session_replies_sent']
        if server_session is not None:
            server_session.requests_serviced = counters['server_requests_serviced']
        kernel.sync_requests_answered = counters['sync_requests_answered']
        plan.committed = undo['plan_committed']
        for owner, attr, original in undo['root_slots']:
            if getattr(owner, attr, None) is not original:
                setattr(owner, attr, original)
    except Exception as error:  # noqa: BLE001 - restoration cannot be attested
        return False, record_bound.bounded_error(error)
    try:
        restored = _restore_state_checks(runner, plan, undo)
    except Exception as error:  # noqa: BLE001 - a verification error is NOT a restore
        return False, 'verification=' + record_bound.bounded_error(error)
    return restored, (None if restored else 'verification_mismatch')


def _restore_state_checks(runner, plan, undo):
    kernel = plan.kernel
    manager = plan.manager
    ts = plan.thread
    counters = undo['counters']
    checks = {
        'containers': all(getattr(manager, name) is undo['containers'][name][0]
                          and getattr(manager, name) == undo['containers'][name][1]
                          for name in _MANAGER_CONTAINERS),
        'inner': all(manager.backing_waiters.get(backing_key) is waiters and waiters == contents
                     for backing_key, waiters, contents in undo['inner'].values()),
        'records': (undo['records'][0] is None
                    or (getattr(runner, 'apt_screen_capture_calls', None) is undo['records'][0]
                        and runner.apt_screen_capture_calls == undo['records'][1])),
        'observers': (_OBSERVERS.get(runner) is None if undo['observers'][0] is None
                      else (_OBSERVERS.get(runner) is undo['observers'][0]
                            and list(_OBSERVERS.get(runner, ())) == undo['observers'][1])),
        'module': (plan.backend.screen_capture_post_permission == undo['module'][0]
                   and plan.backend.screen_capture_commits == undo['module'][1]),
        'masks': (bytes(ts.initialized) == undo['masks'][0]
                  and bytes(ts.kernel_written) == undo['masks'][1]
                  and ts.kernel_writes == undo['masks'][2]),
        'counters': (_counters(kernel, plan.session, plan.backend) == counters),
        'scheduler': (manager.current_id == undo['current_id']
                      and kernel.thread_state is undo['thread_state']
                      and manager.exclusive_generation == undo['exclusive_generation']
                      and manager.exclusive_pending == undo['exclusive_pending']),
        'events': list(runner.events) == undo['events'][1],
        'root_slots': all(getattr(owner, attr, None) is original
                          for owner, attr, original in undo['root_slots']),
        'kernel_identity': (runner.kernel is plan.kernel
                            and kernel.thread_manager is plan.manager),
        'plan': plan.committed is undo['plan_committed'],
    }
    return all(checks.values())


def _restore_cpu(uc, manager, plan, recovery, pre):
    """Restore/verify the CPU inside a fully protected recovery stage (never raises)."""
    trap = pre.get('cpu_architecture') if isinstance(pre, dict) else None
    if not isinstance(trap, dict):
        return False, 'trap_snapshot_unavailable', False, 'boundary_pre has no cpu_architecture'
    errors = []
    try:
        if architecture_snapshot(uc) == trap:
            return True, 'verified_unchanged', False, None
    except Exception as error:  # noqa: BLE001 - unreadable scene is unconfirmed
        errors.append('read_before=' + record_bound.bounded_error(error))
    try:
        uc.reg_write(R0, trap['gpr']['r0'])
        uc.reg_write(PC, trap['gpr']['pc'])
    except Exception as error:  # noqa: BLE001 - keep trying the opaque restore
        errors.append('register_restore=' + record_bound.bounded_error(error))
    try:
        if architecture_snapshot(uc) == trap:
            return True, 'verified_register_restore', False, None
    except Exception as error:  # noqa: BLE001
        errors.append('read_after_registers=' + record_bound.bounded_error(error))
    attempted = False
    try:
        try:
            uc.context_restore(recovery)
        finally:
            attempted = True
            exclusive_boot.context_loaded(
                manager, plan.thread.thread_id,
                'apt screen capture rollback context restore attempted; monitor clear unverified')
        for restore in (lambda: uc.cpr_write(15, 0, 13, 0, 3, 0, False, trap['tpidruro']),
                        lambda: uc.cpr_write(15, 0, 13, 0, 2, 0, False, trap['tpidrurw']),
                        lambda: uc.cpr_write(15, 0, 1, 0, 2, 0, False, trap['cpacr']),
                        lambda: uc.reg_write(SPSR, trap['spsr'])):
            try:
                restore()
            except Exception as error:  # noqa: BLE001 - continue restoring the rest
                errors.append('cp15_restore=' + record_bound.bounded_error(error))
        try:
            restored = architecture_snapshot(uc) == trap
        except Exception as error:  # noqa: BLE001 - unreadable readback is never True
            errors.append('read_after_context=' + record_bound.bounded_error(error))
            restored = False
        return (restored, 'verified_restored' if restored else 'readback_mismatch',
                attempted, _recovery_detail(errors))
    except Exception as restore_error:  # noqa: BLE001 - CPU restore unconfirmed
        errors.append('context_restore=' + record_bound.bounded_error(restore_error))
        try:
            restored = architecture_snapshot(uc) == trap
        except Exception as read_error:  # noqa: BLE001
            errors.append('read_after_context=' + record_bound.bounded_error(read_error))
            restored = False
        return (restored, 'verified_after_partial_restore' if restored else 'restore_failed',
                attempted, _recovery_detail(errors))


def _recovery_detail(errors):
    if not errors:
        return None
    return record_bound.bounded_text('; '.join(errors))


def _seal_record_size(record):
    """Record the honest serialized size at commit (converges; value is a small int)."""
    linearization = record.get('linearization')
    if not isinstance(linearization, dict):
        return None
    size = None
    for _ in range(4):
        measured = record_bound.record_bytes(record)
        if size == measured:
            break
        size = measured
        linearization['record_serialized_bytes_before_observers'] = size
    return size


def _checkpoint(stage):
    """Fault-injection boundary; never touches model or CPU."""


def apply_transition(runner, uc):
    """Stopped-engine transaction: validate, write model+memory+CPU, verify, record, or roll back."""
    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND, 'guest_resumed': False,
                'terminal': True, **extra}

    pending = getattr(runner, '_pending_screen_capture', None)
    runner._pending_screen_capture = None
    if (not isinstance(pending, dict) or pending.get('kind') != KIND
            or pending.get('uc') is not uc or pending.get('raw') != SVC32_RAW.hex()):
        return fail('invalid_apt_screen_capture_plan', transaction_committed=False,
                    reply_sent=False)
    kernel = runner.kernel
    plan = pending['plan']
    session = pending['session']
    rec = pending['rec']
    if kernel is not plan.kernel or kernel.thread_manager is not plan.manager:
        return fail('stale_plan', transaction_committed=False, reply_sent=False)
    try:
        live_arch = architecture_snapshot(uc)
        if (live_arch != plan.architecture or uc.reg_read(PC) != pending['pc']
                or bytes(uc.mem_read(pending['pc'], 4)) != SVC32_RAW
                or bytes(uc.mem_read(pending['pc'] + 4, 4)) != CONTINUATION_RAW
                or bytes(uc.mem_read(plan.address, model.DECLARED_SPAN)) != plan.request_bytes):
            return fail('invalid_live_trap', transaction_committed=False, reply_sent=False)
        fresh = model.prepare(kernel, session, plan.snapshot)
    except Exception as error:  # noqa: BLE001 - malformed live graph is a refusal
        return fail('stale_plan', transaction_committed=False, reply_sent=False,
                    error=record_bound.bounded_error(error))
    if not fresh.get('ok'):
        return fail('stale_plan', transaction_committed=False, reply_sent=False,
                    detail=fresh.get('reason'))
    fresh_plan = fresh['plan']
    model.bind_runtime(fresh_plan, uc, runner)
    root_failures = model.root_mismatches(plan.bindings, fresh_plan.bindings)
    if root_failures:
        return fail('stale_plan', transaction_committed=False, reply_sent=False,
                    binding_failures=root_failures[:8])
    same = (fresh_plan.thread is plan.thread and fresh_plan.manager is plan.manager
            and fresh_plan.backend is plan.backend and fresh_plan.session is plan.session
            and fresh_plan.address == plan.address
            and fresh_plan.old_value == plan.old_value
            and fresh_plan.new_value == plan.new_value
            and fresh_plan.payload == plan.payload)
    if not same:
        return fail('stale_plan', transaction_committed=False, reply_sent=False)
    pre_root_failures = _root_failures(kernel, uc, plan, runner)
    if pre_root_failures:
        return fail('stale_plan', transaction_committed=False, reply_sent=False,
                    binding_failures=pre_root_failures[:8])
    try:
        pre = boundary_snapshot(runner, uc, plan)
    except Exception as error:  # noqa: BLE001 - observation precedes any write
        return fail('apt_screen_capture_precommit_observation_failed',
                    transaction_committed=False, reply_sent=False,
                    error=record_bound.bounded_error(error))
    try:
        recovery = uc.context_save()
        if not isinstance(recovery, UcContext):
            raise TypeError('invalid saved context')
        undo = _snapshot_state(runner, plan, uc)
        if architecture_snapshot(uc) != pre['cpu_architecture']:
            raise RuntimeError('live CPU changed during recovery capture')
    except Exception as error:  # noqa: BLE001 - nothing was written yet
        return fail('apt_screen_capture_recovery_capture_failed',
                    transaction_committed=False, reply_sent=False,
                    restoration_confirmed=False, error=record_bound.bounded_error(error))
    ts = plan.thread
    backend = plan.backend
    manager = plan.manager
    before_bytes = plan.request_bytes
    stage = 'model_field'
    memory_attempted = False
    try:
        # Source order: the absolute field assignment comes BEFORE the reply builder.
        backend.screen_capture_post_permission = plan.new_value
        _checkpoint('model_field')
        stage = 'memory'
        memory_attempted = True
        readback = write_reply_verified(uc, plan.address, plan.payload)
        _checkpoint('memory_write')
        before_marked = sum(ts.kernel_written[plan.address - ts.slot_base:
                                               plan.address - ts.slot_base + model.DECLARED_SPAN])
        marked = ts.record_kernel_write(
            plan.address, model.DECLARED_SPAN,
            'APT:A SetScreenCapturePostPermission 8B reply header+Result0 (0x55)',
            pending['pc'])
        if not all(ts.kernel_written[plan.address - ts.slot_base:
                                     plan.address - ts.slot_base + model.DECLARED_SPAN]):
            raise RuntimeError('the 8 reply bytes are not kernel-written after the write')
        if marked != model.DECLARED_SPAN - before_marked:
            raise RuntimeError('kernel-written mask delta is not the exact new reply bytes')
        _checkpoint('mask_mark')
        stage = 'cpu'
        expected = copy.deepcopy(pre['cpu_architecture'])
        expected['gpr']['r0'] = model.RESULT_SUCCESS
        expected['gpr']['pc'] = pending['pc'] + 4
        uc.reg_write(R0, model.RESULT_SUCCESS)
        _checkpoint('cpu_r0')
        uc.reg_write(PC, pending['pc'] + 4)
        _checkpoint('cpu_pc')
        if architecture_snapshot(uc) != expected:
            raise RuntimeError('screen capture return architecture readback mismatch')
        stage = 'counters'
        backend.requests_received += 1
        _checkpoint('counter_requests_received')
        backend.replies_sent += 1
        _checkpoint('counter_replies_sent')
        session.replies_sent += 1
        _checkpoint('counter_session_replies')
        session.server_session.requests_serviced += 1
        _checkpoint('counter_server_serviced')
        kernel.sync_requests_answered += 1
        _checkpoint('counter_sync_answered')
        backend.screen_capture_commits += 1
        _checkpoint('counter_commits')
        stage = 'post_observe'
        post_root_failures = _root_failures(kernel, uc, plan, runner, values=False)
        post = boundary_snapshot(runner, uc, plan)
        checks = boundary_checks(pre, post, plan, not post_root_failures)
        if post_root_failures:
            raise RuntimeError('strong roots replaced during the transaction: '
                               + ','.join(post_root_failures[:8]))
        if not all(value is True for key, value in checks.items() if key != 'stable_components'):
            raise RuntimeError('screen capture boundary invariant failed: '
                               + str({key: value for key, value in checks.items()
                                      if value is not True}))
        if not all(checks['stable_components'].values()):
            raise RuntimeError('screen capture touched a stable component')
        _checkpoint('post_observe')
        stage = 'record'
        operations = getattr(runner, 'apt_screen_capture_calls', None)
        if operations is None:
            runner.apt_screen_capture_calls = operations = []
        if len(operations) >= HISTORY_CAPACITY:
            raise RuntimeError('screen capture operation record capacity exceeded')
        record = _operation_record(plan, pre, post, checks, len(operations), readback,
                                   pending['rec']['native_reply_reader'], marked)
        _checkpoint('record')
        operations.append(record)
        stage = 'linearization'
        final_cpu = architecture_snapshot(uc)
        if final_cpu != post['cpu_architecture']:
            raise RuntimeError('post-record CPU changed')
        final_root_failures = _root_failures(kernel, uc, plan, runner, values=False)
        final = boundary_snapshot(runner, uc, plan)
        final_observations = dict(final['observations'])
        final_observations['records'] = final_observations['records'] - 1
        if (any(post[key] != final[key] for key in ('stable', 'scheduler', 'cpu_architecture'))
                or post['observations'] != final_observations):
            raise RuntimeError('post-record boundary changed')
        if final_root_failures:
            raise RuntimeError('strong roots changed after the record append: '
                               + ','.join(final_root_failures[:8]))
        if not all(getattr(manager, name) is undo['containers'][name][0]
                   for name in _MANAGER_CONTAINERS):
            raise RuntimeError('post-record container identity changed')
        record['boundary_final'] = record_bound.final_readback(
            final, post, appended_index=len(operations) - 1, hook_count=runner.count)
        record['final_cpu'] = final_cpu
        record['counts'] = {'operations_at_commit': len(operations),
                            'capacity': HISTORY_CAPACITY,
                            'handled_svcs_before': final['observations']['handled_svcs'],
                            'hook_count_at_commit': runner.count}
        _checkpoint('linearization')
        record['linearization'] = {
            'post_record_boundary_verified': True, 'post_record_cpu_verified': True,
            'container_identities_verified': True, 'strong_roots_verified': True,
            'observer_capacity_policy_verified': True,
            'record_appended_before_verification_withdrawable': True,
            'record_cap_bytes': record_bound.MAX_RECORD_BYTES,
            'observer_capacity_policy': record_bound.OBSERVER_CAPACITY_POLICY,
        }
        _seal_record_size(record)
        if not record_bound.within_commit_bound(record):
            raise RuntimeError('screen capture operation record exceeds the 64KiB bound '
                               f'(bytes={record_bound.record_bytes(record)} '
                               f'cap={record_bound.MAX_RECORD_BYTES} '
                               f'headroom={record_bound.OBSERVER_HEADROOM_BYTES})')
        _register_observer(runner, record, plan, uc)
        _checkpoint('observer')
        stage = 'commit'
        plan.committed = True
        _checkpoint('commit')
        committed = True
    except Exception as error:  # noqa: BLE001 - unified rollback for every failure stage
        bounded = record_bound.bounded_error(error)
        rollback_errors = []
        memory_restored = None
        if memory_attempted:
            try:
                uc.mem_write(plan.address, before_bytes)
                memory_restored = bytes(uc.mem_read(plan.address, model.DECLARED_SPAN)) == before_bytes
                if not memory_restored:
                    rollback_errors.append('reply restoration readback mismatch')
            except Exception as restore_error:  # noqa: BLE001 - rollback must not escape
                rollback_errors.append('reply restoration: '
                                       + record_bound.bounded_error(restore_error))
                memory_restored = False
        else:
            memory_restored = True
        model_restored, state_error = False, None
        try:
            model_restored, state_error = _restore_state(runner, plan, undo)
        except Exception as rollback_error:  # noqa: BLE001 - rollback must not escape
            rollback_errors.append('restore_state=' + record_bound.bounded_error(rollback_error))
        if state_error:
            rollback_errors.append('restore_state_check=' + record_bound.bounded_error(state_error))
        cpu_verified, cpu_state, cpu_attempted, cpu_error = (False, 'restore_skipped', False, None)
        try:
            cpu_verified, cpu_state, cpu_attempted, cpu_error = _restore_cpu(
                uc, manager, plan, recovery, pre)
        except Exception as rollback_error:  # noqa: BLE001 - rollback must not escape
            rollback_errors.append('restore_cpu=' + record_bound.bounded_error(rollback_error))
            cpu_state = 'restore_exception'
        if cpu_error:
            rollback_errors.append('cpu=' + record_bound.bounded_error(cpu_error))
        recovery_boundary = None
        recovery_confirmed = False
        recovery_root_failures = []
        try:
            recovery_boundary = boundary_snapshot(runner, uc, plan)
            recovery_root_failures = _root_failures(kernel, uc, plan, runner)
            recovery_confirmed = _recovery_confirmed(
                pre, recovery_boundary, cpu_attempted, not recovery_root_failures)
        except Exception as boundary_error:  # noqa: BLE001 - verification error is not a restore
            rollback_errors.append('recovery_verify=' + record_bound.bounded_error(boundary_error))
            recovery_boundary = None
        if recovery_root_failures:
            rollback_errors.append('recovery_roots=' + ','.join(recovery_root_failures[:8]))
        restored = bool(memory_restored and model_restored and cpu_verified
                        and recovery_confirmed)
        rec['reply_write_failure'] = {
            'stage': stage, 'error': bounded, 'restoration_confirmed': restored,
            'restore_errors': rollback_errors, 'memory_restored': memory_restored,
            'model_restored': model_restored, 'cpu_state': cpu_state,
            'recovery_confirmed': recovery_confirmed,
            'context_restore_attempted': cpu_attempted,
            'exclusive_monitor_clear_verified': False,
            'module_field_before': None if undo['module'][0] is None else hex(undo['module'][0]),
            'module_field_after_recovery': (None if backend.screen_capture_post_permission is None
                                            else hex(backend.screen_capture_post_permission)),
            'architecture_matches_before': cpu_verified,
            'boundary_post_after_rollback': recovery_boundary,
        }
        runner.srv_ipc_request = rec
        if restored:
            return fail('apt_screen_capture_transaction_rolled_back', stage=stage,
                        error=bounded, original_error=bounded,
                        rollback_error=_recovery_detail(rollback_errors),
                        restoration_confirmed=True, transaction_committed=False,
                        reply_sent=False, model_restored=model_restored,
                        cpu_restored=cpu_verified, cpu_state=cpu_state,
                        context_restore_attempted=cpu_attempted,
                        exclusive_monitor_clear_verified=False,
                        record_retained=False, ipc_request=rec)
        return fail('apt_screen_capture_transaction_rollback_failed', stage=stage,
                    error=bounded, original_error=bounded,
                    rollback_error=_recovery_detail(rollback_errors),
                    restoration_confirmed=False, transaction_committed=None,
                    reply_sent=None, model_restored=model_restored,
                    cpu_restored=cpu_verified, cpu_state=cpu_state,
                    context_restore_attempted=cpu_attempted,
                    exclusive_monitor_clear_verified=False,
                    record_retained=None, ipc_request=rec)
    if not committed:  # pragma: no cover - defensive
        raise AssertionError('internal: command 0x55 reached the commit epilogue uncommitted')
    # Publish after the commit. A failure here is a real post-commit observer stop.
    try:
        after_shared = notification_boot.conserved_state(runner, uc)
        rec.update({
            'reply_sent': True, 'implemented': True, 'transport_result': 0,
            'owner_thread_id': ts.thread_id,
            'bound_pid_after': hex(plan.server_session.bound_pid),
            'reply': {**plan.reply_record(), 'readback_hex': readback.hex(),
                      'kernel_written_bytes_marked': marked,
                      'request_and_reply_bytes_identical': plan.request_bytes == plan.payload,
                      'source_result_word_is_a_guest_read': True,
                      'transport_result': 0,
                      'transport_result_note': ('SVC 0x32 returns the kernel TRANSPORT Result '
                                                'in R0; the SERVICE Result is the reply word '
                                                'the original caller loads')},
            'module_field': record['module_field'],
            'architecture': {'ok': True, 'before': pre['cpu_architecture'],
                             'after': architecture_snapshot(uc)},
            'registers_after': handle_boot.registers(uc),
            'shared_state_before': pre['stable'], 'shared_state_after': after_shared,
            'boundary_pre': pre, 'boundary_post': post,
            'boundary_checks': checks, 'boundary_final': record['boundary_final'],
            'tls_provenance': {'before': pre['stable']['tls_provenance'],
                               'after': runner._tls_provenance(ts)},
            'tls_page_digest': {'before': _page_digest(uc, ts, undo['masks'][0]),
                                'after': _page_digest(uc, ts, None)},
            'counters': record['boundary_post']['stable']['counters'],
            'native_read_witness': record['observers'][0],
            'preserved_state_checks': {key: value for key, value in checks.items()
                                       if key != 'stable_components'},
        })
        rec['preserved_state_checks'].update(checks['stable_components'])
        runner.srv_ipc_request = rec
        runner.srv_ipc_requests.append(rec)
        runner.events.append({'pc': pending['pc'], 'file_off': runner.file_off(pending['pc']),
                              'kind': 'svc_handled', 'svc': 0x32, 'service_name': 'APT:A',
                              'ipc_command_id': model.COMMAND_ID, 'mode': 'arm',
                              'ipc_reply_sent': True})
    except Exception as error:  # noqa: BLE001 - committed; never roll back or invent
        record['publish_error'] = record_bound.bounded_error(error)
        runner.stop('apt_screen_capture_postcommit_publish_failed',
                    {'terminal': True, 'transaction_committed': True,
                     'guest_continued': False})
        return {'ok': True, 'kind': KIND, 'guest_resumed': False,
                'transaction_committed': True, 'record': record}
    return {'ok': True, 'kind': KIND, 'guest_resumed': False,
            'transaction_committed': True, 'record': record,
            'record_bytes': record_bound.record_bytes(record)}


def _page_digest(uc, ts, before_initialized):
    """Digest of the TLS page excluding the 8B reply words (slot tail + neighbours)."""
    try:
        page = bytes(uc.mem_read(ts.page_start, kernel_3ds.TLS_PAGE_SIZE))
    except UcError:
        return None
    offset = ts.slot_base - ts.page_start
    excluded = page[offset + model.COMMAND_BUFFER_OFFSET:
                     offset + model.COMMAND_BUFFER_OFFSET + model.DECLARED_SPAN]
    kept = (page[:offset + model.COMMAND_BUFFER_OFFSET]
            + page[offset + model.COMMAND_BUFFER_OFFSET + model.DECLARED_SPAN:])
    out = {'sha256': hashlib.sha256(kept).hexdigest(),
           'excluded_bytes_hex': excluded.hex(),
           'excluded_range': [hex(ts.slot_base + model.COMMAND_BUFFER_OFFSET),
                              hex(ts.slot_base + model.COMMAND_BUFFER_OFFSET
                                  + model.DECLARED_SPAN)],
           'scope': ('whole TLS page except the 8B IPC reply words (rest of the 512B slot '
                     '+ neighbour slots)')}
    if before_initialized is not None:
        out['initialized_mask_sha256_before'] = hashlib.sha256(before_initialized).hexdigest()
    return out


def _recovery_confirmed(pre, recovery, exclusive_delta, roots_ok):
    components = {key: pre['stable'][key] == recovery['stable'][key]
                  for key in pre['stable']}
    observations = {}
    for key, value in pre['observations'].items():
        if key in ('exclusive_generation', 'exclusive_thread', 'exclusive_trusted',
                   'exclusive_reason') and exclusive_delta:
            observations[key] = True
        else:
            observations[key] = value == recovery['observations'][key]
    if exclusive_delta:
        observations['exclusive_guard_bumped'] = (
            recovery['observations']['exclusive_trusted'] is False
            and recovery['observations']['exclusive_generation']
            == pre['observations']['exclusive_generation'] + 1)
    return (all(components.values()) and all(observations.values())
            and roots_ok is True
            and pre['scheduler'] == recovery['scheduler']
            and pre['cpu_architecture'] == recovery['cpu_architecture'])


# ---------------------------------------------------------------------------
# Native continuation observer: actual executed instructions + actual guest loads
# ---------------------------------------------------------------------------

_OBSERVERS = WeakKeyDictionary()


def _register_observer(runner, record, plan, uc):
    bindings = _OBSERVERS.setdefault(runner, [])
    if len(bindings) >= OBSERVER_CAPACITY:
        raise RuntimeError('screen capture observer registry capacity exceeded')
    try:
        expected_raw = bytes(uc.mem_read(plan.trap_pc + 4, 4))
    except UcError as error:
        raise RuntimeError('continuation instruction unreadable') from error
    if expected_raw != CONTINUATION_RAW:
        raise RuntimeError('continuation instruction is not the admitted ARM bx lr')
    caller = plan.frozen_lr & 0xFFFFFFFE
    if not plan.frozen_lr & 1:
        raise RuntimeError('frozen caller is not Thumb')
    # Freeze the EXACT caller bytes the read-only request witness verified (CMP /
    # BLT / stack load / reply load). Every later hook re-reads the live bytes and
    # compares them to these frozen tuples; the recorded raw is always the fresh
    # actual read, never a constant that would invent a source for a variant.
    witness = record.get('native_reply_reader')
    if not isinstance(witness, dict):
        raise TypeError('record has no frozen reply-reader witness')
    roles = {}
    for role, key in (('cmp', 'cmp_bytes'), ('blt', 'blt_bytes'),
                      ('stack', 'stack_load_bytes'), ('reply', 'reply_load_bytes')):
        text = witness.get(key)
        if not isinstance(text, str) or len(text) != 4:
            raise TypeError('frozen ' + role + ' witness bytes unavailable')
        try:
            raw = bytes.fromhex(text)
        except ValueError as error:
            raise RuntimeError('frozen ' + role + ' witness bytes malformed') from error
        if len(raw) != 2:
            raise RuntimeError('frozen ' + role + ' witness is not a Thumb halfword')
        roles[role] = raw
    stack_offset = witness.get('stack_offset')
    if type(stack_offset) is not int or not 0 <= stack_offset < 0x100:
        raise RuntimeError('frozen stack-load offset unavailable')
    final_cpu = record.get('final_cpu')
    if not isinstance(final_cpu, dict):
        raise TypeError('committed final architecture is not frozen')
    before = architecture_snapshot(uc)
    binding = {
        'record': record, 'uc': uc, 'kernel': plan.kernel, 'manager': plan.manager,
        'thread': plan.thread,
        'slot': (plan.thread.slot_base, plan.thread.slot_index, plan.thread.slot_size),
        'tls': plan.thread.slot_base, 'caller': caller,
        'expected_pc': plan.trap_pc + 4, 'expected_raw': expected_raw,
        'expected_mode': 'arm', 'frozen_lr': before['gpr']['lr'],
        'frozen_sp': plan.frozen_sp, 'command_buffer': plan.address,
        'roles': roles, 'stack_offset': stack_offset,
        'final_cpu': copy.deepcopy(final_cpu),
        'last_code_hook_count': None,
        'stage': 0, 'pending_read': None, 'closed': False,
        'reads': [
            {'kind': 'stack_load', 'pc': caller + 4, 'raw': roles['stack'],
             'mode': 'thumb', 'address': plan.frozen_sp + stack_offset, 'size': 4,
             'expected_value': plan.address, 'capture': None, 'closed': False},
            {'kind': 'reply_load', 'pc': caller + 6, 'raw': roles['reply'],
             'mode': 'thumb', 'address': plan.address + 4, 'size': 4,
             'expected_value': model.RESULT_SUCCESS, 'capture': None, 'closed': False},
        ],
    }
    bindings.append(binding)


def binding_count(runner):
    try:
        return sum(1 for binding in _OBSERVERS.get(runner, ()) if not binding['closed'])
    except TypeError:
        return 0


def _projected(record, observer, key, candidate):
    original = observer[key]
    observer[key] = candidate
    try:
        return record_bound.record_bytes(record)
    finally:
        observer[key] = original


def _capacity_stop(runner, binding, record, observer, stage, projected):
    binding['closed'] = True
    detail = record_bound.observer_refusal(
        stage=stage, latched_bytes=record_bound.record_bytes(record),
        projected_bytes=projected)
    observer['capacity_refusal'] = detail
    observer['native_guest_executed_by_owner'] = False
    observer['native_execution_witness'] = 'incomplete_not_witnessed'
    runner.stop('apt_screen_capture_observer_record_capacity',
                {'terminal': True, 'transaction_committed': True,
                 'guest_continued': False, 'capacity_refusal': dict(detail)})


def _identity_failure(runner, binding, record, observer, error):
    binding['closed'] = True
    observer['native_execution_witness'] = 'incomplete_not_witnessed'
    text = record_bound.bounded_error(error)
    recorded = record_bound.error_metadata_fits(record, text)
    if recorded:
        observer['identity_failure'] = text
    runner.stop('apt_screen_capture_observer_identity_mismatch',
                {'terminal': True, 'transaction_committed': True, 'error': text,
                 'identity_failure_recorded': recorded, 'guest_continued': False})


def _verify_binding(binding, runner, uc):
    kernel = runner.kernel
    manager = kernel.thread_manager if kernel is not None else None
    if kernel is None or binding['kernel'] is not kernel:
        raise RuntimeError('kernel_identity_lost')
    if manager is None or binding['manager'] is not manager:
        raise RuntimeError('manager_identity_lost')
    if binding['uc'] is not uc:
        raise RuntimeError('uc_identity_changed')
    thread = binding['thread']
    if (kernel.thread_state is not thread or not manager.owns(thread)
            or manager.current_id != thread.thread_id):
        raise RuntimeError('primary_not_current')
    # Same current_id is NOT enough: a Ready/WaitSynchAny status means the
    # scheduler no longer has this thread Running, so the "return" claim is void.
    status = manager.status.get(thread.thread_id)
    if status != 'Running':
        raise RuntimeError(f'primary_not_running:{status!r}')
    if (thread.slot_base, thread.slot_index, thread.slot_size) != binding['slot']:
        raise RuntimeError('slot_geometry_changed')
    if uc.cpr_read(15, 0, 13, 0, 3, 0, False) != binding['tls']:
        raise RuntimeError('live_tpidruro_mismatch')


def capture_read(runner, uc, addr, size):
    """Actual engine READ hook: the ORIGINAL guest load really read memory."""
    bindings = _OBSERVERS.get(runner)
    if not bindings:
        return
    for binding in bindings:
        if binding['closed'] or binding['pending_read'] is not None:
            continue
        for read in binding['reads']:
            if read['closed'] or read['capture'] is not None:
                continue
            try:
                if uc.reg_read(PC) != read['pc']:
                    continue
                mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
                if mode != read['mode'] or size != read['size'] or addr != read['address']:
                    continue
                _verify_binding(binding, runner, uc)
                if binding['last_code_hook_count'] is None:
                    raise RuntimeError(read['kind'] + '_read_before_any_code_hook')
                actual = bytes(uc.mem_read(read['pc'], len(read['raw'])))
                if len(actual) != len(read['raw']) or actual != read['raw']:
                    raise RuntimeError(read['kind'] + '_instruction_bytes_changed_at_read')
                value = int.from_bytes(bytes(uc.mem_read(addr, size)), 'little')
                capture = {
                    'kind': read['kind'], 'pc': read['pc'], 'mode': mode,
                    'address': hex(addr), 'size': size,
                    'instruction_bytes': actual.hex(),
                    'instruction_size': len(actual),
                    'frozen_instruction_bytes': read['raw'].hex(),
                    'instruction_bytes_source': ('fresh bytes read by the actual read '
                                                 'hook at this PC; compared to the frozen '
                                                 'witness tuple, never a constant'),
                    'value': value, 'expected_value': read['expected_value'],
                    'value_matches_probe': value == read['expected_value'],
                    'registers_before': handle_boot.registers(uc),
                    'owner_thread_id': binding['thread'].thread_id,
                    'tls_base': binding['tls'],
                    'code_hook_count': binding['last_code_hook_count'],
                    'read_hook_count': runner.count,
                    'observed_closed_at': None,
                    'destination_register': None,
                    'destination_holds_the_read_value': False,
                    'source': ('actual UC guest read hook: the ORIGINAL guest instruction '
                               'executed this load; a read does not modify memory'),
                }
                read['capture'] = capture
                binding['pending_read'] = read
            except Exception as error:  # noqa: BLE001 - committed; never invent evidence
                _identity_failure(runner, binding, binding['record'],
                                  binding['record']['observers'][0], error)
                return


def _close_read(runner, uc, binding, observer, read):
    capture = read['capture']
    if uc.reg_read(PC) != read['pc'] + 2:
        raise RuntimeError(read['kind'] + '_next_hook_pc_mismatch')
    # This closing code hook must be a LATER instruction than the load's own code
    # hook; a duplicate/mem-read-only repeat can never complete the load.
    if (type(capture.get('code_hook_count')) is not int
            or runner.count <= capture['code_hook_count']):
        raise RuntimeError(read['kind'] + '_close_counter_not_increasing')
    actual = bytes(uc.mem_read(read['pc'], len(read['raw'])))
    if len(actual) != len(read['raw']) or actual != read['raw']:
        raise RuntimeError(read['kind'] + '_instruction_bytes_changed_at_close')
    if capture.get('instruction_bytes') != actual.hex():
        raise RuntimeError(read['kind'] + '_read_and_close_bytes_disagree')
    capture['instruction_bytes_at_close_hex'] = actual.hex()
    capture['pending_instruction_bytes_unchanged'] = True
    capture['close_hook_count'] = runner.count
    instruction = runner._decode_load_destination(uc, read['pc'])
    if not instruction or not instruction.get('destination_register'):
        raise RuntimeError(read['kind'] + '_destination_undecoded')
    registers = handle_boot.registers(uc)
    dest = instruction['destination_register']
    capture['destination_register'] = dest
    capture['destination_value_after'] = registers.get(dest)
    capture['destination_holds_the_read_value'] = (
        registers.get(dest) == capture['value'])
    capture['observed_closed_at'] = 'next_same_owner_instruction'
    capture['pc_at_close'] = uc.reg_read(PC)
    capture['registers_after'] = registers
    if not capture['destination_holds_the_read_value']:
        raise RuntimeError(read['kind'] + '_destination_does_not_hold_the_read_value')
    candidate = observer['reads'] + [copy.deepcopy(capture)]
    projected = _projected(binding['record'], observer, 'reads', candidate)
    if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
        _capacity_stop(runner, binding, binding['record'], observer,
                       read['kind'] + '_close', projected)
        return False
    observer['reads'] = candidate
    read['closed'] = True
    binding['pending_read'] = None
    return True


def observe(runner, uc, pc, size):
    """Same-owner native code hook: prove the real continuation/loads, never by guess.

    Every code hook must be strictly later than the previous one (the engine's own
    per-instruction counter); a duplicate or non-increasing observation never
    advances a stage and is a real post-commit stop with an incomplete witness.
    Every role's bytes are read FRESH here and compared to the frozen witness
    tuple; only the actual read is recorded.
    """
    bindings = _OBSERVERS.get(runner)
    if not bindings:
        return
    for binding in bindings:
        if binding['closed']:
            continue
        record = binding['record']
        if all(item is not record for item in
               getattr(runner, 'apt_screen_capture_calls', ())):
            binding['closed'] = True
            continue
        observer = record['observers'][0]
        try:
            _verify_binding(binding, runner, uc)
            current_hook = runner.count
            previous_hook = binding['last_code_hook_count']
            if previous_hook is not None and current_hook <= previous_hook:
                raise RuntimeError('code_hook_counter_not_increasing')
            binding['last_code_hook_count'] = current_hook
            mode = 'thumb' if uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x20 else 'arm'
            if binding['pending_read'] is not None:
                read = binding['pending_read']
                if mode != read['mode']:
                    raise RuntimeError(read['kind'] + '_mode_changed')
                if not _close_read(runner, uc, binding, observer, read):
                    return
            roles = binding['roles']
            if binding['stage'] == 0:
                if (pc != binding['expected_pc'] or mode != binding['expected_mode']
                        or size != 4):
                    raise RuntimeError('next_hook_pc_or_mode_mismatch')
                actual = bytes(uc.mem_read(pc, size))
                if actual != binding['expected_raw']:
                    raise RuntimeError('expected_instruction_bytes_changed')
                before = architecture_snapshot(uc)
                if before != binding['final_cpu']:
                    raise RuntimeError('first_hook_architecture_differs_from_committed_final')
                entry = {'kind': 'svc_return', 'pc': pc,
                         'raw_hex': actual.hex(),
                         'frozen_raw_hex': binding['expected_raw'].hex(),
                         'mode': mode, 'size': size, 'hook_count': current_hook,
                         'before': before,
                         'committed_final_cpu_sha256':
                             record_bound.canonical_sha256(binding['final_cpu']),
                         'actual_architecture_sha256':
                             record_bound.canonical_sha256(before),
                         'architecture_equals_committed_final': True,
                         'frozen_lr': before['gpr']['lr'],
                         'frozen_next_pc': before['gpr']['lr'] & 0xFFFFFFFE,
                         'frozen_next_mode': 'thumb' if before['gpr']['lr'] & 1 else 'arm',
                         'owner_verified': True}
                candidate = observer['instructions'] + [entry]
                projected = _projected(record, observer, 'instructions', candidate)
                if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
                    _capacity_stop(runner, binding, record, observer, 'first_hook', projected)
                    return
                observer['instructions'] = candidate
                binding['stage'] = 1
            elif binding['stage'] == 1:
                if pc != binding['caller'] or mode != 'thumb' or size != 2:
                    raise RuntimeError('second_hook_caller_or_mode_mismatch')
                actual = bytes(uc.mem_read(pc, 2))
                if actual != roles['cmp']:
                    raise RuntimeError('second_hook_cmp_bytes_changed')
                if uc.reg_read(LR) != binding['frozen_lr']:
                    raise RuntimeError('second_hook_lr_changed')
                entry = {'kind': 'bx_target', 'pc': pc, 'raw_hex': actual.hex(),
                         'frozen_raw_hex': roles['cmp'].hex(), 'mode': mode,
                         'size': 2, 'hook_count': current_hook,
                         'bx_executed_witness': 'second hook landed on frozen LR target',
                         'source_bytes_exact': True, 'owner_verified': True,
                         'before': architecture_snapshot(uc)}
                candidate = observer['instructions'] + [entry]
                projected = _projected(record, observer, 'instructions', candidate)
                if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
                    _capacity_stop(runner, binding, record, observer, 'second_hook', projected)
                    return
                observer['instructions'] = candidate
                binding['stage'] = 2
            elif binding['stage'] == 2:
                if pc != binding['caller'] + 2 or mode != 'thumb' or size != 2:
                    raise RuntimeError('blt_hook_pc_or_mode_mismatch')
                actual = bytes(uc.mem_read(pc, 2))
                if actual != roles['blt']:
                    raise RuntimeError('blt_source_bytes_changed')
                halfword = int.from_bytes(actual, 'little')
                imm8 = halfword & 0xFF
                signed = imm8 if imm8 < 0x80 else imm8 - 0x100
                target = pc + 4 + signed * 2
                if target != binding['caller'] + 8:
                    raise RuntimeError('blt_target_not_the_frozen_skip')
                entry = {'kind': 'blt', 'pc': pc, 'raw_hex': actual.hex(),
                         'frozen_raw_hex': roles['blt'].hex(),
                         'mode': mode, 'size': 2, 'hook_count': current_hook,
                         'condition_code': (halfword >> 8) & 0xF, 'condition': 'LT',
                         'signed_target': hex(target),
                         'owner_verified': True}
                candidate = observer['instructions'] + [entry]
                projected = _projected(record, observer, 'instructions', candidate)
                if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
                    _capacity_stop(runner, binding, record, observer, 'blt_hook', projected)
                    return
                observer['instructions'] = candidate
                observer['blt'] = {'blt_bytes': actual.hex(), 'condition': 'LT',
                                   'signed_target': hex(target)}
                binding['stage'] = 3
            elif binding['stage'] == 3:
                if pc != binding['caller'] + 4 or mode != 'thumb' or size != 2:
                    raise RuntimeError('blt_not_taken_pc_or_mode_mismatch')
                actual = bytes(uc.mem_read(pc, 2))
                cmp_actual = bytes(uc.mem_read(binding['caller'], 2))
                blt_actual = bytes(uc.mem_read(binding['caller'] + 2, 2))
                if (actual != roles['stack'] or cmp_actual != roles['cmp']
                        or blt_actual != roles['blt']):
                    raise RuntimeError('blt_not_taken_source_bytes_changed')
                entry = {'kind': 'blt_not_taken', 'pc': pc,
                         'raw_hex': actual.hex(),
                         'frozen_raw_hex': roles['stack'].hex(),
                         'mode': mode, 'size': 2, 'hook_count': current_hook,
                         'executed_instruction_kind': 'stack_load',
                         'cmp_bytes': cmp_actual.hex(),
                         'frozen_cmp_bytes': roles['cmp'].hex(),
                         'blt_bytes': blt_actual.hex(),
                         'frozen_blt_bytes': roles['blt'].hex(),
                         'not_taken_proof': ('execution continued at caller+4 (the stack '
                                             'load); a taken BLT would land on caller+8'),
                         'owner_verified': True}
                candidate = observer['instructions'] + [entry]
                projected = _projected(record, observer, 'instructions', candidate)
                if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
                    _capacity_stop(runner, binding, record, observer, 'blt_not_taken', projected)
                    return
                observer['instructions'] = candidate
                observer['blt']['not_taken_proof'] = entry['not_taken_proof']
                binding['stage'] = 4
            elif binding['stage'] == 4:
                if pc != binding['caller'] + 6 or mode != 'thumb' or size != 2:
                    raise RuntimeError('reply_load_pc_or_mode_mismatch')
                actual = bytes(uc.mem_read(pc, 2))
                if actual != roles['reply']:
                    raise RuntimeError('reply_load_bytes_changed')
                entry = {'kind': 'reply_load', 'pc': pc, 'raw_hex': actual.hex(),
                         'frozen_raw_hex': roles['reply'].hex(), 'mode': mode,
                         'size': 2, 'hook_count': current_hook, 'owner_verified': True}
                candidate = observer['instructions'] + [entry]
                projected = _projected(record, observer, 'instructions', candidate)
                if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
                    _capacity_stop(runner, binding, record, observer, 'reply_load', projected)
                    return
                observer['instructions'] = candidate
                binding['stage'] = 5
            elif binding['stage'] == 5:
                if pc != binding['caller'] + 8 or mode != 'thumb' or size != 2:
                    raise RuntimeError('reply_load_close_pc_mismatch')
                stack_now = bytes(uc.mem_read(binding['caller'] + 4, 2))
                reply_now = bytes(uc.mem_read(binding['caller'] + 6, 2))
                if stack_now != roles['stack'] or reply_now != roles['reply']:
                    raise RuntimeError('load_bytes_changed_at_close')
                binding['stage'] = 6
                binding['closed'] = True
            observer['same_owner_verified'] = True
            all_reads = (len(observer['reads']) == 2
                         and all(read.get('destination_holds_the_read_value') is True
                                 for read in observer['reads'])
                         and all(read.get('value_matches_probe') is True
                                 for read in observer['reads']))
            witnessed = (binding['stage'] >= 6 and len(observer['instructions']) == 5
                         and observer['blt'] is not None and all_reads)
            observer['native_guest_executed_by_owner'] = witnessed
            observer['native_execution_witness'] = (
                'next_readback_confirmed' if witnessed else 'incomplete_not_witnessed')
        except Exception as error:  # noqa: BLE001 - committed transaction; never invent
            _identity_failure(runner, binding, record, observer, error)
            return


def record(runner):
    """Bounded report view of the committed command-0x55 transactions."""
    kernel = runner.kernel
    if kernel is None or kernel.apt_screen_capture == 'none':
        return None
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    calls = list(getattr(runner, 'apt_screen_capture_calls', ()))
    return {'policy': kernel.apt_screen_capture,
            'command_id': model.COMMAND_ID,
            'supported_input': model.SUPPORTED_INPUT,
            'record_schema': RECORD_SCHEMA,
            'record_cap_bytes': record_bound.MAX_RECORD_BYTES,
            'module_field': (backend.screen_capture_record()
                             if backend is not None and hasattr(backend, 'screen_capture_record')
                             else None),
            'calls': calls, 'sample_limit': HISTORY_CAPACITY,
            'limits': ('only the actual input u32==0; no GetScreenCapturePostPermission (0x56), '
                       'no UI/screenshot implementation, no non-zero value, no partial/unknown '
                       'request byte, no fabrication of a bound PID or RegisterClient; one '
                       'bounded record per deferred stopped-engine transaction')}
