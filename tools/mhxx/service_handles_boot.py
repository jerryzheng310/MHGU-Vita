"""Register-only transport return plus verified16B MOVE and original CPU consumer."""
from __future__ import annotations

import hashlib

from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R0
from unicorn.unicorn import UcError

import handle_boot
import notification_boot
import watch_boot

SAMPLE_LIMIT = 16
SUFFIX = bytes.fromhex('021110e20200004a0c0094e5000085e5040094e5')


def blocked_state(kernel, uc):
    manager = kernel.thread_manager
    if manager is None:
        return {}
    return {tid: {'context_sha256': hashlib.sha256(bytes(wait.context)).hexdigest(),
                  'tls_sha256': hashlib.sha256(watch_boot.read(uc, wait.thread.slot_base, wait.thread.slot_size)).hexdigest(),
                  'thread_state': manager.thread_record(wait.thread), 'result_ready': False}
            for tid, wait in manager.waits.items()}


def write_verified(uc, ts, address, payload):
    """Opaque undo storage never supplies semantic reply values; verify recovery."""
    before = bytes(uc.mem_read(address, 16))
    try:
        uc.mem_write(address, payload)
        if bytes(uc.mem_read(address, 16)) == payload:
            return
        write_error = 'service_reply_readback_mismatch'
    except UcError as error:
        write_error = str(error)
    restore_error = None
    try:
        uc.mem_write(address, before)
    except UcError as error:
        restore_error = str(error)
    matches = None
    read_error = None
    try:
        matches = bytes(uc.mem_read(address, 16)) == before
    except UcError as error:
        read_error = str(error)
    restored = restore_error is None and matches is True
    raise notification_boot.ReplyWriteFailure('service_reply_write_failed_rolled_back' if restored else 'service_reply_rollback_failed',
        {'write_error': write_error, 'rollback_attempted': True, 'restore_error': restore_error,
         'restore_readback_error': read_error, 'buffer_matches_opaque_before': matches,
         'restoration_confirmed': restored, 'terminal_mismatch': not restored,
         'rollback_status': 'restored_confirmed' if restored else 'restored_unconfirmed',
         'actual_buffer': notification_boot.failed_reply_snapshot(uc, ts, address)})


def answer_get_service(runner, uc, pc, raw, mode, size, rec, answer, session):
    kernel = runner.kernel
    assert kernel is not None and kernel.thread_state is not None and answer.service_handle is not None
    ts, plan = kernel.thread_state, answer.service_handle
    address = plan.address
    rec['registers_before'] = handle_boot.registers(uc)
    if (kernel.tls_owner(address, 16) is not ts or address != ts.slot_base + 0x80
            or not any(lo <= address and address + 16 <= hi + 1 and perm & 3 == 3 for lo, hi, perm in uc.mem_regions())):
        notification_boot.fail(runner, pc, raw, rec, 'service_reply_not_writable_allocated_tls')
        return
    before_shared = notification_boot.conserved_state(runner, uc)
    before_blocked = blocked_state(kernel, uc)
    before_provenance = runner._tls_provenance(ts)
    try:
        result = kernel.complete_get_service_handle(answer,
            lambda reply: write_verified(uc, ts, reply.address, reply.payload), pc, runner.count)
    except notification_boot.ReplyWriteFailure as error:
        rec['reply_write_failure'] = {**error.diagnostic,
            'tls_provenance': {'before': before_provenance, 'after': runner._tls_provenance(ts)},
            'registers_after': handle_boot.registers(uc), 'service_after_cleanup': plan.entry.as_record()}
        notification_boot.fail(runner, pc, raw, rec, error.reason)
        return
    except UcError as error:
        notification_boot.fail(runner, pc, raw, rec, 'service_reply_backup_unreadable')
        rec['backend_error'] = str(error)
        return
    if not result['ok']:
        notification_boot.fail(runner, pc, raw, rec, result['reason'])
        return
    reply = result['reply']
    marked = ts.record_kernel_write(address, 16, 'srv: GetServiceHandle16B MOVE reply, descriptor0x10 (not PID/shared semaphore)', pc)
    uc.reg_write(UC_ARM_REG_R0, 0)  # transport Result, never handle/serviceResult in registers
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    after_shared = notification_boot.conserved_state(runner, uc)
    after_blocked = blocked_state(kernel, uc)
    rec.update({'reply_sent': True, 'implemented': True, 'transport_result': 0,
        'reply': {**reply.as_record(), 'written_to_guest_memory': True, 'kernel_written_bytes_marked': marked,
                  'descriptor_role': 'MOVE source consumed, not PID or shared existing object'},
        'bound_pid_after': hex(session.server_session.bound_pid),
        'registers_after': handle_boot.registers(uc), 'new_handle': result['handle'],
        'authorization': answer.service_authorization, 'request_name': plan.request,
        'move': result['transfer'], 'entry_before': result['entry_before'], 'entry_after': result['entry_after'],
        'tls_provenance': {'before': before_provenance, 'after': runner._tls_provenance(ts)},
        'shared_state_before': before_shared, 'shared_state_after': after_shared,
        'conserved_state_checks': {key: before_shared[key] == after_shared[key]
            for key in ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls', 'resource_backing_sha256',
                        'physical_pool_sha256', 'mutex_registry_sha256', 'thread_refs')},
        'blocked_threads_before': before_blocked, 'blocked_threads_after': after_blocked,
        'blocked_threads_unchanged': before_blocked == after_blocked,
        'native_read_watches': [], 'store_watches': [], 'store_readbacks': [],
        'owner_thread_id': ts.thread_id,
        'note': 'frozen reply before a later native request reuses TLS; HLE never fills caller outptr'})
    if len(runner.service_handle_calls) < SAMPLE_LIMIT:
        prepare_watches(runner, uc, pc, rec)
        runner.service_handle_calls.append(rec)
    runner.srv_ipc_request = rec
    runner.srv_ipc_requests.append(rec)
    runner.events.append({'pc': pc, 'kind': 'svc_handled', 'svc': 0x32, 'ipc_command_id': 5,
                          'service_name': 'srv:',
                          'obtained_service': plan.entry.descriptor['service_name'],
                          'mode': mode})


