"""DEFAULT-OFF APT GlanceParameter (command E) runner integration + bounded observation.

Enabled only by ``--apt-parameters glance-wakeup`` (kernel policy
``apt_parameters``); the default ``none`` keeps the accepted
``apt_command_unimplemented`` stop. This module owns exactly one transaction per
SVC 0x32 GlanceParameter request:

* the plan is prepared by :mod:`apt_glance_3ds` inside the dispatch
  preparation (typed answer field, no counter charged there),
* :func:`apt_glance_boot.commit` performs the three host staging writes, the
  fresh readbacks, the CPU transport return and the five completion counters,
* this module only RECORDS the outcome and installs a read-only,
  owner-scoped observer for the original guest's own continuation.

Failure honesty: a refused/failed transaction stops the run with the commit's
``committed`` value verbatim (True/False/None). A failure while building or
observing metadata AFTER a verified commit never turns that True into a fake
rollback.

Observation is read-only (no guest register/memory writes) and never treats the
kernel's own reply write as a native guest store. A missing next hook is
reported ``incomplete`` at run end, never back-filled.
"""
from __future__ import annotations

import copy
import json

import capstone
from capstone import CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB, CS_OP_MEM, CS_OP_REG
from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_PC

import apt_glance_3ds as model
import apt_glance_boot as boot
import apt_mutex_3ds
import handle_boot
import kernel_3ds
import service_handles_3ds
import watch_boot

COMMAND_GLANCE = 0xE
MAX_RECORDS = 8
MAX_RECORD_BYTES = 65536
MAX_REPLY_READS = 8
MAX_RETURN_HOOKS = 2


def check_cli(args) -> str | None:
    """Explicit dependency gate for ``--apt-parameters glance-wakeup``.

    Returns an error string (tool error, exit 2) or None. The function NEVER
    enables another flag implicitly: every prerequisite must be explicit.
    """
    policy = getattr(args, 'apt_parameters', 'none')
    if policy == 'none':
        return None
    if policy not in kernel_3ds.APT_PARAMETER_POLICIES:
        return f'unknown --apt-parameters {policy!r} (known: ' \
               + ', '.join(kernel_3ds.APT_PARAMETER_POLICIES) + ')'
    missing = []
    if getattr(args, 'kernel', None) not in kernel_3ds.Kernel3DS.SRV_MODES:
        missing.append('--kernel minimal-srv-connect')
    if getattr(args, 'process_context', None) != 'ctr-exheader':
        missing.append('--process-context ctr-exheader')
    if getattr(args, 'thread_context', None) != 'kernel-tls':
        missing.append('--thread-context kernel-tls')
    if getattr(args, 'fp_context', None) != 'kernel-enabled-vfp':
        missing.append('--fp-context kernel-enabled-vfp')
    if getattr(args, 'srv_protocol', None) != 'app-notifications':
        missing.append('--srv-protocol app-notifications')
    handles = getattr(args, 'service_handles', None)
    if not isinstance(handles, str) or not service_handles_3ds.apt_enabled(handles):
        missing.append('--service-handles apt-capable profile (apt-a, apt-a-and-ndm-u '
                       'or apt-a-and-ndm-u-and-fs-user)')
    if getattr(args, 'apt_lock', None) == 'none':
        missing.append('--apt-lock get-lock-attr0')
    if getattr(args, 'mutex_waits', None) not in apt_mutex_3ds.FIRST_ACQUIRE_PROFILES:
        missing.append('--mutex-waits apt-unlocked')
    if getattr(args, 'apt_init', None) != 'application-first':
        missing.append('--apt-init application-first')
    if getattr(args, 'threading', None) in (None, 'none'):
        missing.append('--threading <real ThreadManager policy>')
    if getattr(args, 'system_profile', None) != 'old3ds-exheader':
        missing.append('--system-profile old3ds-exheader')
    if getattr(args, 'resource_limits', None) != 'application-commit':
        missing.append('--resource-limits application-commit')
    if missing:
        return ('--apt-parameters glance-wakeup requires ' + ', '.join(missing)
                + '; the tool will not enable another flag implicitly')
    return None


