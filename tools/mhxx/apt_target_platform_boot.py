"""Deferred stopped-engine APT:A command 0x101 transaction (GetTargetPlatform).

The real ARM ``svc #0x32`` code hook only does read-only work: :func:`request`
re-validates the frozen typed plan and the ACTUAL 4 request bytes in the current
thread's TLS command buffer, verifies the pinned continuation, freezes the full
architecture + trap + TLS geometry, binds the private strong objects and stops
the engine -- it writes no register, no memory, no mask, no provider state and no
counter.

:func:`apply_transition` runs OUTSIDE ``emu_start`` on the SAME live
Kernel3DS/ThreadManager/UC/ThreadState/TLS slot and performs one linearized
transaction:

1. re-validate the plan against the live trap/bytes/architecture and refuse any
   same-valued clone (kernel / handle namespace / service registry / backend /
   session / peer context / manager map / TLS slot) as ``stale_plan``;
2. take an independent live ``boundary_pre``, the opaque UC recovery context, the
   undo tables and the provider's own snapshot;
3. ask the SELECTED provider for its actual read-only query, build the
   independent expectation from that query plus the pre-boundary provider count
   (never a second query, never a self-compare), then apply in source order: the
   provider's own query count, the real 12-byte reply write + fresh readback,
   kernel-written masks/provenance, transport ``R0=0`` / ``PC=svc+4`` and each
   completion counter exactly once (the request-seen charge of the accepted SVC
   entry is preserved, never repeated);
4. take an independent live ``boundary_post`` and require EVERY check to be
   exactly True: the full GP/CPSR/SPSR/CPACR/TPIDRURO/TPIDRURW/VFP architecture
   delta, the 12 reply bytes, both TLS masks over all 12 bytes, the provider
   value/count, all counters, the SM registry/semaphore, the group
   refs/reverse containers, the service mutex, every peer context and every
   manager handle/root/container identity;
5. append ONE bounded operation record, read a fresh ``boundary_final``, verify it
   differs from post only by the appended record, seal the size and enforce the
   64KiB cap with its 512-byte observer headroom;
6. register the native continuation observer (prospective cap checks) and only
   then publish ``committed``/``reply_sent``.

Any failure before that commit is rolled back completely (the 12 actual reply
bytes, both masks and the write history, the provider state, the counters, the
model container identities and the actual CPU/CP15 context) and reports
``transaction_committed=False`` only when the rollback itself re-reads and
verifies; an unverified rollback yields ``None``. ``context_restore`` is always
wrapped in ``try/finally`` and leaves the exclusive-monitor guard conservatively
untrusted afterwards, even when the restore itself failed. An observer fault
after the commit is a real terminal stop with ``transaction_committed=True``: no
rollback is invented and no guest step is fabricated.

Native proof (read from the pinned image and the accepted capture, never guessed)
-------------------------------------------------------------------------------
The trap ``0x2E3F38`` (file_off ``0x1E3F38``) is the ARM thunk ``svc #0x32`` /
``bx lr`` (``320000ef`` / ``1eff2fe1``). The accepted capture's trap LR is
``0x1012E3`` (Thumb), i.e. the real caller returns to ``0x1012E2``:

    0x1012E2 0028  cmp  r0,#0                 ; transport Result
    0x1012E4 04db  blt  0x1012F0              ; LT -> skip both reply reads
    0x1012E6 0198  ldr  r0,[sp,#4]            ; command buffer pointer
    0x1012E8 007a  ldrb r0,[r0,#8]            ; reply word 2 byte 0 = target
    0x1012EA 2070  strb r0,[r4]               ; the GUEST out-pointer store
    0x1012EC 0198  ldr  r0,[sp,#4]
    0x1012EE 4068  ldr  r0,[r0,#4]            ; reply word 1 = service Result
    0x1012F0 1cbd  pop  {r2,r3,r4,pc}

No ``mov pc,lr`` is claimed: ``0xE12FFF1E`` is ``bx lr``. The observer proves the
Result word (TLS+0x84, a 4-byte ``ldr``) and the target word (TLS+0x88, a 1-byte
``ldrb``) as two SEPARATE real UC reads at their own PCs, plus the guest's own
``strb`` as a real UC write event with a next-hook readback -- so the two zeros
can never be "loads" confirmed by being equal to each other.
"""
from __future__ import annotations

import copy
import hashlib
import json
from typing import Any, cast
from weakref import WeakKeyDictionary

from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcContext, UcError

import apt_screen_capture_boot as shared
import apt_target_platform_3ds as model
import apt_target_platform_record as record_bound
import event_wait_retention
import exclusive_boot
import handle_boot
import notification_boot
import service_handles_boot
import wait_n_block_3ds
import watch_boot

KIND = model.KIND
RECORD_SCHEMA = record_bound.RECORD_SCHEMA
HISTORY_CAPACITY = record_bound.OPERATION_CAPACITY
OBSERVER_CAPACITY = 8
R0 = arm.UC_ARM_REG_R0
R4 = arm.UC_ARM_REG_R4
PC = arm.UC_ARM_REG_PC
SP = arm.UC_ARM_REG_SP
LR = arm.UC_ARM_REG_LR
CPSR = arm.UC_ARM_REG_CPSR
SPSR = arm.UC_ARM_REG_SPSR
SVC32_RAW = bytes.fromhex('320000ef')
#: The REAL continuation after the pinned ``svc #0x32``: ARM ``bx lr``.
CONTINUATION_RAW = bytes.fromhex('1eff2fe1')
THUNK_ADDRESS = 0x2E3F38
THUNK_SOURCE = ('references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin '
                'pc 0x2E3F38 (file_off 0x1E3F38) = 320000ef svc #0x32, '
                'pc 0x2E3F3C = 1eff2fe1 bx lr (ARM BX, not mov pc,lr)')
#: The real Thumb caller decoded read-only from the pinned image; the accepted
#: capture's trap LR 0x1012E3 makes 0x1012E2 the actual continuation PC.
CALLER_SOURCE = ('references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin '
                 'pc 0x1012BC-0x1012F0 (read-only decode of the real GetTargetPlatform '
                 'wrapper; the returned PC is the capture LR 0x1012E3 & ~1)')
CALLER_DECODE = (
    (0x1012BC, 'b510', 'push {r4,lr}'),
    (0x1012BE, '0446', 'mov r4,r0                   ; caller out pointer'),
    (0x1012C0, 'e2f126ee', 'blx #0x2e3f10           ; mrc p15,0,r0,c13,c0,3 (TLS base)'),
    (0x1012C4, '8030', 'adds r0,#0x80              ; TLS+0x80 command buffer'),
    (0x1012C6, '0190', 'str r0,[sp,#4]'),
    (0x1012CA, 'ff21', 'movs r1,#0xff'),
    (0x1012D2, '0231', 'adds r1,#2                 ; command id 0x0101'),
    (0x1012D6, 'e2f11ffe', 'bl #0x2e3f18           ; build word 0x01010000 at TLS+0x80'),
    (0x1012DA, '0648', 'ldr r0,[pc,#0x18]          ; session-handle pointer'),
    (0x1012DE, 'e2f12cee', 'blx #0x2e3f38          ; ARM thunk: svc #0x32 ; bx lr'),
    (0x1012E2, '0028', 'cmp r0,#0                  ; transport Result'),
    (0x1012E4, '04db', 'blt #0x1012f0              ; LT -> skip both reply reads'),
    (0x1012E6, '0198', 'ldr r0,[sp,#4]'),
    (0x1012E8, '007a', 'ldrb r0,[r0,#8]            ; reply word 2 byte 0 = target'),
    (0x1012EA, '2070', 'strb r0,[r4]               ; the GUEST out-pointer store'),
    (0x1012EC, '0198', 'ldr r0,[sp,#4]'),
    (0x1012EE, '4068', 'ldr r0,[r0,#4]             ; reply word 1 = service Result'),
    (0x1012F0, '1cbd', 'pop {r2,r3,r4,pc}'),
)
#: Instruction bytes the observer must find at the caller's fixed PCs.
CALLER_BYTES = {'cmp': bytes.fromhex('0028'), 'blt': bytes.fromhex('04db'),
                'stack_load': bytes.fromhex('0198'), 'stack_load_2': bytes.fromhex('0198'),
                'target_read': bytes.fromhex('007a'),
                'guest_out_store': bytes.fromhex('2070'),
                'result_read': bytes.fromhex('4068'), 'return': bytes.fromhex('1cbd')}
#: Pinned caller offsets. The real caller loads its saved command-buffer pointer
#: twice (before the target ``ldrb`` and before the Result ``ldr``), so the
#: sequence is position -> kind, never a set of unique kinds.
CALLER_SEQUENCE = ((0x0, 'cmp'), (0x2, 'blt'), (0x4, 'stack_load'),
                   (0x6, 'target_read'), (0x8, 'guest_out_store'),
                   (0xA, 'stack_load_2'), (0xC, 'result_read'), (0xE, 'return'))
CALLER_OFFSETS = dict(CALLER_SEQUENCE)
STORE_OFFSET = 0x8
TARGET_READ_OFFSET = 0x6
RESULT_READ_OFFSET = 0xC
_MANAGER_CONTAINERS = ('priorities', 'nominal_priorities', 'status', 'waits',
                       'backing_waiters', 'contexts', 'threads', 'exclusive')
