"""Transactional APT first-application reply. No EventWait implementation."""
from __future__ import annotations

import copy

import apt_init_3ds
import apt_mutex_boot
import handle_boot
import notification_boot
import service_handles_boot
import thread_boot
import watch_boot
from unicorn import arm_const as arm
from unicorn.unicorn import UcError


def answer_initialize(runner, uc, pc, raw, mode, size, rec, answer, session):
    kernel = runner.kernel
    assert kernel is not None and kernel.thread_state is not None and kernel.handles is not None
    plan = answer.apt_init
    checked = apt_init_3ds.prepare(kernel, session, plan.snapshot)
    if not checked['ok'] or checked['plan'].slot is not plan.slot or size != 4 or mode != 'arm':
        notification_boot.fail(runner, pc, raw, rec, checked.get('reason', 'apt_initialize_plan_changed'))
        return
    ts, handles, address = kernel.thread_state, kernel.handles, plan.address
    if not any(lo <= address and address + 20 <= hi + 1 and perm & 3 == 3
               for lo, hi, perm in uc.mem_regions()):
        notification_boot.fail(runner, pc, raw, rec, 'apt_initialize_reply_not_writable')
        return
    if uc.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base:
        notification_boot.fail(runner, pc, raw, rec, 'apt_initialize_current_tls_mismatch')
        return
    try:
        backup = bytes(uc.mem_read(address, 20))
    except UcError:
        notification_boot.fail(runner, pc, raw, rec, 'apt_initialize_backup_unreadable')
        return
    rec['registers_before'] = handle_boot.registers(uc)
    before = notification_boot.conserved_state(runner, uc)
    blocked = service_handles_boot.blocked_state(kernel, uc)
    slot_before = plan.slot.as_record()
    slot_fields = {key: copy.deepcopy(value) for key, value in vars(plan.slot).items()
                   if key not in ('notification_event', 'parameter_event')}
    backings = (plan.slot.notification_event, plan.slot.parameter_event)
    backing_fields = [dict(vars(backing)) for backing in backings]
    initial_namespace = (dict(handles.objects), handles._next_handle, handles.created, handles.closed)
    initial_mask, initial_writes = bytes(ts.kernel_written), copy.deepcopy(ts.kernel_writes)
    backend = apt_init_3ds.apt_lock_3ds.owned_backend(kernel, session)
    assert backend is not None and kernel.process_identity is not None
    counters = (backend.requests_received, backend.replies_sent, session.replies_sent,
                session.server_session.requests_serviced, kernel.sync_requests_answered)
    try:
        arch_before = thread_boot.snapshot(uc)
    except UcError:
        notification_boot.fail(runner, pc, raw, rec, 'apt_initialize_arch_backup_unreadable')
        return
    refs = []
    cpu_result = None
    memory_attempted = False
    cpu_attempted = False
    try:
        for backing in backings:
            ref = apt_init_3ds.ServiceEventRef(backing, kernel.process_identity.pid, pc, runner.count)
            handles.allocate('ServiceEventRef', pc, runner.count, session=ref)
            refs.append(ref)
        reply = apt_init_3ds.copy_reply(address, refs[0].handle, refs[1].handle)
        memory_attempted = True
        uc.mem_write(address, reply.payload)
        if bytes(uc.mem_read(address, 20)) != reply.payload:
            raise RuntimeError('reply readback mismatch')
        cpu_attempted = True
        cpu_result = apt_mutex_boot.return_verified(uc, pc)
        if not cpu_result['ok']:
            raise RuntimeError(cpu_result['reason'])
        plan.slot.initialize(0x300, 0, plan.title_id)
        marked = ts.record_kernel_write(address, 20, 'APT Initialize COPY2', pc)
        backend.requests_received += 1
        backend.replies_sent += 1
        session.replies_sent += 1
        session.server_session.requests_serviced += 1
        kernel.sync_requests_answered += 1
        plan.committed = True
    except Exception as error:  # noqa: BLE001 - terminal transaction boundary
        errors = []
        if cpu_result is not None and not cpu_result['ok'] and not cpu_result['restoration_confirmed']:
            errors.append('CPU return rollback was not confirmed')
        if memory_attempted:
            try:
                uc.mem_write(address, backup)
                if bytes(uc.mem_read(address, 20)) != backup:
                    errors.append('reply restoration readback mismatch')
            except Exception as restore_error:  # noqa: BLE001 - unverified rollback is terminal
                errors.append('reply restoration: ' + str(restore_error))
        if cpu_attempted:
            for reg, value in ((arm.UC_ARM_REG_R0, arch_before['gpr']['r0']),
                               (arm.UC_ARM_REG_PC, arch_before['gpr']['pc'])):
                try:
                    uc.reg_write(reg, value)
                except Exception as restore_error:  # noqa: BLE001 - unverified rollback is terminal
                    errors.append('register restoration: ' + str(restore_error))
        try:
            if thread_boot.snapshot(uc) != arch_before:
                errors.append('full architecture restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001 - unverified rollback is terminal
            errors.append('architecture verification: ' + str(restore_error))
        try:
            handles.objects, handles._next_handle, handles.created, handles.closed = initial_namespace
            for backing, fields in zip(backings, backing_fields, strict=True):
                vars(backing).clear()
                vars(backing).update(fields)
            for key, value in slot_fields.items():
                setattr(plan.slot, key, value)
            ts.kernel_written[:] = initial_mask
            ts.kernel_writes[:] = initial_writes
            (backend.requests_received, backend.replies_sent, session.replies_sent,
             session.server_session.requests_serviced, kernel.sync_requests_answered) = counters
            plan.committed = False
            if plan.slot.as_record() != slot_before or bytes(ts.kernel_written) != initial_mask:
                errors.append('model restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001 - unverified rollback is terminal
            errors.append('model restoration: ' + str(restore_error))
        restored = not errors
        rec['reply_write_failure'] = {'error': str(error), 'restoration_confirmed': restored,
                                      'restore_errors': errors, 'cpu': cpu_result}
        notification_boot.fail(runner, pc, raw, rec,
                               'apt_initialize_write_failed_rolled_back' if restored else 'apt_initialize_rollback_failed')
        return
    rec.update({'reply_sent': True, 'implemented': True, 'transport_result': 0,
                'owner_thread_id': ts.thread_id, 'handles': [ref.handle for ref in refs],
                'bound_pid_after': hex(session.server_session.bound_pid),
                'reply': {**reply.as_record(), 'source': 'Azahar APT Initialize MakeBuilder(1,3) PushCopyObjects(notification,parameter)',
                          'kernel_written_bytes_marked': marked},
                'slot_before': slot_before, 'slot_after': plan.slot.as_record(),
                'architecture': cpu_result, 'registers_after': handle_boot.registers(uc),
                'shared_state_before': before, 'shared_state_after': notification_boot.conserved_state(runner, uc),
                'blocked_threads_before': blocked, 'blocked_threads_after': service_handles_boot.blocked_state(kernel, uc)})
    prepare_watches(runner, uc, pc, rec)
    runner.apt_init_calls.append(rec)
    runner.srv_ipc_request = rec
    runner.srv_ipc_requests.append(rec)
    runner.events.append({'pc': pc, 'kind': 'svc_handled', 'svc': 0x32, 'service_name': 'APT:A',
                          'ipc_command_id': 2, 'mode': mode})


def prepare_watches(runner, uc, pc, rec):
    owner = rec['owner_thread_id']
    witness = next((i for i in reversed(runner.ring) if i['pc'] == 0x100440
                    and i['mode'] == 'thumb' and i['bytes'] == 'e3f17aed'
                    and i.get('thread_id', owner) == owner), None)
    verified = (pc == 0x2E3F38 and witness is not None
                and watch_boot.read(uc, 0x100444, 4).hex() == '00280bdb'
                and watch_boot.read(uc, 0x2E3F40, 8).hex() == '0068890040587047')
    rec['caller_witness'] = {'executed_call': dict(witness) if witness is not None else None, 'verified': verified}
    rec['native_read_watches'] = []
    rec['store_watches'] = []
    rec['store_readbacks'] = []
    address = int(rec['reply']['address'], 16)
    for at, raw, offset in ((0x2E3F44, '4058', 12), (0x2E3F44, '4058', 16), (0x10045E, '4068', 4)):
        watch = {'base': address + offset, 'size': 4, 'captures': [], 'expected_mode': 'thumb',
                 'reply_word_index': offset // 4}
        runner.watch_scope.bind(watch, runner.count, (at, bytes.fromhex(raw)) if verified else None,
                                None, kind='read', key=('APT Initialize read', at, offset, runner.count))
        watch['capture_limit'] = 1
        if offset == 16:
            runner.watch_scope.defer_until_capture(watch, rec['native_read_watches'][0])
        runner.reply_read_watches.append(watch)
        rec['native_read_watches'].append(watch)
    for at, raw, reg, field, value in ((0x100450, '3060', 'r6', 'notification', rec['handles'][0]),
                                       (0x10045A, '3860', 'r7', 'parameter', rec['handles'][1])):
        watch = {'address': rec['registers_before'][reg], 'buffer': 'apt_init_outptr', 'field': field,
                 'expected_value': value, 'offset': 0, 'captures': [], 'expected_mode': 'thumb'}
        runner.watch_scope.bind(watch, runner.count, (at, bytes.fromhex(raw)) if verified else None,
                                None, key=('APT Initialize store', field, runner.count))
        watch['capture_limit'] = 1
        rec['store_watches'].append(watch)


def after_instruction(runner, uc, pc):
    kernel = runner.kernel
    if kernel is None or kernel.thread_state is None:
        return
    for call in runner.apt_init_calls:
        if call['owner_thread_id'] != kernel.thread_state.thread_id:
            continue
        for watch in call['store_watches']:
            if any(v['field'] == watch['field'] for v in call['store_readbacks']):
                continue
            if any(c.get('matches_expected') for c in watch['captures']):
                data = watch_boot.read(uc, watch['address'], 4)
                value = int.from_bytes(data, 'little') if len(data) == 4 else None
                call['store_readbacks'].append({'field': watch['field'], 'address': watch['address'],
                                                 'pc': pc, 'value': value,
                                                 'matches_expected': value == watch['expected_value']})