class ObserverError(RuntimeError):
    """A post-commit observation that cannot be completed honestly."""

    def __init__(self, reason: str, detail: dict | None = None):
        super().__init__(reason)
        self.reason = reason
        self.detail = detail or {}


_ARM_DECODER = capstone.Cs(CS_ARCH_ARM, CS_MODE_ARM)
_ARM_DECODER.detail = True
_THUMB_DECODER = capstone.Cs(CS_ARCH_ARM, CS_MODE_THUMB)
_THUMB_DECODER.detail = True
_DATA_REGISTERS = frozenset(('r0', 'r1', 'r2', 'r3', 'r4', 'r5', 'r6', 'r7',
                             'r8', 'r9', 'r10', 'r11', 'r12'))


def _decode_instruction(uc, pc: int, mode: str) -> dict | None:
    """Decode the ACTUAL bytes at ``pc`` with the ACTUAL mode; primitives only."""
    raw = watch_boot.read(uc, pc, 4)
    if len(raw) < 2:
        return None
    decoder = _THUMB_DECODER if mode == 'thumb' else _ARM_DECODER
    try:
        instruction = next(decoder.disasm(raw, pc))
    except StopIteration:
        return None
    operands = []
    for operand in instruction.operands:
        if operand.type == CS_OP_REG:
            operands.append(('reg', instruction.reg_name(operand.reg)))
        elif operand.type == CS_OP_MEM:
            operands.append(('mem', instruction.reg_name(operand.mem.base)))
        else:
            operands.append(('imm', int(operand.imm)))
    return {'mnemonic': instruction.mnemonic, 'op_str': instruction.op_str,
            'size': instruction.size, 'bytes': raw[:instruction.size].hex(),
            'operands': operands}


def _decode_word_ldr(uc, pc: int, mode: str) -> dict:
    """Only a real 32-bit LDR into a data register is a usable consumer witness.

    There is deliberately NO "some register happens to hold the value" fallback:
    an unknown/non-simple/multi-register form is reported unsupported and can
    never be reported as a completed LDR.
    """
    decoded = _decode_instruction(uc, pc, mode)
    if decoded is None:
        return {'supported': False, 'reason': 'undecodable_instruction'}
    record = {**decoded, 'supported': False}
    if decoded['mnemonic'] != 'ldr':
        return {**record, 'reason': 'unsupported_mnemonic'}
    if (len(decoded['operands']) != 2 or decoded['operands'][0][0] != 'reg'
            or decoded['operands'][1][0] != 'mem'):
        return {**record, 'reason': 'unsupported_form'}
    destination = decoded['operands'][0][1]
    if destination == 'pc':
        return {**record, 'reason': 'pc_destination', 'destination_register': destination}
    if destination not in _DATA_REGISTERS:
        return {**record, 'reason': 'unsupported_destination',
                'destination_register': destination}
    return {**decoded, 'supported': True, 'destination_register': destination}