_CONSERVED_KEYS = ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                   'resource_backing_sha256', 'physical_pool_sha256',
                   'mutex_registry_sha256', 'tid_allocator')
#: Every completion counter this transaction charges exactly once. ``requests_seen``
#: is charged by the accepted SVC entry and must NOT move here.
_COUNTER_KEYS = ('requests_seen', 'requests_received', 'replies_sent',
                 'session_replies_sent', 'server_requests_serviced',
                 'sync_requests_answered')
_COUNTER_BUMPED = _COUNTER_KEYS[1:]
_OBSERVERS: WeakKeyDictionary = WeakKeyDictionary()

architecture_snapshot = shared.architecture_snapshot
write_reply_verified = shared.write_reply_verified


def _sha(data) -> str:
    return hashlib.sha256(bytes(data)).hexdigest()


def _checkpoint(stage) -> None:
    """Fault-injection boundary; never touches model, provider, CPU or memory."""


def _provider(plan):
    return plan.provider


class _ControlledRefusal(Exception):
    """A provider answer that simply says no (read-only, no state change)."""

    def __init__(self, reason: str, metadata: dict | None = None):
        super().__init__(reason)
        self.reason = reason
        self.metadata = metadata or {}


def _transaction_state_changed(runner, uc, plan, undo, pre, provider) -> bool:
    """Did ANYTHING change since the pre-boundary? A FULL re-read, never a field list.

    The pre-boundary was taken immediately before the provider query/expectation and
    no guest instruction and no real counter moves in between, so an honest read-only
    refusal must reproduce it EXACTLY -- including the neighbouring APT module field,
    the NDM daemon digest, the peer values and the scheduler/observation parts. A
    hand-picked comparison would silently miss exactly those fields (a query closure
    that sets ``screen_capture_post_permission`` 0 -> 0x5A and then returns
    ``{'ok': False}``), so the whole :func:`boundary_snapshot` is compared and the
    strong container/root identity is checked separately.

    Any read failure counts as "changed": an unreadable state can never be certified
    untouched, which turns such a case into the unified (verified) rollback instead of
    a refusal that leaves a corrupted module behind.
    """
    try:
        if provider is not undo['provider_identity']:
            return True
        if getattr(plan.backend, 'target_platform_provider', None) is not provider:
            return True
        records, contents = undo['records']
        live = getattr(runner, 'apt_target_platform_calls', None)
        if live is not records:
            return True
        if contents is not None and (live is None or list(live) != contents):
            return True
        if boundary_snapshot(runner, uc, plan) != pre:
            return True
        return bool(_root_failures(plan.kernel, uc, plan, runner, values=False))
    except Exception:  # noqa: BLE001 - an unreadable state cannot be called untouched
        return True


# ---------------------------------------------------------------------------
# boundary recording
# ---------------------------------------------------------------------------
def _mask_record(ts, address: int) -> dict:
    offset = address - ts.slot_base
    return {'initialized_sha256': _sha(ts.initialized),
            'kernel_written_sha256': _sha(ts.kernel_written),
            'initialized_bytes': sum(ts.initialized),
            'kernel_written_bytes': sum(ts.kernel_written),
            'reply_guest_mask': list(ts.initialized[offset:offset + model.REPLY_BYTES]),
            'reply_kernel_mask': list(ts.kernel_written[offset:offset + model.REPLY_BYTES]),
            'kernel_writes': copy.deepcopy(ts.kernel_writes)}


def _counters(kernel, session, backend) -> dict:
    server_session = getattr(session, 'server_session', None)
    return {'requests_seen': session.requests_seen,
            'requests_received': backend.requests_received,
            'replies_sent': backend.replies_sent,
            'session_replies_sent': session.replies_sent,
            'server_requests_serviced': (server_session.requests_serviced
                                         if server_session is not None else None),
            'sync_requests_answered': kernel.sync_requests_answered}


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


def _module_record(backend) -> dict:
    """The neighbouring APT module field this command must NOT touch (0x55)."""
    return {'screen_capture_post_permission': backend.screen_capture_post_permission,
            'screen_capture_commits': backend.screen_capture_commits}


def _ndm_record(kernel) -> dict | None:
    """Opaque digest of the NDM daemon state when that endpoint exists in this run."""
    backend = getattr(kernel, 'ndm_backend', None)
    controller = getattr(backend, 'daemon_controller', None)
    if controller is None:
        return None
    try:
        return {'sha256': _sha(json.dumps(controller.record(), sort_keys=True).encode())}
    except Exception:  # noqa: BLE001 - an unreadable daemon state is not "unchanged"
        return {'sha256': None}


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
    """Opaque TLS slot digest with the transaction's own 12B reply excluded."""
    data = bytearray(uc.mem_read(thread.slot_base, thread.slot_size))
    if thread is plan.thread:
        offset = plan.address - thread.slot_base
        data[offset:offset + model.REPLY_BYTES] = b'\x00' * model.REPLY_BYTES
    return _sha(bytes(data))


def _peer_record(uc, manager, plan) -> dict:
    peers = {}
    for tid, thread in manager.threads.items():
        wait = manager.waits.get(tid)
        entry = {'thread_identity': id(thread), 'priority': manager.priorities.get(tid),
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
                 'refs': [], 'backings': [], 'reverse': []}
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