def prepare_watches(runner, uc, pc, rec):
    verified = watch_boot.read(uc, pc + 4, len(SUFFIX)) == SUFFIX
    address = int(rec['reply']['address'], 16)
    for offset, raw in ((12, '0c0094e5'), (20, '040094e5')):
        watch = {'base': address, 'size': 16, 'captures': []}
        runner.watch_scope.bind(watch, runner.count, (pc + offset, bytes.fromhex(raw)) if verified else None,
            (pc + 4, pc + 24), kind='read', key=('GetServiceHandle read', pc + offset, runner.count))
        runner.reply_read_watches.append(watch)
        rec['native_read_watches'].append(watch)
    watch = {'address': rec['registers_before']['r5'], 'buffer': 'service_handle_outptr', 'field': 'client_session_handle',
             'offset': 0, 'expected_value': rec['new_handle'], 'captures': []}
    runner.watch_scope.bind(watch, runner.count, (pc + 16, bytes.fromhex('000085e5')) if verified else None,
                           (pc + 4, pc + 24), key=('GetServiceHandle outptr', runner.count))
    rec['store_watches'].append(watch)


def after_instruction(runner, uc, pc):
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None:
        return
    for call in runner.service_handle_calls:
        if call['owner_thread_id'] != kernel.thread_state.thread_id or call['store_readbacks']:
            continue
        watch = call['store_watches'][0]
        if any(c.get('matches_expected') for c in watch['captures']):
            data = watch_boot.read(uc, watch['address'], 4)
            value = int.from_bytes(data, 'little') if len(data) == 4 else None
            call['store_readbacks'].append({'address': watch['address'], 'pc': pc, 'value': value,
                                            'matches_handle': value == call['new_handle']})


def answer_close(runner, uc, pc, size, result):
    uc.reg_write(UC_ARM_REG_R0, 0)
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    if len(runner.service_close_calls) < SAMPLE_LIMIT:
        runner.service_close_calls.append({'pc': pc, 'handle': result['handle'],
            'service_before': result['service_before'], 'service_after': result['service_after']})


def record(runner):
    kernel = runner.kernel
    if kernel is None or kernel.service_handles == 'none':
        return None
    for call in runner.service_handle_calls:
        call['native_stores'] = runner._summarize_store_watches(call['store_watches'])
        call['all_native_stores_observed'] = bool(call['native_stores']) and all(w['store_observed'] for w in call['native_stores'])
        call['all_readbacks_match'] = len(call['store_readbacks']) == 1 and call['store_readbacks'][0]['matches_handle']
        call['all_native_reads_consumed'] = all(any(c.get('writer_verified') and c.get('destination_holds_the_read_value')
            for c in w['captures']) for w in call['native_read_watches'])
    return {'policy': kernel.service_handles, 'registered_services': [e.as_record() for e in kernel.service_registry.values()],
            'get_service_calls': runner.service_handle_calls, 'close_calls': runner.service_close_calls,
            'sample_limit': SAMPLE_LIMIT, 'note': 'SM registry independent of public ConnectToPort names; see actual backend command subset (default APT commands empty)'}


def command_buffer_snapshot(runner, uc, ts):
    snapshot = notification_boot.command_buffer_snapshot(runner, uc, ts)
    snapshot['source'] = 'current IPC scratch union-known bytes, NOT frozen cmd5 reply or CallingPid placeholder; inspect current header'
    return snapshot