class NativeObserver:
    """Strong-identity, bounded, READ-ONLY witness of the original continuation.

    Bound at commit time to the ACTUAL ``Kernel3DS``, ``ThreadManager``,
    ``ThreadState`` and Unicorn engine of the successful plan. Every code/read
    hook re-validates that binding; a numeric thread id alone is never enough.

    A reply read is only ``completed`` when (a) the hook really sits on a simple
    32-bit ``ldr`` into a data register, (b) the observed pre-state PC equals
    that instruction, (c) the NEXT same-owner code hook is exactly
    ``read_pc + instruction_size`` in the same mode with an increased hook
    counter, and (d) the destination register holds the read value at that fresh
    readback. Same-value wording or a value in an unrelated register never
    confirms anything.
    """

    def __init__(self, kernel, plan, trap_pc: int, uc, created_count: int):
        self.kernel = kernel
        self.manager = kernel.thread_manager
        self.thread = plan.thread
        self.uc = uc
        self.owner_thread_id = plan.thread.thread_id
        self.slot_base = plan.thread.slot_base
        self.slot_size = plan.thread.slot_size
        self.slot_index = plan.thread.slot_index
        self.trap_pc = trap_pc
        self.reply_address = plan.reply.address
        self.reply_size = plan.reply.byte_length
        self.created_count = created_count
        self.returns: list[dict] = []
        self.reads: list[dict] = []
        self.pending_reads: list[dict] = []
        self.violations: list[dict] = []
        self.cap_refusals: list[dict] = []
        self.return_hooks = 0
        self.return_complete = False
        self.had_guest_execution = False

    # -- identity ---------------------------------------------------------
    def _owner_state(self, runner, uc, where: str, pc: int | None) -> str:
        """Validate the strong binding; return 'owner'/'other' or fail closed."""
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
            if self.return_hooks >= 1:
                self.had_guest_execution = True
            raise ObserverError('glance_observer_identity_mismatch',
                                {'reasons': reasons, 'where': where, 'pc': pc})
        if manager is not None and manager.current_id != self.owner_thread_id:
            return 'other'
        return 'owner'

    def _cap(self, reason: str, **detail) -> None:
        """Record at most ONE bounded cap entry per reason; never an unbounded log."""
        if any(entry['reason'] == reason for entry in self.cap_refusals):
            return
        self.cap_refusals.append({'reason': reason, 'cap': detail.pop('cap', None), **detail})

    # -- code hooks -------------------------------------------------------
    def on_code(self, runner, uc, pc: int) -> None:
        if runner.stopped:
            return
        ownership = self._owner_state(runner, uc, 'on_code', pc)
        if ownership != 'owner':
            return  # a genuinely different thread never closes our pending witness
        if self.return_hooks >= 1 or pc != self.trap_pc + 4:
            self.had_guest_execution = True
        mode = 'thumb' if uc.reg_read(UC_ARM_REG_CPSR) & 0x20 else 'arm'
        if self.pending_reads:
            self._close_reads(runner, uc, pc, mode)
        if self.return_complete:
            return
        if self.return_hooks >= MAX_RETURN_HOOKS:
            self._cap('glance_return_hook_cap', cap=MAX_RETURN_HOOKS, pc=pc)
            raise ObserverError('glance_return_hook_cap', {'pc': pc})
        self.return_hooks += 1
        architecture = boot.architecture_snapshot(uc)
        if not self.returns:
            decoded = _decode_instruction(uc, pc, mode)
            observation = {
                'state': 'pending', 'pc': pc, 'mode': mode,
                'hook_counter': runner.count,
                'instruction_size': decoded['size'] if decoded else None,
                'instruction_bytes': (decoded['bytes'] if decoded
                                      else watch_boot.read(uc, pc, 4).hex()),
                'architecture': architecture,
                'expected_pc': self.trap_pc + 4,
                'source': ('actual CPU code hook at the committed return PC; the kernel '
                           'staged R0/PC itself, so this hook alone does NOT prove the '
                           'guest instruction executed')}
            if pc != self.trap_pc + 4:
                observation['state'] = 'unexpected_first_pc'
                observation['incomplete_reason'] = 'first_hook_not_at_committed_return_pc'
                self.return_complete = True
            self.returns.append(observation)
            return
        first = self.returns[0]
        first.update({
            'state': 'continued', 'next_pc': pc, 'next_mode': mode,
            'next_hook_counter': runner.count,
            'next_instruction_bytes': watch_boot.read(uc, pc, 4).hex(),
            'next_architecture': architecture,
            'counter_increased': runner.count > first['hook_counter'],
            'continuation_evidence': ('a SECOND actual same-owner CPU code hook follows the '
                                      'return PC, so the return instruction really executed; '
                                      'the staged SVC CPU state itself is never used as proof')})
        self.return_complete = True

    # -- data-read hooks --------------------------------------------------
    def on_read(self, runner, uc, address: int, size: int) -> None:
        if runner.stopped:
            return
        ownership = self._owner_state(runner, uc, 'on_read', None)
        if ownership != 'owner':
            return  # another owner thread is NEVER merged into this transaction
        self.had_guest_execution = True
        base, span = self.reply_address, self.reply_size
        if not (base <= address and address + size <= base + span):
            return
        if len(self.reads) >= MAX_REPLY_READS:
            self._cap('glance_reply_read_cap', cap=MAX_REPLY_READS,
                      address=hex(address), size=size)
            raise ObserverError('glance_reply_read_cap',
                                {'read_index': len(self.reads) + 1, 'cap': MAX_REPLY_READS})
        pc = uc.reg_read(UC_ARM_REG_PC)
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        mode = 'thumb' if cpsr & 0x20 else 'arm'
        architecture = boot.architecture_snapshot(uc)
        data = watch_boot.read(uc, address, size)  # observation read, never a guest write
        decoded = _decode_word_ldr(uc, pc, mode)
        capture = {
            'address': hex(address), 'size': size, 'bytes': data.hex(),
            'pc': pc, 'mode': mode, 'read_counter': runner.count,
            'pre_architecture': architecture,
            'word_index_in_reply': (address - base) // 4,
            'value': int.from_bytes(data, 'little') if size == 4 else None,
            'instruction': decoded,
            'producer': ('the ORIGINAL guest instruction read the kernel reply; the host '
                         'only observed the engine read hook and did not consume it'),
        }
        issues = []
        if architecture['gpr'].get('pc') != pc:
            issues.append('pc_attribution_mismatch')
        if size != 4:
            issues.append('non_word_access')
        if not decoded.get('supported'):
            issues.append(decoded.get('reason', 'undecodable_instruction'))
        if issues:
            capture['state'] = 'incomplete'
            capture['incomplete_reason'] = issues[0]
            capture['issues'] = issues
            self.reads.append(capture)
            return
        capture['state'] = 'pending'
        self.reads.append(capture)
        self.pending_reads.append(capture)

    def _close_reads(self, runner, uc, pc: int, mode: str) -> None:
        architecture = boot.architecture_snapshot(uc)
        remaining = []
        for capture in self.pending_reads:
            instruction = capture.get('instruction') or {}
            capture['next_pc'] = pc
            capture['next_architecture'] = architecture
            capture['next_hook_counter'] = runner.count
            if not instruction.get('supported'):
                capture['state'] = 'incomplete'
                capture['incomplete_reason'] = 'unsupported_instruction'
                continue
            expected_pc = capture['pc'] + instruction['size']
            if pc != expected_pc:
                capture['state'] = 'incomplete'
                capture['incomplete_reason'] = 'non_sequential_pc'
                capture['expected_next_pc'] = expected_pc
                continue
            if mode != capture['mode']:
                capture['state'] = 'incomplete'
                capture['incomplete_reason'] = 'mode_changed'
                continue
            if runner.count <= capture['read_counter']:
                capture['state'] = 'incomplete'
                capture['incomplete_reason'] = 'hook_counter_did_not_advance'
                continue
            destination = instruction['destination_register']
            value = architecture['gpr'].get(destination)
            capture['destination_register'] = destination
            capture['destination_value'] = value
            capture['ldr_completed'] = value == capture['value']
            capture['state'] = 'completed' if capture['ldr_completed'] else 'mismatch'
        self.pending_reads = remaining

    # -- reporting --------------------------------------------------------
    def finish(self) -> None:
        """Run end: unfinished witnesses are INCOMPLETE; never back-filled."""
        for capture in self.pending_reads:
            capture['state'] = 'incomplete'
            capture['incomplete_reason'] = 'no_next_same_owner_hook_before_run_end'
        self.pending_reads = []
        for observation in self.returns:
            if observation.get('state') == 'pending':
                observation['state'] = 'incomplete'
                observation['incomplete_reason'] = 'no_next_same_owner_hook_before_run_end'

    def as_record(self) -> dict:
        """Primitive-only report; the bound strong references are never serialized."""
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
            'reply_range': {'address': hex(self.reply_address), 'size': self.reply_size},
            'caps': {'return_hooks': MAX_RETURN_HOOKS, 'reply_reads': MAX_REPLY_READS},
            'return_hooks_used': self.return_hooks,
            'return_complete': self.return_complete,
            'return_observation': copy.deepcopy(self.returns),
            'had_guest_execution': self.had_guest_execution,
            'reply_reads': len(self.reads),
            'reply_read_observations': copy.deepcopy(self.reads),
            'pending_reads_at_finish': copy.deepcopy(self.pending_reads),
            'all_reply_reads_completed': bool(self.reads) and all(
                read.get('state') == 'completed' for read in self.reads),
            'uncompleted_reply_reads': [read for read in self.reads
                                        if read.get('state') != 'completed'],
            'identity_violations': copy.deepcopy(self.violations),
            'cap_refusals': copy.deepcopy(self.cap_refusals),
            'read_only': True,
            'limit': ('observation only: no guest register/memory write, the kernel reply '
                      'write is not a native guest store, another owner thread is never '
                      'merged, only a simple 32-bit LDR followed by the exact next same-owner '
                      'hook in the same mode can complete, and the run end never supplies a '
                      'missing next hook'),
        }


