"""24B verified COPY reply; bounded original mixed ARM/Thumb consumption evidence."""
from __future__ import annotations

from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R0
from unicorn.unicorn import UcError

import apt_lock_3ds
import handle_boot
import notification_boot
import service_handles_boot
import watch_boot

SAMPLE_LIMIT = 16
CONSUMER = bytes.fromhex('00280cdb01980521806830600198c068386001a8e3f149fd206001984068febd')


def write_verified24(uc, ts, address, payload):
    if len(payload) != 24:
        raise ValueError('GetLockHandle reply must be exactly24B')
    before = bytes(uc.mem_read(address, 24))  # opaque undo only, never semantic IPC inputs
    try:
        uc.mem_write(address, payload)
        if bytes(uc.mem_read(address, 24)) == payload:
            return
        write_error = 'apt_lock_reply_readback_mismatch'
    except UcError as error:
        write_error = str(error)
    restore_error = read_error = None
    matches = None
    try:
        uc.mem_write(address, before)
    except UcError as error:
        restore_error = str(error)
    try:
        matches = bytes(uc.mem_read(address, 24)) == before
    except UcError as error:
        read_error = str(error)
    restored = restore_error is None and matches is True
    mask = [int(ts.is_initialized(address + i, 1)) for i in range(24)]
    values = []
    errors = []
    for i, known in enumerate(mask):
        value = None
        if known:
            try:
                value = bytes(uc.mem_read(address + i, 1))[0]
            except UcError as error:
                errors.append({'offset': i, 'error': str(error)})
        values.append(value)
    raise notification_boot.ReplyWriteFailure('apt_lock_reply_write_failed_rolled_back' if restored else 'apt_lock_reply_rollback_failed',
        {'write_error': write_error, 'rollback_attempted': True, 'restore_error': restore_error,
         'restore_readback_error': read_error, 'buffer_matches_opaque_before': matches,
         'restoration_confirmed': restored, 'terminal_mismatch': not restored,
         'actual_buffer': {'address': hex(address), 'size': 24, 'known_mask': mask, 'known_byte_values': values,
                           'read_errors': errors, 'valid_reply': False, 'unknown_bytes_omitted': True}})


def answer_get_lock(runner, uc, pc, raw, mode, size, rec, answer, session):
    kernel = runner.kernel
    assert kernel is not None and kernel.thread_state is not None and answer.apt_lock is not None
    ts, plan = kernel.thread_state, answer.apt_lock
    address = plan.address
    rec['registers_before'] = handle_boot.registers(uc)
    if (kernel.tls_owner(address, 24) is not ts or address != ts.slot_base + 0x80 or address + 24 > ts.slot_end()
            or not any(lo <= address and address + 24 <= hi + 1 and perm & 3 == 3 for lo, hi, perm in uc.mem_regions())):
        notification_boot.fail(runner, pc, raw, rec, 'apt_lock_reply_not_writable_allocated_tls24')
        return
    before = notification_boot.conserved_state(runner, uc)
    blocked = service_handles_boot.blocked_state(kernel, uc)
    provenance = runner._tls_provenance(ts)
    try:
        result = apt_lock_3ds.complete(kernel, answer, lambda reply: write_verified24(uc, ts, address, reply.payload), pc, runner.count)
    except notification_boot.ReplyWriteFailure as error:
        rec['reply_write_failure'] = {**error.diagnostic, 'registers_after': handle_boot.registers(uc),
            'tls_provenance': {'before': provenance, 'after': runner._tls_provenance(ts)},
            'backing_after_cleanup': plan.backing.as_record()}
        notification_boot.fail(runner, pc, raw, rec, error.reason)
        return
    except UcError as error:
        rec['backend_error'] = str(error)
        notification_boot.fail(runner, pc, raw, rec, 'apt_lock_reply_backup_unreadable')
        return
    if not result['ok']:
        notification_boot.fail(runner, pc, raw, rec, result['reason'])
        return
    reply = result['reply']
    marked = ts.record_kernel_write(address, 24, 'APT:A GetLockHandle24B COPY ref, not MOVE/PID; reference-compatible state0', pc)
    uc.reg_write(UC_ARM_REG_R0, 0)
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    after = notification_boot.conserved_state(runner, uc)
    after_blocked = service_handles_boot.blocked_state(kernel, uc)
    rec.update({'reply_sent': True, 'implemented': True, 'transport_result': 0, 'new_handle': result['handle'],
        'owner_thread_id': ts.thread_id, 'registers_after': handle_boot.registers(uc),
        'bound_pid_after': hex(session.server_session.bound_pid),
        'reply': {**reply.as_record(), 'written_to_guest_memory': True, 'kernel_written_bytes_marked': marked},
        'copy': result['copy'], 'attributes': result['attributes'], 'reference_state': result['state'],
        'backing_before': result['backing_before'], 'backing_after': result['backing_after'],
        'tls_provenance': {'before': provenance, 'after': runner._tls_provenance(ts)},
        'shared_state_before': before, 'shared_state_after': after,
        'conserved_state_checks': {key: before[key] == after[key] for key in
            ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls', 'resource_backing_sha256',
             'physical_pool_sha256', 'mutex_registry_sha256', 'thread_refs')},
        'blocked_threads_before': blocked, 'blocked_threads_after': after_blocked,
        'blocked_threads_unchanged': blocked == after_blocked,
        'native_read_watches': [], 'store_watches': [], 'store_readbacks': [],
        'note': 'frozen24B COPY reply; no Acquire and no HLE writes to caller output pointers'})
    if len(runner.apt_lock_calls) < SAMPLE_LIMIT:
        prepare_watches(runner, uc, pc, rec)
        runner.apt_lock_calls.append(rec)
    runner.srv_ipc_request = rec
    runner.srv_ipc_requests.append(rec)
    runner.events.append({'pc': pc, 'kind': 'svc_handled', 'svc': 0x32, 'service_name': 'APT:A', 'ipc_command_id': 1, 'mode': mode})


