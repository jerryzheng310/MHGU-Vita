"""Thin cmd2 transaction and original CPU reply-consumption observation."""
from __future__ import annotations

import hashlib
import json
import struct

from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R0
from unicorn.unicorn import UcError

import handle_boot
import notification_3ds
import watch_boot

SAMPLE_LIMIT = 16
SUFFIX = bytes.fromhex('021110e20200004a0c0094e5000085e5040094e57080bde8')


class ReplyWriteFailure(Exception):
    """Backend failure with a verified or explicitly unconfirmed undo outcome."""

    def __init__(self, reason: str, diagnostic: dict):
        super().__init__(reason)
        self.reason = reason
        self.diagnostic = diagnostic


def failed_reply_snapshot(uc, ts, address):
    """Expose terminal bytes only where already known; never disclose unknown data."""
    known_mask = [int(ts.is_initialized(address + i, 1)) for i in range(16)]
    values: list[int | None] = []
    read_errors = []
    for offset, known in enumerate(known_mask):
        value = None
        if known:
            try:
                value = bytes(uc.mem_read(address + offset, 1))[0]
            except UcError as error:
                read_errors.append({'offset': offset, 'error': str(error)})
        values.append(value)
    return {'address': hex(address), 'known_mask': known_mask, 'known_byte_values': values,
            'read_errors': read_errors, 'valid_reply': False,
            'interpretation': 'terminal bytes at previously known positions, NOT a committed reply; unknown bytes omitted'}


def conserved_state(runner, uc):
    kernel = runner.kernel
    snapshot: dict = handle_boot.shared_snapshot(runner, uc)
    if kernel is None:
        return snapshot
    for field, state in (('resource_backing', kernel.resource_limit_state),
                         ('physical_pool', kernel.application_physical_pool),
                         ('mutex_registry', kernel.mutex_registry)):
        snapshot[field + '_sha256'] = (hashlib.sha256(json.dumps(state.as_record(), sort_keys=True).encode()).hexdigest()
                                         if state is not None else None)
    snapshot['thread_refs'] = kernel.thread_ref_graph()
    return snapshot


def preflight(runner, uc, address):
    kernel = runner.kernel
    ts = kernel.thread_state if kernel is not None else None
    if ts is None or address != ts.slot_base + 0x80 or address + 16 > ts.slot_end():
        return {'ok': False, 'reason': 'notification_reply_outside_allocated_tls'}
    if not any(start <= address and address + 16 <= end + 1 and perm & 2
               for start, end, perm in uc.mem_regions()):
        return {'ok': False, 'reason': 'notification_reply_not_writable'}
    return {'ok': True}