def _payload_sha256(data: bytes) -> str:
    import hashlib
    return hashlib.sha256(data).hexdigest()

def _profile(plan, result) -> dict:
    """Bounded source-proof report: ACTUAL bytes/addresses, never a guess."""
    pre, post = result['pre'], result['post']
    words = tuple(plan.reply.wire_words)
    return {
        'policy_source': model.SOURCES,
        'request': {
            'command_buffer': hex(plan.snapshot.command_buffer),
            'header_hex': pre['reply_hex'][:8],
            'normal_words': [pre['reply_hex'][8:16], pre['reply_hex'][16:24]],
            'request_bytes_hex': pre['reply_hex'],
            'guest_mask': pre['guest_mask'],
            'provenance': {'request': [p.hex() for p in plan.request_provenance],
                           'static_table': [p.hex() for p in plan.table_provenance]},
            'span_limit': plan.snapshot.span_limit,
        },
        'static_table': {
            'address': hex(plan.table_address),
            'bytes_hex': pre['table_hex'],
            'descriptor': hex(model.STATIC_DESCRIPTOR),
            'target_address': hex(plan.target_address),
            'target_value_source': ('dynamic pointer read from the real current TLS+0x180 '
                                    'table by prepare; not a server placeholder'),
            'target_before_payload_sha256': pre['payload_sha256'],
            'target_before_hex_head': hex(int.from_bytes(plan.expected_target_before[:4], 'little')),
        },
        'reply': {
            'address': hex(plan.reply.address), 'byte_length': plan.reply.byte_length,
            'words': [hex(w) for w in words], 'wire_hex': plan.reply.payload.hex(),
            'post_write_hex': post['reply_hex'],
            'actual_size': plan.actual_size, 'null_guest_handle': plan.null_guest_handle,
            'handles_to_allocate': plan.handles_to_allocate,
        },
        'static_payload': {
            'size': model.SIZE, 'actual_size': plan.actual_size,
            'expected_sha256': _payload_sha256(plan.static_payload),
            'written_sha256': post['payload_sha256'],
            'all_zero_bytes': plan.static_payload == bytes(model.SIZE),
        },
        'transport_result': result['transport_result'],
        'checks': result['checks'],
        'pre': pre,
        'post': post,
        'counters': {'pre': pre['counters'], 'post': post['counters']},
        'pending_after': _pending_record(plan.slot.pending),
        'events_after': _event_record(plan.slot),
        'exclusive_guard': result.get('exclusive_guard'),
        'write_order': result.get('write_order'),
        'CPU_return_policy': result.get('CPU_return_policy'),
    }