def prepare_watches(runner, uc, pc, rec):
    # Executed call + actual callee hook, NOT a guessed caller from stale raw LR.
    call = next((i for i in reversed(runner.ring) if i['pc'] == 0x100492 and i['mode'] == 'thumb'
                 and i['bytes'] == 'e3f152ed' and i.get('thread_id', rec['owner_thread_id']) == rec['owner_thread_id']), None)
    verified = (pc == 0x2E3F38 and call is not None
                and watch_boot.read(uc, 0x100496, len(CONSUMER)) == CONSUMER
                and watch_boot.read(uc, 0x2E3F3C, 10) == bytes.fromhex('1eff2fe1006889004058'))
    rec['caller_witness'] = {'executed_call': dict(call) if call is not None else None, 'verified': verified,
                             'interworking': 'ARM SVC/BX -> Thumb caller -> Thumb word5 helper; no single PC window'}
    address = int(rec['reply']['address'], 16)
    for at, raw in ((0x10049E, '8068'), (0x1004A4, 'c068'), (0x2E3F44, '4058'), (0x1004B2, '4068')):
        watch = {'base': address, 'size': 24, 'captures': [], 'expected_mode': 'thumb'}
        runner.watch_scope.bind(watch, runner.count, (at, bytes.fromhex(raw)) if verified else None,
            None, kind='read', key=('APT GetLock read', at, runner.count))
        watch['capture_limit'] = 1
        runner.reply_read_watches.append(watch)
        rec['native_read_watches'].append(watch)
    for at, raw, reg, field, value in ((0x1004A0, '3060', 'r6', 'corrected_attributes', 0),
            (0x1004A6, '3860', 'r7', 'reference_state', 0), (0x1004AE, '2060', 'r4', 'mutex_handle', rec['new_handle'])):
        watch = {'address': rec['registers_before'][reg], 'buffer': 'apt_lock_outptr', 'field': field,
                 'expected_value': value, 'offset': 0, 'captures': [], 'expected_mode': 'thumb'}
        runner.watch_scope.bind(watch, runner.count, (at, bytes.fromhex(raw)) if verified else None,
                               None, key=('APT GetLock store', field, runner.count))
        watch['capture_limit'] = 1
        rec['store_watches'].append(watch)


def after_instruction(runner, uc, pc):
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None:
        return
    for call in runner.apt_lock_calls:
        if call['owner_thread_id'] != kernel.thread_state.thread_id:
            continue
        for watch in call['store_watches']:
            if any(v['field'] == watch['field'] for v in call['store_readbacks']):
                continue
            if any(c.get('matches_expected') for c in watch['captures']):
                data = watch_boot.read(uc, watch['address'], 4)
                value = int.from_bytes(data, 'little') if len(data) == 4 else None
                call['store_readbacks'].append({'field': watch['field'], 'address': watch['address'], 'pc': pc,
                    'value': value, 'matches_expected': value == watch['expected_value']})


def answer_close(runner, uc, pc, size, result):
    uc.reg_write(UC_ARM_REG_R0, 0)
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    if len(runner.apt_lock_close_calls) < SAMPLE_LIMIT:
        runner.apt_lock_close_calls.append({'pc': pc, 'handle': result['handle'],
            'backing_before': result['backing_before'], 'backing_after': result['backing_after']})


def record(runner):
    kernel = runner.kernel
    if kernel is None or kernel.apt_lock == 'none':
        return None
    backend = kernel.service_registry['APT:A'].transport.server_backend
    for call in runner.apt_lock_calls:
        call['native_stores'] = runner._summarize_store_watches(call['store_watches'])
        call['all_native_stores_observed'] = len(call['native_stores']) == 3 and all(w['store_observed'] for w in call['native_stores'])
        call['all_readbacks_match'] = len(call['store_readbacks']) == 3 and all(w['matches_expected'] for w in call['store_readbacks'])
        call['all_native_reads_consumed'] = len(call['native_read_watches']) == 4 and all(
            any(c.get('writer_verified') and c.get('destination_holds_the_read_value') for c in w['captures']) for w in call['native_read_watches'])
    return {'policy': kernel.apt_lock, 'startup_snapshot': backend.lock_startup_snapshot,
            'backing_at_stop': backend.lock.as_record(), 'get_lock_calls': runner.apt_lock_calls,
            'close_calls': runner.apt_lock_close_calls, 'sample_limit': SAMPLE_LIMIT,
            'limits': 'only attr0/COPY/unlocked; state0 reference compatibility, not hardware power state; no other APT commands'}
