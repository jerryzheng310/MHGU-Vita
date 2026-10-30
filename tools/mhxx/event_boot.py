"""Narrow transactional SVC17: no guest memory writes or output pointer input."""
import copy

from unicorn import arm_const as arm

import event_3ds
import thread_boot


def create(kernel, uc, pc, mode, size, count):
    registry, handles, thread = kernel.event_registry, kernel.handles, kernel.thread_state
    if registry is None or handles is None or thread is None or mode != 'arm' or size != 4:
        return {'ok': False, 'reason': 'unsupported_event_context'}
    if uc.reg_read(arm.UC_ARM_REG_R1) != 0:
        return {'ok': False, 'reason': 'unsupported_reset_type'}
    if len(registry.live) >= registry.maximum:
        return {'ok': False, 'reason': 'application_event_full'}
    handle = handles._next_handle
    if (handles.open_count >= handles.capacity or not 0 < handle <= 0xFFFFFFFF
            or handle in handles.objects or handle in (0xFFFF8000, 0xFFFF8001)):
        return {'ok': False, 'reason': 'handle_namespace_full'}
    try:
        before = thread_boot.snapshot(uc)
    except Exception as error:  # noqa: BLE001 - fail closed before any mutation
        return {'ok': False, 'reason': 'architecture_backup_failed', 'error': str(error)}
    if before['gpr']['pc'] != pc:
        return {'ok': False, 'reason': 'pc_mismatch'}
    namespace = (dict(handles.objects), handles._next_handle, handles.created, handles.closed)
    live, next_id = dict(registry.live), registry.next_object_id
    backing = None
    ref = None
    try:
        backing = event_3ds.ApplicationEventBacking(registry, thread.thread_id)
        ref = event_3ds.EventRef(backing, pc, count)
        handles.allocate('ApplicationEventRef', pc, count, session=ref)
        registry.publish(backing)
        expected = copy.deepcopy(before)
        expected['gpr'].update({'r0': 0, 'r1': handle, 'pc': pc + size})
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_R1, handle)
        uc.reg_write(arm.UC_ARM_REG_PC, pc + size)
        after = thread_boot.snapshot(uc)
        if after != expected:
            raise RuntimeError('architecture return mismatch')
        return {'ok': True, 'handle': handle, 'object': ref.as_record(),
                'registry': registry.as_record(), 'architecture_before': before,
                'architecture_after': after, 'guest_memory_written': False}
    except Exception as error:  # noqa: BLE001 - transaction boundary
        errors = []
        for reg, value in ((arm.UC_ARM_REG_R0, before['gpr']['r0']),
                           (arm.UC_ARM_REG_R1, before['gpr']['r1']),
                           (arm.UC_ARM_REG_PC, before['gpr']['pc'])):
            try:
                uc.reg_write(reg, value)
            except Exception as restore_error:  # noqa: BLE001
                errors.append(str(restore_error))
        try:
            if thread_boot.snapshot(uc) != before:
                errors.append('architecture restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001
            errors.append(str(restore_error))
        try:
            handles.objects, handles._next_handle, handles.created, handles.closed = namespace
            registry.live, registry.next_object_id = live, next_id
            if backing is not None:
                backing.guest_refs = 0
                backing.destroyed = True
            if ref is not None:
                ref.backing = None
                ref.closed = True
            if ((handles.objects, handles._next_handle, handles.created, handles.closed) != namespace
                    or registry.live != live or registry.next_object_id != next_id):
                errors.append('model restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001
            errors.append(str(restore_error))
        return {'ok': False, 'reason': 'rollback_failed' if errors else 'create_failed_rolled_back',
                'error': str(error), 'restore_errors': errors, 'restoration_confirmed': not errors}


def request(runner, uc, pc, raw, mode, size):
    kernel = runner.kernel
    try:
        before = observation_state(runner, uc)
        registry_before = kernel.event_registry.as_record()
    except Exception as error:  # noqa: BLE001 - observation must not gate the kernel input
        before = {'observation_error': str(error)}
        registry_before = None
    result = create(kernel, uc, pc, mode, size, runner.count)
    if not result['ok']:
        runner.stop('sync_objects_failclosed', {'pc': pc, 'bytes': raw.hex(), 'mode': mode,
                                                'svc_immediate': 0x17, **result})
        return
    try:
        after = observation_state(runner, uc)
    except Exception as error:  # noqa: BLE001 - observational only
        after = {'observation_error': str(error)}
    call = {'svc_number': '0x17', 'name': 'CreateEvent', 'pc': pc, 'opcode': raw.hex(),
            'mode': mode, 'owner_thread_id': kernel.thread_state.thread_id, 'result': 0,
            'registry_before': registry_before, 'shared_before': before,
            'shared_after': after, **result}
    try:
        prepare_observation(runner, uc, pc, call)
    except Exception as error:  # noqa: BLE001 - cannot change completed SVC result
        call['observation_error'] = str(error)
    runner.handled_svcs.append(call)
    runner.events.append({'pc': pc, 'kind': 'svc_handled', 'svc': 0x17,
                          'name': 'CreateEvent', 'mode': mode})


def is_event_handle(kernel, handle):
    """Recognize even closed or foreign event entries, without resolving another type."""
    return (kernel.sync_events != 'none' and kernel.handles is not None
            and isinstance(kernel.handles.objects.get(handle), event_3ds.EventRef))


def close(kernel, uc, pc, mode, size):
    """Commit register-only return and one real ApplicationEventRef close atomically."""
    handles, registry = kernel.handles, kernel.event_registry
    if handles is None or registry is None or mode != 'arm' or size != 4:
        return {'ok': False, 'reason': 'unsupported_event_close_context'}
    handle = uc.reg_read(arm.UC_ARM_REG_R0)
    ref = handles.objects.get(handle)
    if not isinstance(ref, event_3ds.EventRef) or ref.closed or ref.handle != handle:
        return {'ok': False, 'reason': 'invalid_event_ref'}
    backing = ref.backing
    if (backing is None or backing.registry is not registry or backing.destroyed
            or backing.guest_refs <= 0 or registry.live.get(backing.object_id) is not backing):
        return {'ok': False, 'reason': 'foreign_or_invalid_event_backing'}
    aliases = [(key, obj) for key, obj in handles.objects.items()
               if isinstance(obj, event_3ds.EventRef) and not obj.closed and obj.backing is backing]
    if len(aliases) != backing.guest_refs or any(obj.handle != key for key, obj in aliases):
        return {'ok': False, 'reason': 'inconsistent_event_references'}
    try:
        before = thread_boot.snapshot(uc)
    except Exception as error:  # noqa: BLE001 - fail closed before mutation
        return {'ok': False, 'reason': 'architecture_backup_failed', 'error': str(error)}
    if before['gpr']['pc'] != pc or before['gpr']['r0'] != handle:
        return {'ok': False, 'reason': 'event_close_register_mismatch'}
    namespace = (dict(handles.objects), handles._next_handle, handles.created, handles.closed)
    live, next_id = dict(registry.live), registry.next_object_id
    ref_fields, backing_fields = dict(vars(ref)), dict(vars(backing))
    registry_before = registry.as_record()
    try:
        expected = copy.deepcopy(before)
        expected['gpr'].update({'r0': 0, 'pc': pc + size})
        uc.reg_write(arm.UC_ARM_REG_R0, 0)
        uc.reg_write(arm.UC_ARM_REG_PC, pc + size)
        if thread_boot.snapshot(uc) != expected:
            raise RuntimeError('event close CPU return mismatch')
        closed = handles.close(handle)
        refs_after = backing_fields['guest_refs'] - 1
        expected_live = dict(live)
        if refs_after == 0:
            del expected_live[backing.object_id]
        expected_ref = {**ref_fields, 'closed': True, 'backing': None}
        expected_backing = {**backing_fields, 'guest_refs': refs_after, 'destroyed': refs_after == 0}
        if (closed is not ref or vars(ref) != expected_ref or vars(backing) != expected_backing
                or registry.live != expected_live
                or handles.closed != namespace[3] + 1 or handles.objects != namespace[0]
                or handles._next_handle != namespace[1] or handles.created != namespace[2]
                or registry.next_object_id != next_id):
            raise RuntimeError('event close model commit mismatch')
        if thread_boot.snapshot(uc) != expected:
            raise RuntimeError('event close architecture changed during commit')
        return {'ok': True, 'handle': handle, 'registry_before': registry_before,
                'registry_after': registry.as_record(), 'architecture_before': before,
                'architecture_after': expected, 'guest_memory_written': False}
    except Exception as error:  # noqa: BLE001 - complete transaction rollback
        errors = []
        for reg, value in ((arm.UC_ARM_REG_R0, before['gpr']['r0']),
                           (arm.UC_ARM_REG_PC, before['gpr']['pc'])):
            try:
                uc.reg_write(reg, value)
            except Exception as restore_error:  # noqa: BLE001
                errors.append('register restoration: ' + str(restore_error))
        try:
            if thread_boot.snapshot(uc) != before:
                errors.append('architecture restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001
            errors.append('architecture verification: ' + str(restore_error))
        try:
            handles.objects, handles._next_handle, handles.created, handles.closed = namespace
            registry.live, registry.next_object_id = live, next_id
            vars(backing).clear()
            vars(backing).update(backing_fields)
            vars(ref).clear()
            vars(ref).update(ref_fields)
            if ((handles.objects, handles._next_handle, handles.created, handles.closed) != namespace
                    or registry.live != live or registry.next_object_id != next_id
                    or vars(ref) != ref_fields or vars(backing) != backing_fields):
                errors.append('model restoration mismatch')
        except Exception as restore_error:  # noqa: BLE001
            errors.append('model restoration: ' + str(restore_error))
        return {'ok': False, 'reason': 'event_close_rollback_failed' if errors else 'event_close_failed_rolled_back',
                'error': str(error), 'restore_errors': errors, 'restoration_confirmed': not errors}


def request_close(runner, uc, pc, raw, mode, size):
    result = close(runner.kernel, uc, pc, mode, size)
    if not result['ok']:
        category = 'event_close_rollback_failed' if result['reason'] == 'event_close_rollback_failed' else 'sync_objects_failclosed'
        runner.stop(category, {'pc': pc, 'bytes': raw.hex(), 'mode': mode,
                               'svc_immediate': 0x23, **result})
        return
    runner.handled_svcs.append({'svc_number': '0x23', 'name': 'CloseHandle',
                                'closed_kind': 'ApplicationEventRef', 'pc': pc, **result})
    runner.events.append({'pc': pc, 'kind': 'svc_handled', 'svc': 0x23,
                          'name': 'CloseHandle', 'mode': mode})


def observation_state(runner, uc):
    """Snapshot existing independently-owned objects without changing them."""
    import notification_boot
    import service_handles_boot

    kernel = runner.kernel
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    manager = kernel.thread_manager
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    handles = kernel.handles
    return {'shared': notification_boot.conserved_state(runner, uc),
            'blocked': service_handles_boot.blocked_state(kernel, uc),
            'thread_manager': manager.as_record(kernel) if manager is not None else None,
            'apt_application': backend.application.as_record() if backend is not None and backend.application is not None else None,
            'apt_mutex': backend.lock.as_record() if backend is not None and backend.lock is not None else None,
            'notification_registry': registry.as_record() if registry is not None else None,
            'namespace': {'open': handles.open_count, 'created': handles.created, 'closed': handles.closed,
                          'next': handles._next_handle} if handles is not None else None}


def prepare_observation(runner, uc, pc, call):
    import watch_boot

    owner = runner.kernel.thread_state.thread_id
    scope = runner.watch_scope
    if scope.owner_thread_id is None:
        scope.owner_thread_id = owner
    ring = list(runner.ring)
    def witness(addr, raw, mode):
        return next((dict(e) for e in reversed(ring) if e.get('pc') == addr and e.get('bytes') == raw
                     and e.get('mode') == mode and e.get('thread_id') == owner), None)
    inner = witness(0x2e3e00, '2526f9eb', 'arm')
    wrapper = witness(0x12d69c, '04002de5', 'arm')
    outer = None
    if inner is not None and wrapper is not None:
        inner_index = max(i for i, e in enumerate(ring) if e == inner)
        wrapper_index = max(i for i, e in enumerate(ring) if e == wrapper)
        candidates = [i for i, e in enumerate(ring[:inner_index])
                      if e.get('pc') == 0x100380 and e.get('bytes') == 'e3f12ced'
                      and e.get('mode') == 'thumb' and e.get('thread_id') == owner]
        if candidates and inner_index < wrapper_index:
            outer_index = candidates[-1]
            span = ring[outer_index:wrapper_index + 1]
            if (all(e.get('thread_id') == owner for e in span)
                    and not any(e.get('pc') == 0x2e3e00 for e in ring[outer_index + 1:inner_index])
                    and not any(e.get('pc') in (0x2e3e00, 0x12d69c)
                                for e in ring[inner_index + 1:wrapper_index])):
                outer = dict(ring[outer_index])
    static_wrapper = (pc == 0x12d6a0 and watch_boot.read(uc, pc + 4, 16).hex()
                      == '00209de5001082e504d08de21eff2fe1')
    static_caller = (watch_boot.read(uc, 0x2e3e00, 24).hex()
                     == '2526f9eba01fb0e10200001a00009de5000084e50000a0e3')
    call['caller_witness'] = {'outer': outer, 'inner': inner, 'wrapper_entry': wrapper,
                              'wrapper_bytes_verified': static_wrapper,
                              'caller_bytes_verified': static_caller}
    call['store_watches'] = []
    call['store_readbacks'] = []
    ptr = None
    if wrapper is not None and static_wrapper:
        sp = call['architecture_before']['gpr']['sp']
        data = watch_boot.read(uc, sp, 4)
        ptr = int.from_bytes(data, 'little') if len(data) == 4 else None
    call['wrapper_saved_pointer_observer_only'] = ptr
    for field, verified, address, writer, raw in (
        ('wrapper', wrapper is not None and static_wrapper and ptr is not None,
         ptr, 0x12d6a8, '001082e5'),
        ('caller', outer is not None and inner is not None and wrapper is not None and static_wrapper and static_caller,
         None, 0x2e3e10, '000084e5')):
        watch = {'field': field, 'address': address, 'expected_value': call['handle'], 'captures': [],
                 'expected_mode': 'arm', 'observation_available': verified}
        call['store_watches'].append(watch)
        if verified:
            if field == 'caller':
                watch['address_policy'] = 'observed_CPU_only'
            scope.bind(watch, runner.count, (writer, bytes.fromhex(raw)), None,
                       key=('CreateEvent', field, runner.count))
            watch['capture_limit'] = 1


def after_instruction(runner, uc, pc):
    import watch_boot

    ts = runner.kernel.thread_state
    if ts is None:
        return
    for call in runner.handled_svcs:
        if call.get('name') != 'CreateEvent' or call.get('owner_thread_id') != ts.thread_id:
            continue
        for watch in call.get('store_watches', []):
            if any(r['field'] == watch['field'] for r in call['store_readbacks']):
                continue
            if not any(c.get('matches_expected') for c in watch['captures']):
                continue
            data = watch_boot.read(uc, watch['address'], 4)
            value = int.from_bytes(data, 'little') if len(data) == 4 else None
            expected_pc = 0x12d6ac if watch['field'] == 'wrapper' else 0x2e3e14
            call['store_readbacks'].append({'field': watch['field'], 'address': watch['address'],
                'pc': pc, 'next_instruction_verified': pc == expected_pc,
                'value': value, 'matches_expected': value == call['handle'], 'owner_thread_id': ts.thread_id})