def _pending_record(pending) -> dict | None:
    if not isinstance(pending, dict):
        return None
    return {key: (value.hex() if type(value) is bytes else value)
            for key, value in pending.items()}


def _event_record(slot) -> list:
    events = []
    for event in (slot.notification_event, slot.parameter_event):
        events.append({'name': event.name, 'signaled': event.signaled,
                       'service_owned': event.service_owned,
                       'guest_refs': event.guest_refs, 'destroyed': event.destroyed})
    return events


def _refuse(runner, record: dict) -> None:
    if len(runner.apt_glance_refusals) >= MAX_RECORDS:
        return  # the refusal list itself is capped; the first ones are the evidence
    runner.apt_glance_refusals.append(record)


def _append(runner, rec) -> bool:
    """Append the transaction record to the BOUNDED report.

    A capacity/serialization failure is an explicit ObserverError: the caller
    stops the run (the transaction itself is already committed). It is never a
    silent eviction and never only a refusal-list entry.
    """
    try:
        size = len(json.dumps(rec, sort_keys=True).encode())
    except (TypeError, ValueError) as error:  # not JSON/cycle-free
        raise ObserverError('glance_profile_not_serializable', {'error': str(error)}) from error
    if size > MAX_RECORD_BYTES:
        raise ObserverError('glance_profile_record_too_large',
                            {'bytes': size, 'cap': MAX_RECORD_BYTES})
    if len(runner.apt_glance_calls) >= MAX_RECORDS:
        raise ObserverError('glance_profile_capacity', {'cap': MAX_RECORDS})
    runner.apt_glance_calls.append(rec)
    runner.glance_observers.append({'record': rec, 'observer': runner.glance_observer})
    return True