def _group_retentions(manager, plan) -> dict:
    """Retentions from the ACTUAL validated group wait state, never from JSON."""
    bindings = plan.bindings
    peers = bindings.get('peers') if isinstance(bindings, dict) else None
    if not isinstance(peers, dict):
        raise TypeError('apt target platform plan has no strong peer bindings')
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
    """Bounded, cycle-free live boundary; primitives, ids and hashes only."""
    kernel = plan.kernel
    manager = plan.manager
    ts = plan.thread
    handles = kernel.handles
    shared_state = notification_boot.conserved_state(runner, uc)
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    semaphore = None
    if registry is not None and kernel.process_identity is not None:
        process_record = registry.records.get(kernel.process_identity.pid)
        semaphore = process_record.semaphore if process_record is not None else None
    scope = runner.watch_scope
    stack_word = watch_boot.read(uc, plan.frozen_sp + 4, 4)
    return {
        'stable': {
            'conserved': {key: shared_state.get(key) for key in _CONSERVED_KEYS},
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
            'peers': _peer_record(uc, manager, plan),
            # Container identity + every key/waiter set: a refusal whose provider
            # silently rewrites the group waiters map is NOT a read-only refusal.
            'backing_waiters': {
                'identity': id(manager.backing_waiters),
                'entries': sorted((id(key), id(waiters), sorted(id(thread) for thread in waiters))
                                  for key, waiters in manager.backing_waiters.items()),
            },
            'guest_memory': {'thread_tls_sha256': {str(tid): _slot_digest(uc, thread, plan)
                                                  for tid, thread in manager.threads.items()},
                             'reply_range_excluded': [hex(plan.address),
                                                      hex(plan.address + model.REPLY_BYTES)]},
            'archives': {str(tid): _sha(context) for tid, context in
                         manager.creation_context_archives_by_child.items()},
            'service_mutex': _mutex_record(plan.backend.lock),
            'apt_module': _module_record(plan.backend),
            'ndm_daemons': _ndm_record(kernel),
            'provider': _provider(plan).record(),
            'masks': _mask_record(ts, plan.address),
            'counters': _counters(kernel, plan.session, plan.backend),
            'blocked_threads': service_handles_boot.blocked_state(kernel, uc),
            'stack_slot': {'address': hex(plan.frozen_sp + 4), 'bytes_hex': stack_word.hex()},
            'tls_provenance': runner._tls_provenance(ts),
            'reply_bytes_hex': watch_boot.read(uc, plan.address, model.REPLY_BYTES).hex(),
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
            'records': len(getattr(runner, 'apt_target_platform_calls', ())),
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


def boundary_checks(pre, post, plan, roots_ok, expected) -> dict:
    """Exact memory/mask/provider/counter/CPU delta plus unchanged everything else."""
    stable_keys = [key for key in pre['stable'] if key not in
                   ('masks', 'provider', 'counters', 'reply_bytes_hex', 'tls_provenance')]
    components = {key: pre['stable'][key] == post['stable'][key] for key in stable_keys}
    before_masks, after_masks = pre['stable']['masks'], post['stable']['masks']
    kernel_writes_added = after_masks['kernel_writes'][len(before_masks['kernel_writes']):]
    # Only the 4 declared request bytes are guest input; the host writes all 12
    # reply bytes and must not move the GUEST mask at all.
    expected_new_marks = (model.REPLY_BYTES
                          - sum(before_masks['reply_kernel_mask']))
    mask_delta = (after_masks['initialized_sha256'] == before_masks['initialized_sha256']
                  and after_masks['reply_guest_mask'] == before_masks['reply_guest_mask']
                  and before_masks['reply_guest_mask'][:model.DECLARED_SPAN]
                  == [1] * model.DECLARED_SPAN
                  and after_masks['reply_kernel_mask'] == [1] * model.REPLY_BYTES
                  and after_masks['kernel_written_bytes']
                  == before_masks['kernel_written_bytes'] + expected_new_marks
                  and len(kernel_writes_added) == 1
                  and kernel_writes_added[0].get('newly_marked_bytes') == expected_new_marks
                  and kernel_writes_added[0].get('size') == model.REPLY_BYTES
                  and kernel_writes_added[0].get('address') == hex(plan.address))
    before_provider, after_provider = pre['stable']['provider'], post['stable']['provider']
    provider_delta = (isinstance(expected, dict) and expected.get('ok') is True
                      and after_provider.get('queries') == expected['queries']
                      and before_provider.get('queries') is not None
                      and after_provider.get('declared_effective_target')
                      == before_provider.get('declared_effective_target')
                      == hex(plan.target)
                      and after_provider.get('provider') == _provider(plan).name
                      and before_provider.get('queries') + 1 == after_provider.get('queries'))
    before_counters, after_counters = pre['stable']['counters'], post['stable']['counters']
    counter_delta = (after_counters['requests_seen'] == before_counters['requests_seen']
                     and all(after_counters[key] == before_counters[key] + 1
                             for key in _COUNTER_BUMPED))
    expected_arch = copy.deepcopy(pre['cpu_architecture'])
    expected_arch['gpr']['r0'] = model.RESULT_SUCCESS
    expected_arch['gpr']['pc'] = plan.trap_pc + 4
    # The live backend must still own the provider this transaction planned with:
    # an opaque provider swapped mid-transaction is a DIFFERENT boundary and can
    # never be silently committed (a same-value clone has the same name/record).
    provider_identity_intact = (getattr(plan.backend, 'target_platform_provider', None)
                                is _provider(plan))
    return {'stable_components': components,
            'stable_fields_equal': all(components.values()),
            'provider_identity_intact': provider_identity_intact,
            'reply_bytes_exact': post['stable']['reply_bytes_hex'] == plan.payload.hex(),
            'mask_exact_delta': mask_delta,
            'provider_exact_delta': provider_delta,
            'counter_exact_delta': counter_delta,
            'scheduler_unchanged': post['scheduler'] == pre['scheduler'],
            'observations_unchanged': post['observations'] == pre['observations'],
            'cpu_exact_two_register_delta': post['cpu_architecture'] == expected_arch,
            'strong_roots_intact': roots_ok is True}


def _operation_record(plan, pre, post, checks, operation_index, readback, query,
                      expected, applied) -> dict:
    return {
        'record_schema': RECORD_SCHEMA,
        'kind': KIND,
        'operation_index': operation_index,
        'command': {'service_name': 'APT:A', 'command_id': hex(model.COMMAND_ID),
                    'name': 'GetTargetPlatform',
                    'source': model.SOURCES[1], 'parameter_words': 0},
        'request': {
            'address': hex(plan.address),
            'header_hex': plan.request_bytes.hex(),
            'header_value': hex(model.REQUEST_HEADER),
            'declared_span': plan.declared_span,
            'guest_known_bytes': plan.declared_span,
            'normal_params_words': 0, 'translate_params_words': 0,
            'fully_guest_known': True,
            'known_rule': ('all four declared request bytes are GUEST-initialized; the '
                           'eight reply bytes are not request input and their prior '
                           'state is not required to be known'),
        },
        'provider': {
            'name': _provider(plan).name,
            'query': copy.deepcopy(query),
            'independent_expected': copy.deepcopy(expected),
            'applied': copy.deepcopy(applied),
            'value_source': 'selected provider of the live APT:A backend',
            'is_hardware_observation': False,
            'physical_model_claim': None,
            'limit': ('a declared effective target is a host compatibility declaration: '
                      'it is neither a physical console model nor a hardware probe'),
        },
        'reply': {
            'address': hex(plan.address), 'byte_length': model.REPLY_BYTES,
            'wire_words': [hex(word) for word in model.reply_words(plan)],
            'payload_hex': plan.payload.hex(), 'readback_hex': readback.hex(),
            'header': hex(model.REPLY_HEADER), 'normal_params_words': 2,
            'translate_params_words': 0, 'service_result': model.RESULT_SUCCESS,
            'effective_target': hex(plan.target),
            'reply_bytes_exceed_declared_span': model.REPLY_BYTES > model.DECLARED_SPAN,
            'request_span_overwritten_by_the_reply': True,
            'reply_header_command_matches_request': (model.REPLY_HEADER >> 16
                                                     == model.REQUEST_HEADER >> 16),
            'written_to_guest_memory': True,
            'source': model.SOURCES[1],
        },
        'transport_result': model.RESULT_SUCCESS,
        'service_result': model.RESULT_SUCCESS,
        'effective_target': plan.target,
        'counters': {'pre': pre['stable']['counters'],
                     'post': post['stable']['counters'],
                     'bumped': list(_COUNTER_BUMPED),
                     'request_seen_charged_by_svc_entry': True},
        'masks': {'pre': pre['stable']['masks'], 'post': post['stable']['masks']},
        'tls_provenance': {'after': post['stable']['tls_provenance'],
                           'before': pre['stable']['tls_provenance']},
        'cpu_return_policy': {
            'r0': model.RESULT_SUCCESS, 'pc': hex(plan.trap_pc + 4),
            'only_two_registers_written': True,
            'trap_pc': hex(plan.trap_pc), 'caller_pc': hex(plan.frozen_lr & ~1),
            'caller_lr_was_thumb': bool(plan.frozen_lr & 1),
            'mode': 'arm',
            'source': THUNK_SOURCE},
        'boundary_checks': checks,
        'boundary_pre': pre,
        'boundary_post': post,
        'caller_decode': [{'pc': hex(pc), 'bytes_hex': raw, 'text': text}
                          for pc, raw, text in CALLER_DECODE],
        'caller_source': CALLER_SOURCE,
        'source': list(model.SOURCES),
        'counts': {'operations_at_commit': operation_index + 1,
                   'capacity': HISTORY_CAPACITY},
        'observer_policy': {'capacity': OBSERVER_CAPACITY,
                            'prospective_serialization': True,
                            'record_byte_cap': record_bound.MAX_RECORD_BYTES,
                            'observer_headroom_bytes': record_bound.OBSERVER_HEADROOM_BYTES},
    }


def _seal_record_size(record):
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


# ---------------------------------------------------------------------------
# undo / rollback
# ---------------------------------------------------------------------------
def _snapshot_state(runner, plan, uc) -> dict:
    """Capture the live containers/observations AND contents for a faithful undo."""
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
    records = getattr(runner, 'apt_target_platform_calls', None)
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
    if plan.transport is not None:
        capture(plan.transport, 'server_backend')
    # The live provider binding is model state too: a mid-transaction replacement
    # must be undone (and verified) exactly like any other replaced root.
    root_slots.append((plan.backend, 'target_platform_provider', _provider(plan)))
    return {
        'containers': containers, 'inner': inner, 'root_slots': root_slots,
        'records': (records, None if records is None else list(records)),
        'observers': (observers, None if observers is None else list(observers)),
        'current_id': manager.current_id, 'thread_state': kernel.thread_state,
        'exclusive_generation': manager.exclusive_generation,
        'exclusive_pending': manager.exclusive_pending,
        'events': (runner.events, list(runner.events)),
        'watch_owner': runner.watch_scope.owner_thread_id,
        'provider': _provider(plan).snapshot(),
        'provider_identity': _provider(plan),
        'apt_module': _module_record(plan.backend),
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
            if hasattr(runner, 'apt_target_platform_calls'):
                del runner.apt_target_platform_calls
        else:
            if getattr(runner, 'apt_target_platform_calls', None) is not records:
                runner.apt_target_platform_calls = records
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
        # The replaceable provider is restored EXACTLY ONCE by the rollback that
        # owns it (apply_transition's single call site). This function restores only
        # the graph and the other model state and never re-enters the provider: the
        # opaque restore contract does not promise idempotence.
        plan.backend.screen_capture_post_permission = undo['apt_module']['screen_capture_post_permission']
        plan.backend.screen_capture_commits = undo['apt_module']['screen_capture_commits']
        before_initialized, before_kernel_written, before_writes = undo['masks']
        ts.initialized[:] = before_initialized
        ts.kernel_written[:] = before_kernel_written
        ts.kernel_writes[:] = before_writes
        counters = undo['counters']
        plan.session.requests_seen = counters['requests_seen']
        plan.backend.requests_received = counters['requests_received']
        plan.backend.replies_sent = counters['replies_sent']
        plan.session.replies_sent = counters['session_replies_sent']
        if plan.server_session is not None:
            plan.server_session.requests_serviced = counters['server_requests_serviced']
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


def _restore_state_checks(runner, plan, undo) -> bool:
    kernel = plan.kernel
    manager = plan.manager
    ts = plan.thread
    checks = {
        'containers': all(getattr(manager, name) is undo['containers'][name][0]
                          and getattr(manager, name) == undo['containers'][name][1]
                          for name in _MANAGER_CONTAINERS),
        'inner': all(manager.backing_waiters.get(backing_key) is waiters and waiters == contents
                     for backing_key, waiters, contents in undo['inner'].values()),
        'records': (undo['records'][0] is None
                    or (getattr(runner, 'apt_target_platform_calls', None)
                        is undo['records'][0]
                        and runner.apt_target_platform_calls == undo['records'][1])),
        'observers': (_OBSERVERS.get(runner) is None if undo['observers'][0] is None
                      else (_OBSERVERS.get(runner) is undo['observers'][0]
                            and list(_OBSERVERS.get(runner, ())) == undo['observers'][1])),
        'apt_module': _module_record(plan.backend) == undo['apt_module'],
        'provider_binding': (getattr(plan.backend, 'target_platform_provider', None)
                             is _provider(plan)),
        'masks': (bytes(ts.initialized) == undo['masks'][0]
                  and bytes(ts.kernel_written) == undo['masks'][1]
                  and ts.kernel_writes == undo['masks'][2]),
        'counters': _counters(kernel, plan.session, plan.backend) == undo['counters'],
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
    """Restore/verify the CPU inside a protected recovery stage (never raises)."""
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
                'apt target platform rollback context restore attempted; monitor clear unverified')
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
        except Exception as error:  # noqa: BLE001 - an unreadable readback is never True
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


def binding_count(runner) -> int:
    observers = _OBSERVERS.get(runner)
    return len(observers) if observers else 0


def active(runner) -> tuple:
    """The observers that still expect the REAL continuation of their own commit.

    A completed witness stops receiving hooks, so a second query in the same run
    binds its own observer instead of merging two transactions into one record.
    """
    observers = _OBSERVERS.get(runner)
    if not observers:
        return ()
    return tuple(entry['observer'] for entry in observers
                 if entry.get('observer') is not None and not entry['observer'].complete)


# ---------------------------------------------------------------------------
# hook stages
# ---------------------------------------------------------------------------
def _fail(runner, pc, raw, rec, reason, reply_sent: bool | None = False) -> None:
    rec.update({'reply_sent': reply_sent, 'reason': reason})
    runner.srv_ipc_request = rec
    runner.srv_ipc_stop_detail = {'pc': pc, 'bytes': raw.hex(), 'mode': rec.get('mode'),
                                  'svc_immediate': 0x32, 'reason': reason,
                                  'ipc_request': rec, 'reply_sent': reply_sent,
                                  'detail': ('APT:A GetTargetPlatform request refused before any '
                                             'reply/Result/provider state; nothing was written')}
    runner.stop('srv_ipc_failclosed', runner.srv_ipc_stop_detail)


def request(runner, uc, pc, raw, mode, size, rec, answer, session) -> None:
    """Read-only validation inside the real SVC 0x32 hook; then stop the engine."""
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None or kernel.handles is None:
        _fail(runner, pc, raw, rec, 'apt_target_platform_missing_kernel')
        return
    plan = answer.apt_target_platform
    if plan is None or not isinstance(uc, Uc):
        _fail(runner, pc, raw, rec, 'apt_target_platform_missing_plan')
        return
    engine = cast(Any, uc)
    checked = model.prepare(kernel, session, plan.snapshot, uc)
    same_plan = (checked.get('ok') and checked['plan'].address == plan.address
                 and checked['plan'].backend is plan.backend
                 and checked['plan'].kernel is plan.kernel
                 and checked['plan'].session is plan.session
                 and checked['plan'].thread is plan.thread
                 and checked['plan'].manager is plan.manager
                 and checked['plan'].provider is plan.provider
                 and checked['plan'].target == plan.target
                 and checked['plan'].payload == plan.payload)
    if not same_plan or size != 4 or mode != 'arm':
        _fail(runner, pc, raw, rec, checked.get('reason') or 'apt_target_platform_plan_changed')
        return
    ts = kernel.thread_state
    try:
        if uc.reg_read(PC) != pc or raw != SVC32_RAW or bytes(uc.mem_read(pc, 4)) != SVC32_RAW:
            _fail(runner, pc, raw, rec, 'apt_target_platform_invalid_live_trap')
            return
        next_raw = bytes(uc.mem_read(pc + 4, 4))
        if engine.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
            _fail(runner, pc, raw, rec, 'apt_target_platform_current_tls_mismatch')
            return
        if uc.reg_read(R0) != session.handle:
            _fail(runner, pc, raw, rec, 'apt_target_platform_session_handle_mismatch')
            return
        if next_raw != CONTINUATION_RAW:
            rec['next_raw_hex'] = next_raw.hex()
            _fail(runner, pc, raw, rec, 'apt_target_platform_unsupported_continuation')
            return
        before_bytes = bytes(uc.mem_read(plan.address, model.REPLY_BYTES))
    except UcError as error:
        _fail(runner, pc, raw, rec, 'apt_target_platform_live_scene_unreadable',
              reply_sent=None)
        rec['error'] = record_bound.bounded_error(error)
        return
    if before_bytes[:model.DECLARED_SPAN] != plan.request_bytes:
        _fail(runner, pc, raw, rec, 'apt_target_platform_request_bytes_changed')
        return
    offset = plan.address - ts.slot_base
    if ([ts.initialized[offset + i] for i in range(model.DECLARED_SPAN)]
            != [1] * model.DECLARED_SPAN):
        _fail(runner, pc, raw, rec, 'apt_target_platform_request_not_fully_guest_known')
        return
    rec['registers_before'] = handle_boot.registers(uc)
    rec['request'] = {'address': hex(plan.address),
                      'bytes_hex': before_bytes[:model.DECLARED_SPAN].hex(),
                      'word': hex(model.REQUEST_HEADER),
                      'declared_span': plan.declared_span,
                      'fully_guest_known': True,
                      'reply_before_hex': before_bytes.hex()}
    rec['trap'] = {'pc': pc, 'raw_hex': raw.hex(), 'next_raw_hex': next_raw.hex(),
                   'mode': mode, 'size': size}
    try:
        plan.architecture = architecture_snapshot(uc)
        plan.trap_pc = pc
        plan.trap_raw = raw.hex()
        plan.trap_next_raw = next_raw.hex()
        plan.frozen_lr = uc.reg_read(LR)
        plan.frozen_sp = uc.reg_read(SP)
        plan.uc = uc
        plan.bindings['uc'] = uc
        plan.bindings['runner'] = runner
    except Exception as error:  # noqa: BLE001 - an unreadable scene is a refusal
        _fail(runner, pc, raw, rec, 'apt_target_platform_scene_capture_failed',
              reply_sent=None)
        rec['error'] = record_bound.bounded_error(error)
        return
    rec['caller'] = {'lr': hex(plan.frozen_lr), 'pc': hex(plan.frozen_lr & ~1),
                     'thumb': bool(plan.frozen_lr & 1), 'sp': hex(plan.frozen_sp),
                     'source': CALLER_SOURCE}
    runner._pending_apt_target_platform = {
        'kind': KIND, 'plan': plan, 'uc': uc, 'pc': pc, 'raw': raw.hex(),
        'session': session, 'rec': rec}
    uc.emu_stop()


def _root_failures(kernel, uc, plan, runner, values=True):
    """Strong-root identity/value failures against the private staged bindings."""
    import apt_screen_capture_3ds
    try:
        live = apt_screen_capture_3ds.roots(kernel, plan.session, uc=uc, runner=runner)
        return apt_screen_capture_3ds.root_mismatches(plan.bindings, live, values=values)
    except Exception as error:  # noqa: BLE001 - unreadable roots are not intact
        return ['roots_read=' + record_bound.bounded_error(error)]


def apply_transition(runner, uc):
    """Stopped-engine transaction: validate, write reply+provider+CPU, verify, or roll back."""
    def fail(reason, **extra):
        return {'ok': False, 'reason': reason, 'kind': KIND, 'guest_resumed': False,
                'terminal': True, **extra}

    pending = getattr(runner, '_pending_apt_target_platform', None)
    runner._pending_apt_target_platform = None
    if (not isinstance(pending, dict) or pending.get('kind') != KIND
            or pending.get('uc') is not uc or pending.get('raw') != SVC32_RAW.hex()):
        return fail('invalid_apt_target_platform_plan', transaction_committed=False,
                    reply_sent=False)
    kernel = runner.kernel
    plan = pending['plan']
    session = pending['session']
    if kernel is not plan.kernel or kernel.thread_manager is not plan.manager:
        return fail('stale_plan', transaction_committed=False, reply_sent=False)
    provider = plan.provider
    if getattr(plan.backend, 'target_platform_provider', None) is not provider:
        return fail('stale_plan', transaction_committed=False, reply_sent=False,
                    detail='the live backend no longer owns the planned provider')
    try:
        live_arch = architecture_snapshot(uc)
        if (live_arch != plan.architecture or uc.reg_read(PC) != pending['pc']
                or bytes(uc.mem_read(pending['pc'], 4)) != SVC32_RAW
                or bytes(uc.mem_read(pending['pc'] + 4, 4)) != CONTINUATION_RAW
                or bytes(uc.mem_read(plan.address, model.DECLARED_SPAN)) != plan.request_bytes):
            return fail('invalid_live_trap', transaction_committed=False, reply_sent=False)
        fresh = model.prepare(kernel, session, plan.snapshot, uc)
    except Exception as error:  # noqa: BLE001 - a malformed live graph is a refusal
        return fail('stale_plan', transaction_committed=False, reply_sent=False,
                    error=record_bound.bounded_error(error))
    if not fresh.get('ok'):
        return fail('stale_plan', transaction_committed=False, reply_sent=False,
                    detail=fresh.get('reason'))
    fresh_plan = fresh['plan']
    fresh_plan.bindings['uc'] = uc
    fresh_plan.bindings['runner'] = runner
    root_failures = _root_failures(kernel, uc, fresh_plan, runner)
    if root_failures:
        return fail('stale_plan', transaction_committed=False, reply_sent=False,
                    binding_failures=root_failures[:8])
    same = (fresh_plan.thread is plan.thread and fresh_plan.manager is plan.manager
            and fresh_plan.backend is plan.backend and fresh_plan.session is plan.session
            and fresh_plan.provider is plan.provider
            and fresh_plan.address == plan.address
            and fresh_plan.target == plan.target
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
        return fail('apt_target_platform_precommit_observation_failed',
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
        return fail('apt_target_platform_recovery_capture_failed',
                    transaction_committed=False, reply_sent=False,
                    restoration_confirmed=False, error=record_bound.bounded_error(error))
    ts = plan.thread
    backend = plan.backend
    manager = plan.manager
    runner.apt_target_platform_plan = plan
    before_bytes = plan.expected_reply_before
    # The provider query and its independent expectation are PART of the
    # protected transaction: their contract is read-only, but a contract is not a
    # guarantee, so a mutation followed by an exception/refusal must be undone by
    # the same verified rollback instead of escaping or being silently kept.
    stage = 'query'
    memory_attempted = False
    applied = None
    try:
        try:
            query = provider.query()
        except Exception as error:
            raise RuntimeError('provider query raised: '
                               + record_bound.bounded_error(error)) from error
        if (not isinstance(query, dict) or query.get('ok') is not True
                or query.get('known') is not True):
            raise _ControlledRefusal(
                'apt_target_platform_unknown',
                {'query_known': (query.get('known') if isinstance(query, dict) else None),
                 'query_ok': (query.get('ok') if isinstance(query, dict) else None)})
        # Typed: the enum values are ints, and ``False == 0`` must not pass.
        if type(query.get('value')) is not int:
            raise _ControlledRefusal(
                'apt_target_platform_target_not_supported',
                {'query_value_type': type(query.get('value')).__name__})
        if query['value'] != plan.target or query['value'] not in model.SUPPORTED_TARGETS:
            raise _ControlledRefusal(
                'apt_target_platform_target_not_supported',
                {'query_value': hex(query['value'])})
        stage = 'expected'
        try:
            expected = provider.expected_post(query, undo['provider'])
        except Exception as error:
            raise RuntimeError('provider expectation raised: '
                               + record_bound.bounded_error(error)) from error
        metadata = {'expected_ok': (expected.get('ok')
                                    if isinstance(expected, dict) else None),
                    'expected_value_type': type(expected.get('value')).__name__
                    if isinstance(expected, dict) else None,
                    'expected_queries_type': type(expected.get('queries')).__name__
                    if isinstance(expected, dict) else None}
        if not isinstance(expected, dict) or expected.get('ok') is not True:
            raise _ControlledRefusal('apt_target_platform_expected_mismatch', metadata)
        if type(expected.get('value')) is not int or expected['value'] != plan.target:
            raise _ControlledRefusal('apt_target_platform_expected_mismatch', metadata)
        # ``snapshot()`` is OPAQUE: the boot passes it back unchanged to
        # expected_post/restore and compares it whole, and never reads a field out of
        # it. The pre-boundary count therefore comes from the provider's PUBLIC record
        # (``record()`` -> {'queries', 'declared_effective_target', ...}), strictly typed.
        prior_record = pre['stable']['provider']
        prior_queries = (prior_record.get('queries')
                         if isinstance(prior_record, dict) else None)
        if type(prior_queries) is not int or prior_queries < 0:
            raise _ControlledRefusal(
                'apt_target_platform_provider_record_invalid',
                {'provider_record_queries_type': type(prior_queries).__name__})
        if (type(expected.get('queries')) is not int
                or expected['queries'] != prior_queries + 1):
            raise _ControlledRefusal('apt_target_platform_expected_mismatch', metadata)
        stage = 'provider'
        applied = provider.apply(query)
        if not isinstance(applied, dict) or applied.get('ok') is not True:
            raise RuntimeError('the provider refused its own query-count effect')
        if type(applied.get('queries')) is not int:
            raise RuntimeError('the provider query count is not a typed integer')
        if applied['queries'] != expected['queries']:
            raise RuntimeError('the provider query count does not match the expectation')
        _checkpoint('provider_state')
        stage = 'memory'
        memory_attempted = True
        readback = write_reply_verified(uc, plan.address, plan.payload)
        _checkpoint('memory_write')
        stage = 'mask'
        offset = plan.address - ts.slot_base
        before_marked = sum(ts.kernel_written[offset:offset + model.REPLY_BYTES])
        marked = ts.record_kernel_write(
            plan.address, model.REPLY_BYTES,
            'APT:A GetTargetPlatform 12B reply header+Result0+effective-target (0x101)',
            pending['pc'])
        if not all(ts.kernel_written[offset:offset + model.REPLY_BYTES]):
            raise RuntimeError('the 12 reply bytes are not kernel-written after the write')
        if marked != model.REPLY_BYTES - before_marked:
            raise RuntimeError('kernel-written mask delta is not the exact new reply bytes')
        _checkpoint('mask_mark')
        stage = 'cpu'
        expected_arch = copy.deepcopy(pre['cpu_architecture'])
        expected_arch['gpr']['r0'] = model.RESULT_SUCCESS
        expected_arch['gpr']['pc'] = pending['pc'] + 4
        uc.reg_write(R0, model.RESULT_SUCCESS)
        _checkpoint('cpu_r0')
        uc.reg_write(PC, pending['pc'] + 4)
        _checkpoint('cpu_pc')
        if architecture_snapshot(uc) != expected_arch:
            raise RuntimeError('GetTargetPlatform return architecture readback mismatch')
        stage = 'counters'
        backend.requests_received += 1
        _checkpoint('counter_requests_received')
        backend.replies_sent += 1
        _checkpoint('counter_replies_sent')
        session.replies_sent += 1
        _checkpoint('counter_session_replies')
        if plan.server_session is not None:
            plan.server_session.requests_serviced += 1
        _checkpoint('counter_server_serviced')
        kernel.sync_requests_answered += 1
        _checkpoint('counter_sync_answered')
        stage = 'post_observe'
        post_root_failures = _root_failures(kernel, uc, plan, runner, values=False)
        post = boundary_snapshot(runner, uc, plan)
        checks = boundary_checks(pre, post, plan, not post_root_failures, expected)
        if post_root_failures:
            raise RuntimeError('strong roots replaced during the transaction: '
                               + ','.join(post_root_failures[:8]))
        if not all(value is True for key, value in checks.items() if key != 'stable_components'):
            raise RuntimeError('GetTargetPlatform boundary invariant failed: '
                               + str({key: value for key, value in checks.items()
                                      if value is not True}))
        if not all(checks['stable_components'].values()):
            raise RuntimeError('GetTargetPlatform touched a stable component')
        _checkpoint('post_observe')
        stage = 'record'
        operations = getattr(runner, 'apt_target_platform_calls', None)
        if operations is None:
            runner.apt_target_platform_calls = operations = []
        if len(operations) >= HISTORY_CAPACITY:
            raise RuntimeError('GetTargetPlatform operation record capacity exceeded')
        record = _operation_record(plan, pre, post, checks, len(operations), readback,
                                   query, expected, applied)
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
        record['counts'].update({'handled_svcs_before': final['observations']['handled_svcs'],
                                 'hook_count_at_commit': runner.count})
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
            raise RuntimeError('GetTargetPlatform operation record exceeds the 64KiB bound '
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
        refusal = isinstance(error, _ControlledRefusal)
        if refusal and not _transaction_state_changed(runner, uc, plan, undo, pre, provider):
            # The provider really was read-only and said no: nothing to undo, no
            # counter, no record, no reply -- and only bounded metadata is reported.
            return fail(error.reason, transaction_committed=False, reply_sent=False,
                        stage=stage, controlled_refusal=True,
                        refusal_metadata=error.metadata,
                        detail=('the selected provider refused the query/expectation and no '
                                'state changed; no Result, reply or counter is fabricated'))
        bounded = record_bound.bounded_error(error)
        rollback_errors = []
        if memory_attempted:
            try:
                uc.mem_write(plan.address, before_bytes)
                memory_restored = (bytes(uc.mem_read(plan.address, model.REPLY_BYTES))
                                   == before_bytes)
                if not memory_restored:
                    rollback_errors.append('reply restoration readback mismatch')
            except Exception as restore_error:  # noqa: BLE001 - rollback must not escape
                rollback_errors.append('reply restoration: '
                                       + record_bound.bounded_error(restore_error))
                memory_restored = False
        else:
            memory_restored = True
        provider_restored = None
        provider_restore_invocations = 0
        if provider is not undo['provider_identity']:
            # A replaced provider object cannot be restored; do NOT call restore on
            # the impostor (the opaque contract does not promise anything for it).
            provider_restored = False
            rollback_errors.append('provider object replaced; state cannot be restored')
        else:
            # EXACTLY ONE restore per rollback (the single call site below); the
            # graph/other-model restore never re-enters the provider.
            provider_restore_invocations = 1
            try:
                restored = provider.restore(undo['provider'])
                provider_restored = (isinstance(restored, dict)
                                     and restored.get('ok') is True
                                     and restored.get('reason') is None
                                     and provider.snapshot() == undo['provider'])
                if not provider_restored:
                    rollback_errors.append('provider state restoration unverified')
            except Exception as restore_error:  # noqa: BLE001 - rollback must not escape
                rollback_errors.append('provider restore: '
                                       + record_bound.bounded_error(restore_error))
                provider_restored = False
        model_restored, state_error = False, None
        try:
            model_restored, state_error = _restore_state(runner, plan, undo)
        except Exception as rollback_error:  # noqa: BLE001 - rollback must not escape
            rollback_errors.append('restore_state=' + record_bound.bounded_error(rollback_error))
        if state_error:
            rollback_errors.append('restore_state_check='
                                   + record_bound.bounded_error(state_error))
        cpu_restored, cpu_verdict, restore_attempted, cpu_error = _restore_cpu(
            uc, manager, plan, recovery, pre)
        if cpu_error:
            rollback_errors.append('cpu=' + str(cpu_error))
        # Revoke the exclusive-monitor trust AFTER the graph restore was attempted,
        # then read the ACTUAL model state back: a constant is never the claim.
        exclusive_now: dict | None = None
        trust_revoked = False
        exclusive_attempted = False
        try:
            exclusive_attempted = True
            exclusive_boot.context_loaded(
                manager, ts.thread_id,
                'apt target platform rollback finished; exclusive monitor trust revoked')
        except Exception as monitor_error:  # noqa: BLE001 - a miss is reported, never hidden
            rollback_errors.append('exclusive_revoke='
                                   + record_bound.bounded_error(monitor_error))
        try:
            exclusive_now = manager.exclusive if isinstance(manager.exclusive, dict) else None
            trust_revoked = bool(exclusive_now is not None
                                 and exclusive_now.get('trusted') is False)
        except Exception as read_error:  # noqa: BLE001 - unreadable trust is not trust
            rollback_errors.append('exclusive_read='
                                   + record_bound.bounded_error(read_error))
            exclusive_now = None
            trust_revoked = False
        if not trust_revoked:
            rollback_errors.append('exclusive monitor trust not confirmed revoked')
        restored_state = bool(memory_restored and model_restored and provider_restored)
        confirmed = bool(restored_state and cpu_restored and trust_revoked)
        operations = getattr(runner, 'apt_target_platform_calls', None)
        committed = None if not confirmed else False
        detail = {
            'ok': False,
            'reason': ('apt_target_platform_transaction_rolled_back' if confirmed
                       else 'apt_target_platform_transaction_rollback_failed'),
            'kind': KIND, 'stage': stage, 'error': bounded,
            'failure_kind': ('controlled_refusal' if refusal else 'fault'),
            'failure_reason': (error.reason if refusal else None),
            'refusal_metadata': (error.metadata if refusal else None),
            'transaction_committed': committed,
            'reply_sent': False if confirmed else None,
            'guest_resumed': False, 'terminal': True,
            'restoration_confirmed': confirmed,
            'provider_state_restored': provider_restored,
            'provider_restore_invocations': provider_restore_invocations,
            'reply_bytes_restored': memory_restored,
            'model_state_restored': model_restored,
            'cpu_restored': cpu_restored, 'cpu_restore_verdict': cpu_verdict,
            'cpu_context_restore_attempted': restore_attempted,
            'rollback_errors': rollback_errors[:8],
            'exclusive_trust_revoked': trust_revoked,
            'exclusive_revoke_attempted': exclusive_attempted,
            'exclusive_monitor': ({
                'thread_id': exclusive_now.get('thread_id'),
                'trusted': exclusive_now.get('trusted'),
                'reason': exclusive_now.get('reason'),
                'backend_monitor_clear_verified':
                    exclusive_now.get('backend_monitor_clear_verified')}
                if isinstance(exclusive_now, dict) else None),
            'records_after_rollback': len(operations or ()),
            'source': list(model.SOURCES),
            'detail': ('the reply/Result, the provider state and every counter were rolled '
                       'back; no success is implied. The verdict is False only when every '
                       'part (including the ACTUAL exclusive-monitor trust state) was '
                       're-read and verified, otherwise None'),
        }
        runner.stop(detail['reason'], detail)
        return detail
    return {'ok': True, 'kind': KIND, 'transaction_committed': committed,
            'reply_sent': True, 'guest_resumed': False, 'terminal': False,
            'record': operations[-1], 'counters': record['counters'],
            'provider': record['provider'], 'reply': record['reply'],
            'checks': checks}


# ---------------------------------------------------------------------------
# native continuation observer (read-only)
# ---------------------------------------------------------------------------
class ObserverError(RuntimeError):
    """A post-commit observation that cannot be completed honestly."""

    def __init__(self, reason: str, detail: dict | None = None):
        super().__init__(reason)
        self.reason = reason
        self.detail = detail or {}


class NativeObserver:
    """Strong-identity, bounded READ-ONLY witness of the real 0x101 caller.

    Bound at commit time to the ACTUAL ``Kernel3DS``, ``ThreadManager``,
    ``ThreadState`` and Unicorn engine. Every hook re-validates that binding; a
    numeric thread id alone is never enough.

    The witness closes only when the ORIGINAL guest instructions really ran:
    ``bx lr`` (ARM thunk) -> the caller's ``cmp``/``blt`` (evaluated, and the LT
    must be NOT taken because the transport Result is 0) -> the caller's
    ``ldrb`` of TLS+0x88 (word 2) -> its ``strb`` through the caller's own out
    pointer (a real UC write, read back at the next instruction) -> its ``ldr``
    of TLS+0x84 (word 1). The two reply words are therefore two SEPARATE real
    reads at their own PCs with their own destinations; equality of the two zero
    values never proves either load.
    """

    def __init__(self, kernel, plan, trap_pc, uc, created_count):
        self.kernel = kernel
        self.manager = kernel.thread_manager
        self.thread = plan.thread
        self.uc = uc
        self.owner_thread_id = plan.thread.thread_id
        self.slot_base = plan.thread.slot_base
        self.slot_size = plan.thread.slot_size
        self.slot_index = plan.thread.slot_index
        self.trap_pc = trap_pc
        self.caller_pc = plan.frozen_lr & ~1
        self.caller_lr = plan.frozen_lr
        self.return_pc = trap_pc + 4
        self.reply_address = plan.address
        self.result_address = plan.address + model.RESULT_OFFSET
        self.target_address = plan.address + model.TARGET_OFFSET
        self.target_value = plan.target
        self.created_count = created_count
        self.instructions: list[dict] = []
        self.reads: list[dict] = []
        self.stores: list[dict] = []
        self.pending_reads: list[dict] = []
        self.pending_store: dict | None = None
        self.violations: list[dict] = []
        self.cap_refusals: list[dict] = []
        self.hooks = 0
        self.complete = False
        self.had_guest_execution = False
        self.out_pointer: int | None = None

    # -- identity ---------------------------------------------------------
    def _owner_state(self, runner, uc, where: str, pc: int | None) -> str:
        reasons: list[str] = []
        manager = self.manager
        if runner.kernel is not self.kernel:
            reasons.append('foreign_kernel')
        if self.kernel.thread_manager is not manager:
            reasons.append('foreign_manager')
        if uc is not self.uc:
            reasons.append('foreign_uc')
        if manager is None:
            reasons.append('missing_manager')
        else:
            if manager.threads.get(self.owner_thread_id) is not self.thread:
                reasons.append('owner_thread_object_replaced')
            if (self.thread.slot_base != self.slot_base
                    or self.thread.slot_size != self.slot_size
                    or self.thread.slot_index != self.slot_index):
                reasons.append('owner_slot_metadata_changed')
            current = manager.current_id
            if current == self.owner_thread_id:
                if manager.threads.get(current) is not self.thread:
                    reasons.append('current_object_mismatch')
                if manager.status.get(current) != 'Running':
                    reasons.append('current_not_running')
                if self.kernel.thread_state is not self.thread:
                    reasons.append('kernel_thread_state_mismatch')
                try:
                    tpidruro = uc.cpr_read(15, 0, 13, 0, 3, 0, False)
                except Exception:  # noqa: BLE001 - an unreadable CP15 value is not trust
                    tpidruro = None
                if tpidruro != self.slot_base:
                    reasons.append('tpidruro_mismatch')
        if reasons:
            self.violations.append({'where': where, 'pc': pc, 'reasons': reasons,
                                    'counter': runner.count,
                                    'current_id': getattr(manager, 'current_id', None),
                                    'thread_id': self.owner_thread_id})
            if self.hooks >= 1:
                self.had_guest_execution = True
            raise ObserverError('apt_target_platform_observer_identity_mismatch',
                               {'reasons': reasons, 'where': where, 'pc': pc})
        if manager is not None and manager.current_id != self.owner_thread_id:
            return 'other'
        return 'owner'

    def _cap(self, reason: str, **detail) -> None:
        for entry in self.cap_refusals:
            if entry['reason'] == reason:
                return
        self.cap_refusals.append({'reason': reason, 'cap': detail.pop('cap', None), **detail})

    # -- code hooks -------------------------------------------------------
    def on_code(self, runner, uc, pc: int) -> None:
        if runner.stopped:
            return
        ownership = self._owner_state(runner, uc, 'on_code', pc)
        if ownership != 'owner':
            return
        mode = 'thumb' if uc.reg_read(CPSR) & 0x20 else 'arm'
        if self.pending_reads:
            self._close_reads(runner, uc, pc, mode)
        if self.pending_store is not None:
            self._close_store(runner, uc, pc, mode)
        if self.complete:
            return
        if self.hooks >= OBSERVER_CAPACITY * 4:
            self._cap('apt_target_platform_observer_hook_cap', cap=OBSERVER_CAPACITY * 4, pc=pc)
            raise ObserverError('apt_target_platform_observer_hook_cap', {'pc': pc})
        self.hooks += 1
        architecture = architecture_snapshot(uc)
        raw = watch_boot.read(uc, pc, 4)
        entry = {'pc': pc, 'mode': mode, 'bytes': raw.hex(), 'hook_counter': runner.count,
                 'architecture': architecture}
        if not self.instructions and pc == self.return_pc:
            entry['kind'] = 'svc_return'
            entry['source'] = ('actual CPU code hook at the committed return PC; the kernel '
                              'staged R0/PC itself, so this hook alone does NOT prove the '
                              'ARM `bx lr` executed')
            self.instructions.append(entry)
            return
        kind = self._kind_at(pc)
        if kind is None:
            entry['kind'] = 'unexpected_pc'
            self.instructions.append(entry)
            self.complete = True
            raise ObserverError('apt_target_platform_native_wrong_caller',
                                {'pc': pc, 'expected_caller': self.caller_pc})
        self.had_guest_execution = True
        entry['kind'] = kind
        entry['expected_bytes'] = CALLER_BYTES[kind].hex()
        if raw[:len(CALLER_BYTES[kind])] != CALLER_BYTES[kind]:
            self.instructions.append(entry)
            self.complete = True
            raise ObserverError('apt_target_platform_native_bytes_changed',
                                {'pc': pc, 'kind': kind, 'bytes': raw.hex()})
        if kind == 'blt':
            cpsr = uc.reg_read(CPSR)
            n = bool(cpsr & 0x80000000)
            v = bool(cpsr & 0x00000008)
            entry['condition'] = 'LT'
            entry['condition_true'] = n != v
            entry['flags'] = {'n': n, 'z': bool(cpsr & 0x40000000),
                              'c': bool(cpsr & 0x20000000), 'v': v}
            entry['taken'] = n != v
            if n != v:
                self.instructions.append(entry)
                self.complete = True
                raise ObserverError('apt_target_platform_native_wrong_condition',
                                    {'pc': pc, 'cpsr': hex(cpsr)})
            entry['not_taken_proof'] = ('the LT condition is false for transport Result 0 and '
                                        'the next same-owner hook is the sequential '
                                        f'{hex(pc + 2)}')
        if kind == 'guest_out_store':
            holder = uc.reg_read(R4) if mode == 'thumb' else None
            self.out_pointer = holder
            entry['out_pointer'] = hex(holder) if holder is not None else None
            entry['expected_value'] = self.target_value
        self.instructions.append(entry)
        if kind == 'return':
            self.complete = True

    def _kind_at(self, pc: int):
        if pc == self.return_pc:
            return 'svc_return'
        return CALLER_OFFSETS.get(pc - self.caller_pc)

    # -- data hooks -------------------------------------------------------
    def on_read(self, runner, uc, address: int, size: int) -> None:
        if runner.stopped:
            return
        ownership = self._owner_state(runner, uc, 'on_read', None)
        if ownership != 'owner':
            return
        is_result = address == self.result_address and size == 4
        is_target = address == self.target_address and size == 1
        if not (is_result or is_target):
            return  # another owned TLS read is NOT this reply word
        if len(self.reads) >= OBSERVER_CAPACITY:
            self._cap('apt_target_platform_reply_read_cap', cap=OBSERVER_CAPACITY,
                      address=hex(address), size=size)
            raise ObserverError('apt_target_platform_reply_read_cap',
                                {'read_index': len(self.reads) + 1, 'cap': OBSERVER_CAPACITY})
        pc = uc.reg_read(PC)
        cpsr = uc.reg_read(CPSR)
        mode = 'thumb' if cpsr & 0x20 else 'arm'
        data = watch_boot.read(uc, address, size)  # observation read, never a guest write
        self.had_guest_execution = True
        capture = {'address': hex(address), 'size': size, 'bytes': data.hex(),
                   'pc': pc, 'mode': mode, 'read_counter': runner.count,
                   'word_index_in_reply': (address - self.reply_address) // 4,
                   'value': int.from_bytes(data, 'little'),
                   'kind': ('result_word' if address == self.result_address
                            else 'target_word' if address == self.target_address
                            else 'other_reply_word'),
                   'producer': ('the ORIGINAL guest instruction read the kernel reply; the host '
                                'only observed the engine read hook and did not consume it')}
        if (pc != self.caller_pc + (RESULT_READ_OFFSET if is_result
                                    else TARGET_READ_OFFSET)
                or mode != 'thumb'):
            capture['state'] = 'incomplete'
            capture['incomplete_reason'] = 'unexpected_read_pc'
            self.reads.append(capture)
            raise ObserverError('apt_target_platform_native_wrong_reader',
                                {'pc': pc, 'address': hex(address)})
        capture['instruction_bytes'] = watch_boot.read(uc, pc, 2).hex()
        capture['state'] = 'pending'
        self.reads.append(capture)
        self.pending_reads.append(capture)

    def _close_reads(self, runner, uc, pc: int, mode: str) -> None:
        architecture = architecture_snapshot(uc)
        for capture in self.pending_reads:
            expected_pc = capture['pc'] + 2
            capture['next_pc'] = pc
            capture['next_architecture'] = architecture
            capture['next_hook_counter'] = runner.count
            if pc != expected_pc:
                capture['state'] = 'incomplete'
                capture['incomplete_reason'] = 'non_sequential_pc'
                capture['expected_next_pc'] = expected_pc
                continue
            if mode != 'thumb':
                capture['state'] = 'incomplete'
                capture['incomplete_reason'] = 'mode_changed'
                continue
            if runner.count <= capture['read_counter']:
                capture['state'] = 'incomplete'
                capture['incomplete_reason'] = 'hook_counter_did_not_advance'
                continue
            destination = 'r0'
            value = architecture['gpr'].get(destination)
            capture['destination_register'] = destination
            capture['destination_value'] = value
            capture['ldr_completed'] = value == capture['value']
            capture['state'] = 'completed' if capture['ldr_completed'] else 'mismatch'
            capture['observed_closed_at'] = 'next_same_owner_instruction'
        self.pending_reads = []

    def on_store(self, runner, uc, address: int, size: int, value: int) -> None:
        """A REAL guest store observed by the engine's own write hook."""
        if runner.stopped or self.complete:
            return
        ownership = self._owner_state(runner, uc, 'on_store', None)
        if ownership != 'owner':
            return
        pc = uc.reg_read(PC)
        if pc != self.caller_pc + STORE_OFFSET:
            return
        if self.out_pointer is not None and address != self.out_pointer:
            raise ObserverError('apt_target_platform_native_wrong_out_pointer',
                                {'address': hex(address),
                                 'expected': hex(self.out_pointer)})
        record = {'address': hex(address), 'size': size, 'value': value,
                  'pc': pc, 'store_counter': runner.count,
                  'instruction_bytes': watch_boot.read(uc, pc, 2).hex(),
                  'producer': ('the ORIGINAL guest `strb` really stored the byte it loaded '
                               'from the reply; the host never wrote this address'),
                  'state': 'pending'}
        self.stores.append(record)
        self.pending_store = record

    def _close_store(self, runner, uc, pc: int, mode: str) -> None:
        record = self.pending_store
        self.pending_store = None
        if record is None:
            return
        expected_pc = int(record['pc']) + 2
        record['next_pc'] = pc
        record['next_hook_counter'] = runner.count
        if pc != expected_pc:
            record['state'] = 'incomplete'
            record['incomplete_reason'] = 'non_sequential_pc'
            return
        if runner.count <= record['store_counter']:
            record['state'] = 'incomplete'
            record['incomplete_reason'] = 'hook_counter_did_not_advance'
            return
        readback = watch_boot.read(uc, int(record['address'], 16), record['size'])
        record['readback_hex'] = readback.hex()
        record['readback_by_next_hook'] = readback == record['value'].to_bytes(record['size'], 'little')
        record['guest_store_confirmed'] = bool(record['readback_by_next_hook'])
        record['state'] = 'completed' if record['guest_store_confirmed'] else 'mismatch'

    # -- reporting --------------------------------------------------------
    def finish(self) -> None:
        """Run end: unfinished witnesses are INCOMPLETE; never back-filled."""
        for capture in self.pending_reads:
            capture['state'] = 'incomplete'
            capture['incomplete_reason'] = 'no_next_same_owner_hook_before_run_end'
        self.pending_reads = []
        if self.pending_store is not None:
            self.pending_store['state'] = 'incomplete'
            self.pending_store['incomplete_reason'] = 'no_next_same_owner_hook_before_run_end'
            self.pending_store = None

    def result_read(self) -> dict | None:
        for capture in self.reads:
            if capture.get('kind') == 'result_word':
                return capture
        return None

    def target_read(self) -> dict | None:
        for capture in self.reads:
            if capture.get('kind') == 'target_word':
                return capture
        return None

    def as_record(self) -> dict:
        result, target = self.result_read(), self.target_read()
        distinct = bool(
            result is not None and target is not None
            and result['address'] != target['address']
            and result['size'] != target['size']
            and result.get('pc') != target.get('pc')
            and result.get('instruction_bytes') != target.get('instruction_bytes')
            and result.get('read_counter') != target.get('read_counter'))
        stores_complete = bool(self.stores) and all(
            store.get('guest_store_confirmed') is True for store in self.stores)
        # The stored byte must be the byte the caller really loaded from reply
        # word 2: a store whose value came from word 1 never proves word 2.
        stores_match_target = bool(
            target is not None and target.get('state') == 'completed'
            and all(store.get('value') == target.get('value') for store in self.stores))
        return {
            'owner_thread_id': self.owner_thread_id,
            'owner_identity': {'thread_id': self.owner_thread_id,
                               'slot_base': hex(self.slot_base),
                               'slot_size': self.slot_size,
                               'slot_index': self.slot_index},
            'bound_identity': ('actual Kernel3DS/ThreadManager/ThreadState/engine captured '
                               'at commit; their objects are never part of this record'),
            'created_counter': self.created_count,
            'trap_pc': self.trap_pc,
            'return_pc': self.return_pc,
            'caller_pc': hex(self.caller_pc),
            'caller_lr': hex(self.caller_lr),
            'caller_source': CALLER_SOURCE,
            'reply_range': {'address': hex(self.reply_address),
                            'size': model.REPLY_BYTES},
            'result_word': {'address': hex(self.result_address),
                            'expected_value': model.RESULT_SUCCESS},
            'target_word': {'address': hex(self.target_address),
                            'expected_value': self.target_value},
            'hooks_used': self.hooks,
            'complete': self.complete,
            'instructions': copy.deepcopy(self.instructions),
            'reads': copy.deepcopy(self.reads),
            'stores': copy.deepcopy(self.stores),
            'pending_reads_at_finish': copy.deepcopy(self.pending_reads),
            'result_word_read_completed': bool(result and result.get('state') == 'completed'),
            'target_word_read_completed': bool(target and target.get('state') == 'completed'),
            'word1_and_word2_reads_are_distinct': distinct,
            'guest_out_store_completed': stores_complete,
            'guest_out_store_value_is_the_target_word_byte': stores_match_target,
            'proves_word2_reached_guest_memory': bool(stores_complete and stores_match_target),
            'had_guest_execution': self.had_guest_execution,
            'identity_violations': copy.deepcopy(self.violations),
            'cap_refusals': copy.deepcopy(self.cap_refusals),
            'read_only': True,
            'observation_only': True,
            'skipped_instructions': 0,
            'stubbed_function': False,
            'limit': ('observation only: no guest register/memory write, the kernel reply '
                      'write is not a native guest store, another owner thread is never '
                      'merged, and only a real same-owner continuation with the pinned '
                      'bytes closes a witness'),
        }


def _register_observer(runner, record, plan, uc) -> None:
    observers = _OBSERVERS.get(runner)
    if observers is None:
        observers = _OBSERVERS[runner] = []
    if len(observers) >= OBSERVER_CAPACITY:
        raise ObserverError('apt_target_platform_observer_capacity', {'cap': OBSERVER_CAPACITY})
    observer = NativeObserver(plan.kernel, plan, plan.trap_pc, uc, runner.count)
    candidate = {**record, 'native_consumption': observer.as_record()}
    projected = record_bound.record_bytes(candidate)
    if projected + record_bound.OBSERVER_HEADROOM_BYTES >= record_bound.MAX_RECORD_BYTES:
        record['observer_capacity_refusal'] = record_bound.observer_refusal(
            stage='pre_commit_registration',
            latched_bytes=record_bound.record_bytes(record),
            projected_bytes=projected)
        raise ObserverError('apt_target_platform_observer_record_capacity',
                            {'projected_bytes': projected})
    observers.append({'record': record, 'observer': observer})


def capture_read(runner, uc, address: int, size: int) -> None:
    """Engine read hook: feed every still-open observer, read-only."""
    for observer in active(runner):
        if runner.stopped:
            return
        try:
            observer.on_read(runner, uc, address, size)
        except ObserverError as error:
            _observer_stop(runner, uc, 'on_read', error, observer)
        except Exception as error:  # noqa: BLE001 - observation only, never a rollback
            _observer_stop(runner, uc, 'on_read', ObserverError(
                'apt_target_platform_observer_failed',
                {'error': type(error).__name__, 'detail': str(error)[:200]}), observer)


def capture_store(runner, uc, address: int, size: int, value: int) -> None:
    """Engine write hook: observe the ORIGINAL guest store through its out pointer."""
    for observer in active(runner):
        if runner.stopped:
            return
        try:
            observer.on_store(runner, uc, address, size, value)
        except ObserverError as error:
            _observer_stop(runner, uc, 'on_store', error, observer)
        except Exception as error:  # noqa: BLE001 - observation only, never a rollback
            _observer_stop(runner, uc, 'on_store', ObserverError(
                'apt_target_platform_observer_failed', {'error': type(error).__name__}), observer)


def observe(runner, uc, pc: int, size: int) -> None:
    """Engine code hook: advance the bound native witnesses, read-only."""
    for observer in active(runner):
        if runner.stopped:
            return
        try:
            observer.on_code(runner, uc, pc)
        except ObserverError as error:
            _observer_stop(runner, uc, 'on_code', error, observer)


def _observer_stop(runner, uc, where: str, error: Exception, observer) -> None:
    """A post-commit observation fault: STOP honestly, never fake a rollback."""
    detail = postcommit_stop_detail(runner, uc, where, error, observer)
    runner.stop('apt_target_platform_postcommit_observation_failed', detail)


def postcommit_stop_detail(runner, uc, phase: str, error: Exception, observer,
                           pc: int | None = None) -> dict:
    """Honest terminal report for a REAL commit whose observation then failed."""
    operations = getattr(runner, 'apt_target_platform_calls', None) or []
    record = operations[-1] if operations else {}
    plan = getattr(runner, 'apt_target_platform_plan', None)
    reply_memory = None
    if isinstance(record, dict) and record.get('reply'):
        try:
            reply_memory = watch_boot.read(uc, int(record['reply']['address'], 16),
                                           model.REPLY_BYTES).hex()
        except Exception:  # noqa: BLE001 - a failed readback is reported as unknown
            reply_memory = None
    if pc is None:
        try:
            pc = uc.reg_read(PC)
        except Exception:  # noqa: BLE001
            pc = None
    mode = None
    try:
        mode = 'thumb' if uc.reg_read(CPSR) & 0x20 else 'arm'
    except Exception:  # noqa: BLE001 - an unreadable CPSR is reported as unknown
        mode = None
    return {
        'reason': 'apt_target_platform_postcommit_observation_failed',
        'phase': phase,
        'error_reason': getattr(error, 'reason', type(error).__name__),
        'error': record_bound.bounded_text(str(error)),
        'error_detail': getattr(error, 'detail', None),
        'pc': pc,
        'mode': mode,
        'bytes': watch_boot.read(uc, pc, 4).hex() if pc is not None else None,
        'svc_pc': (record.get('cpu_return_policy', {}).get('trap_pc')
                   if isinstance(record, dict) else None),
        'committed': True,
        'transaction_committed': True,
        'reply_sent': True,
        'guest_resumed': bool(getattr(observer, 'had_guest_execution', False)),
        'terminal': True,
        'unrecoverable': False,
        'reply': record.get('reply') if isinstance(record, dict) else None,
        'reply_memory_hex': reply_memory,
        'provider_after': record.get('provider') if isinstance(record, dict) else None,
        'counters_after': record.get('counters') if isinstance(record, dict) else None,
        'native_consumption': observer.as_record() if observer is not None else None,
        'transactions': copy.deepcopy(operations),
        'plan_present': plan is not None,
        'detail': ('the 12B Reply, the Result and the provider query are committed and were '
                   'NOT rolled back; the post-commit observation failed, so the guest is not '
                   'allowed to continue'),
    }


def record(runner) -> dict | None:
    """Bounded run report for the opt-in policy; None when the policy is off."""
    kernel = runner.kernel
    policy = getattr(kernel, 'apt_target_platform', 'none') if kernel is not None else 'none'
    if policy == 'none':
        return None
    for entry in list(_OBSERVERS.get(runner, ())):
        observer = entry.get('observer')
        transaction = entry['record']
        if observer is not None:
            observer.finish()
            transaction['native_consumption'] = observer.as_record()
            size = record_bound.record_bytes(transaction)
            if size > record_bound.MAX_RECORD_BYTES:
                runner.apt_target_platform_calls.remove(transaction)
                runner.apt_target_platform_refusals.append(
                    {'reason': 'apt_target_platform_record_too_large_after_observation',
                     'bytes': size, 'cap': record_bound.MAX_RECORD_BYTES,
                     'committed': True})
    backend = None
    if kernel is not None and kernel.service_registry.get('APT:A') is not None:
        backend = kernel.service_registry['APT:A'].transport.server_backend
    provider = getattr(backend, 'target_platform_provider', None)
    return {
        'policy': policy,
        'provider': (provider.record() if provider is not None else None),
        'transactions': getattr(runner, 'apt_target_platform_calls', []),
        'refusals': getattr(runner, 'apt_target_platform_refusals', []),
        'record_cap': HISTORY_CAPACITY,
        'record_byte_cap': record_bound.MAX_RECORD_BYTES,
        'observer_headroom_bytes': record_bound.OBSERVER_HEADROOM_BYTES,
        'observer_capacity': OBSERVER_CAPACITY,
        'limits': ('explicit opt-in GetTargetPlatform (0x101) subset only; every other APT '
                   'command/header/ownership case fails closed with no Result; the effective '
                   'target is a declared compatibility value, never a hardware observation, '
                   'and no PTM/NS query is performed'),
    }