def answer_notification(runner, uc, pc, raw, mode, size, rec, answer, session):
    kernel = runner.kernel
    assert kernel is not None and kernel.thread_state is not None and answer.notification is not None
    ts = kernel.thread_state
    address = answer.notification.address
    rec['registers_before'] = handle_boot.registers(uc)
    checked = preflight(runner, uc, address)
    if not checked['ok']:
        fail(runner, pc, raw, rec, checked['reason'])
        return
    before_bytes = bytes(uc.mem_read(address, 16))
    before_provenance = runner._tls_provenance(ts)
    before_shared = conserved_state(runner, uc)

    def write_reply(reply):
        try:
            uc.mem_write(reply.address, reply.payload)
            if bytes(uc.mem_read(reply.address, 16)) == reply.payload:
                return
            write_error = 'notification_reply_readback_mismatch'
        except UcError as error:
            write_error = str(error)
        restore_error = None
        try:
            uc.mem_write(address, before_bytes)
        except UcError as error:
            restore_error = str(error)
        matches_before = None
        restore_readback_error = None
        try:
            # Opaque comparison only: unknown backup bytes are never IPC input/output.
            matches_before = bytes(uc.mem_read(address, 16)) == before_bytes
        except UcError as error:
            restore_readback_error = str(error)
        restored = restore_error is None and matches_before is True
        reason = ('notification_reply_write_failed_rolled_back' if restored
                  else 'notification_reply_rollback_failed')
        raise ReplyWriteFailure(reason, {
            'write_error': write_error, 'rollback_attempted': True,
            'restore_error': restore_error, 'restore_readback_error': restore_readback_error,
            'buffer_matches_opaque_before': matches_before, 'restoration_confirmed': restored,
            'rollback_status': 'restored_confirmed' if restored else 'restored_unconfirmed',
            'terminal_mismatch': not restored, 'buffer_write_may_have_modified_bytes': True})

    try:
        result = kernel.complete_enable_notification(answer, write_reply, pc, runner.count)
    except ReplyWriteFailure as error:
        # Kernel unwinds the new guest reference for either restoration outcome.
        rec['reply_write_failure'] = {**error.diagnostic,
            'actual_buffer': failed_reply_snapshot(uc, ts, address),
            'tls_provenance': {'before': before_provenance, 'after': runner._tls_provenance(ts)},
            'registers_after': handle_boot.registers(uc),
            'process_after_cleanup': answer.notification.record.as_record(),
            'guest_handle_translation_committed': False}
        fail(runner, pc, raw, rec, error.reason)
        return
    if not result['ok']:
        fail(runner, pc, raw, rec, result['reason'])
        return
    plan = result['reply']
    marked = ts.record_kernel_write(address, 16, 'srv: EnableNotification 16B shared-handle reply (not PID write)', pc)
    uc.reg_write(UC_ARM_REG_R0, 0)  # transport Result ONLY
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    after_shared = conserved_state(runner, uc)
    preserved = {key: before_shared[key] == after_shared[key] for key in before_shared
                 if key not in ('tls_bytes_sha256', 'thread_state')}
    thread_before, thread_after = before_shared.get('thread_state'), after_shared.get('thread_state')
    if isinstance(thread_before, dict) and isinstance(thread_after, dict):
        for key in ('fp_context', 'initialized_bytes', 'initialized_range_bytes'):
            preserved[key] = thread_before.get(key) == thread_after.get(key)
    rec.update({'reply_sent': True, 'implemented': True, 'transport_result': 0,
                'reply': {**plan.as_record(), 'written_to_guest_memory': True,
                          'kernel_written_bytes_marked': marked,
                          'shared_descriptor_address': hex(address + 8),
                          'shared_descriptor_role': 'copy handle descriptor0, NOT CallingPid placeholder write'},
                'decision': answer.decision.record, 'registers_after': handle_boot.registers(uc),
                'bound_pid_after': hex(session.server_session.bound_pid),
                'tls_provenance': {'before': before_provenance, 'after': runner._tls_provenance(ts)},
                'notification': {'process_before': result['process_before'], 'process_after': result['process_after'],
                    'new_guest_handle': result['handle'], 'shared_state_before': before_shared,
                    'shared_state_after': after_shared, 'preserved_state_checks': preserved,
                    'note': 'TLS changes only by16B IPC reply; no App Commit/physical/thread/clock/mutex mutation'},
                'native_read_watches': [], 'store_watches': [], 'store_readbacks': []})
    if len(runner.notification_calls) < SAMPLE_LIMIT:
        prepare_watches(runner, uc, pc, rec)
        runner.notification_calls.append(rec)
    runner.srv_ipc_request = rec
    runner.srv_ipc_requests.append(rec)
    runner.events.append({'pc': pc, 'file_off': runner.file_off(pc), 'kind': 'svc_handled',
                          'svc': 0x32, 'ipc_command_id': 2, 'mode': mode, 'ipc_reply_sent': True})


def fail(runner, pc, raw, rec, reason):
    rec.update({'reply_sent': False, 'reason': reason})
    runner.srv_ipc_request = rec
    runner.srv_ipc_stop_detail = {'pc': pc, 'bytes': raw.hex(), 'mode': rec['mode'],
        'svc_immediate': 0x32, 'reason': reason, 'ipc_request': rec, 'reply_sent': False}
    runner.stop('srv_ipc_failclosed', runner.srv_ipc_stop_detail)