def postcommit_stop_detail(runner, uc, phase: str, error: Exception, observer,
                           pc: int | None = None) -> dict:
    """Honest terminal report for a REAL commit whose observation then failed.

    The Reply and the five completion counters stay exactly as committed: this
    function never rolls anything back and never re-labels the transaction as a
    failure. Only the guest continuation is refused.
    """
    record = runner.srv_ipc_request if isinstance(runner.srv_ipc_request, dict) else {}
    plan = getattr(runner, 'glance_plan', None)
    reply_memory = None
    if plan is not None:
        try:
            reply_memory = bytes(uc.mem_read(plan.reply.address, plan.reply.byte_length)).hex()
        except Exception:  # noqa: BLE001 - a failed readback is reported as unknown
            reply_memory = None
    if pc is None:
        try:
            pc = uc.reg_read(UC_ARM_REG_PC)
        except Exception:  # noqa: BLE001
            pc = None
    mode = None
    try:
        mode = 'thumb' if uc.reg_read(UC_ARM_REG_CPSR) & 0x20 else 'arm'
    except Exception:  # noqa: BLE001 - an unreadable CPSR is reported as unknown
        mode = None
    return {
        'reason': 'apt_glance_postcommit_observation_failed',
        'phase': phase,
        'error_reason': getattr(error, 'reason', type(error).__name__),
        'error': str(error),
        'error_detail': getattr(error, 'detail', None),
        'pc': pc,
        'mode': mode,
        'bytes': watch_boot.read(uc, pc, 4).hex() if pc is not None else None,
        'svc_pc': getattr(runner, 'glance_trap_pc', None),
        'committed': True,
        'transaction_committed': True,
        'reply_sent': True,
        'guest_resumed': bool(getattr(observer, 'had_guest_execution', False)),
        'terminal': True,
        'unrecoverable': False,
        'reply': ({'address': hex(plan.reply.address),
                   'wire_words': [hex(word) for word in plan.reply.wire_words],
                   'byte_length': plan.reply.byte_length} if plan is not None else None),
        'reply_memory_hex': reply_memory,
        'counters_after': record.get('counters_after'),
        'pending_after': record.get('pending_after'),
        'events_after': record.get('events_after'),
        'native_consumption': observer.as_record() if observer is not None else None,
        'transactions': runner.apt_glance_calls,
        'refusals': runner.apt_glance_refusals,
        'detail': ('the Glance Reply and its five completion counters ARE committed and were '
                   'NOT rolled back; the post-commit observation failed, so the guest is not '
                   'allowed to continue'),
    }


def answer_glance(runner, uc, pc, raw, mode, size, rec, answer, session):
    """Commit ONE GlanceParameter transaction inside the real SVC 0x32 hook.

    The commit runs INSIDE the code hook (the same safety convention as
    ``apt_lock_boot.answer_get_lock`` and ``apt_mutex_boot.return_verified``:
    the CPU is stopped at the SVC, only explicit R0/PC writes are performed and
    the guest continues at ``pc + 4``). No second dispatch/counter charge
    happens here.
    """
    kernel = runner.kernel
    plan = answer.apt_glance
    assert kernel is not None and plan is not None and kernel.thread_state is not None
    ts = kernel.thread_state
    handle_at_svc = rec.get('session_handle_r0')
    runner.glance_plan = plan
    runner.glance_trap_pc = pc
    result = boot.commit(runner, uc, plan, pc)
    committed = result.get('committed')
    rec['reply_sent'] = result.get('reply_sent')
    if not result.get('ok'):
        transaction = {
            'ok': False, 'reason': result.get('reason'), 'committed': committed,
            'reply_sent': result.get('reply_sent'),
            'reply_visibility_unknown': result.get('reply_visibility_unknown', False),
            'guest_resumed': False, 'terminal': True,
            'restoration_confirmed': result.get('restoration_confirmed'),
            'exclusive_guard': result.get('exclusive_guard'),
            'transport_result': None, 'actual_size': None, 'null_handle': None,
            'handles_allocated': None, 'checks': None, 'error': result.get('error'),
            'restore_errors': result.get('restore_errors'),
            'profile': None, 'observation_error': None, 'native_consumption': None,
            'source': list(model.SOURCES),
        }
        rec['apt_glance'] = transaction
        runner.srv_ipc_request = rec
        runner.stop(result['reason'], {
            'pc': pc, 'file_off': runner.file_off(pc), 'bytes': raw.hex(), 'mnemonic': 'svc',
            'op_str': rec.get('op_str'), 'mode': mode, 'svc_immediate': 0x32,
            'session_handle_r0': handle_at_svc, 'ipc_command_id': COMMAND_GLANCE,
            'reason': result['reason'],
            'committed': committed,  # respects False and None; never coerced
            'reply_sent': result.get('reply_sent'),
            'reply_visibility_unknown': result.get('reply_visibility_unknown', False),
            'terminal': True, 'restoration_confirmed': result.get('restoration_confirmed'),
            'exclusive_guard': result.get('exclusive_guard'),
            'error': result.get('error'), 'restore_errors': result.get('restore_errors'),
            'detail': ('GlanceParameter transaction did not commit; the guest does not continue '
                       'and no Result/success is implied'),
            'transactions': runner.apt_glance_calls,
            'refusals': runner.apt_glance_refusals,
        })
        return

    # The transaction REALLY committed: the reply and the five counters below are
    # actual, and no code path here may report a rollback.
    transaction = {
        'ok': True, 'reason': None, 'committed': True,
        'reply_sent': result.get('reply_sent'),
        'reply_visibility_unknown': False, 'guest_resumed': False, 'terminal': True,
        'restoration_confirmed': None, 'exclusive_guard': result.get('exclusive_guard'),
        'transport_result': result.get('transport_result'),
        'actual_size': result.get('actual_size'), 'null_handle': result.get('null_handle'),
        'handles_allocated': result.get('handles_allocated'),
        'checks': result.get('checks'), 'error': None, 'restore_errors': None,
        'profile': None, 'observation_error': None, 'native_consumption': None,
        'source': list(model.SOURCES),
    }
    rec['apt_glance'] = transaction
    rec.update({
        'implemented': True, 'transport_result': result['transport_result'],
        'reply': {'address': hex(plan.reply.address), 'byte_length': plan.reply.byte_length,
                  'wire_words': [hex(word) for word in plan.reply.wire_words],
                  'written_to_guest_memory': True,
                  'service_result_is_a_guest_read': True},
        'null_handle': {'guest_handle': 0, 'allocated': 0, 'closed': 0,
                        'typed_handle_created': False},
        'pending_after': _pending_record(plan.slot.pending),
        'events_after': _event_record(plan.slot),
        'registers_after': handle_boot.registers(uc),
        'tls_provenance': {'after': runner._tls_provenance(ts)},
        'counters_after': dict(zip(boot.COUNTERS, result['post']['counters'], strict=True)),
    })
    runner.srv_ipc_request = rec
    observer = None
    try:
        observer = NativeObserver(kernel, plan, pc, uc, runner.count)
        transaction['profile'] = _profile(plan, result)
    except Exception as error:  # noqa: BLE001 - real commit; observation failure stops the guest
        transaction['observation_error'] = str(error)
        runner.srv_ipc_requests.append(rec)
        runner.stop('apt_glance_postcommit_observation_failed',
                    postcommit_stop_detail(runner, uc, 'profile', error, observer, pc=pc))
        return
    runner.glance_observer = observer
    try:
        transaction['profile_recorded'] = _append(runner, rec)
    except Exception as error:  # noqa: BLE001 - committed stays True; run stops instead of continuing
        transaction['observation_error'] = str(error)
        runner.glance_observer = None
        runner.srv_ipc_requests.append(rec)
        runner.stop('apt_glance_postcommit_observation_failed',
                    postcommit_stop_detail(runner, uc, 'append', error, observer, pc=pc))
        return
    runner.srv_ipc_requests.append(rec)
    runner.events.append({'pc': pc, 'kind': 'svc_handled', 'svc': 0x32,
                          'service_name': 'APT:A', 'ipc_command_id': COMMAND_GLANCE,
                          'mode': mode, 'ipc_reply_sent': True})