def prepare_watches(runner, uc, pc, rec):
    verified = watch_boot.read(uc, pc + 4, len(SUFFIX)) == SUFFIX
    address = int(rec['reply']['address'], 16)
    for offset, raw in ((12, '0c0094e5'), (20, '040094e5')):
        watch = {'base': address, 'size': 16, 'captures': []}
        runner.watch_scope.bind(watch, runner.count,
            (pc + offset, bytes.fromhex(raw)) if verified else None,
            (pc + 4, pc + 28) if verified else None, kind='read',
            key=('EnableNotification read', pc + offset, runner.count))
        runner.reply_read_watches.append(watch)
        rec['native_read_watches'].append(watch)
    handle = rec['notification']['new_guest_handle']
    stores = [({'address': rec['registers_before']['r5'], 'buffer': 'notification_outptr'},
               (pc + 16, bytes.fromhex('000085e5')) if verified else None),
              ({'address': None, 'buffer': 'notification_caller_global', 'address_policy': 'observed_CPU_only'},
               watch_boot.traced_store(runner, uc, (bytes.fromhex('001085a5'),)))]
    for watch, witness in stores:
        watch.update({'field': 'shared_semaphore_handle', 'offset': 0, 'expected_value': handle, 'captures': []})
        runner.watch_scope.bind(watch, runner.count, witness, key=('EnableNotification store', watch['buffer'], runner.count))
        rec['store_watches'].append(watch)


def after_instruction(runner, uc, pc):
    for call in runner.notification_calls:
        done = {r['watch_index'] for r in call['store_readbacks']}
        for index, watch in enumerate(call['store_watches']):
            if index in done or not any(c.get('matches_expected') for c in watch['captures']):
                continue
            data = watch_boot.read(uc, watch['address'], 4)
            value = struct.unpack('<I', data)[0] if len(data) == 4 else None
            call['store_readbacks'].append({'watch_index': index, 'address': watch['address'], 'pc': pc,
                'value': value, 'matches_handle': value == call['notification']['new_guest_handle']})


def answer_close(runner, uc, pc, size, result):
    before = handle_boot.shared_snapshot(runner, uc)
    uc.reg_write(UC_ARM_REG_R0, 0)
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    if len(runner.notification_close_calls) < SAMPLE_LIMIT:
        runner.notification_close_calls.append({'handle': result['handle'], 'pc': pc,
            'backing_before': result['backing_before'], 'backing_after': result['backing_after'],
            'shared_state_unchanged': before == handle_boot.shared_snapshot(runner, uc)})


def command_buffer_snapshot(runner, uc, ts):
    """Run-end reply scratch uses union-known mask, NOT request guest-only mask."""
    base = ts.slot_base + 0x80
    mask = [int(ts.is_initialized(base + i, 1)) for i in range(16)]
    first_unknown = next((i for i, known in enumerate(mask) if not known), None)
    count = 16 if first_unknown is None else first_unknown
    data = watch_boot.read(uc, base, count)
    return {'address': hex(base), 'requested_bytes': 16, 'captured_bytes': len(data),
            'captured_hex': data.hex(), 'initialized_mask': mask, 'known_mask': mask,
            'first_unknown_offset': first_unknown,
            'source': 'union guest/kernel-known bytes; cmd2+8 shared descriptor, not PID placeholder'}


def record(runner):
    kernel = runner.kernel
    if kernel is None or kernel.srv_protocol != 'app-notifications':
        return None
    service = kernel.srv_service()
    for call in runner.notification_calls:
        call['native_stores'] = runner._summarize_store_watches(call['store_watches'])
        call['all_stores_observed'] = all(w['store_observed'] for w in call['native_stores'])
        call['all_store_readbacks_match'] = (len(call['store_readbacks']) == 2
                                            and all(r['matches_handle'] for r in call['store_readbacks']))
        call['all_native_reads_consumed'] = all(any(c.get('writer_verified') and c.get('destination_holds_the_read_value')
            for c in w['captures']) for w in call['native_read_watches'])
    return {'policy': notification_3ds.LAUNCH_POLICY,
            'pm_launch': service.notification_registry.as_record() if service and service.notification_registry else None,
            'calls': runner.notification_calls, 'close_calls': runner.notification_close_calls,
            'sample_limit': SAMPLE_LIMIT,
            'scratch_reuse': 'cmd1 first_completed_request retains historical unknown placeholder; cmd2 overwrote+8 as descriptor0, never PID'}