def record(runner):
    """Bounded run report for the opt-in policy; None when the policy is off."""
    kernel = runner.kernel
    if kernel is None or kernel.apt_parameters == 'none':
        return None
    for entry in list(runner.glance_observers):
        observer = entry.get('observer')
        transaction = entry['record'].get('apt_glance')
        if observer is not None and isinstance(transaction, dict):
            observer.finish()
            transaction['native_consumption'] = observer.as_record()
            size = len(json.dumps(transaction, sort_keys=True).encode())
            if size > MAX_RECORD_BYTES:
                runner.apt_glance_calls.remove(entry['record'])
                _refuse(runner, {'reason': 'glance_profile_record_too_large_after_observation',
                                 'bytes': size, 'cap': MAX_RECORD_BYTES,
                                 'committed': True})
    return {
        'policy': kernel.apt_parameters,
        'transactions': runner.apt_glance_calls,
        'refusals': runner.apt_glance_refusals,
        'observer_errors': runner.glance_observer_errors,
        'record_cap': MAX_RECORDS,
        'record_byte_cap': MAX_RECORD_BYTES,
        'return_hook_cap': MAX_RETURN_HOOKS,
        'reply_read_cap': MAX_REPLY_READS,
        'limits': ('explicit opt-in GlanceParameter Wakeup subset only; every other APT '
                   'command/pending/object/DSP/unknown-buffer case fails closed with no '
                   'Result; the bounded report refuses instead of evicting; a future real '
                   'capture must still read the real TLS+0x180 pointer'),
    }
