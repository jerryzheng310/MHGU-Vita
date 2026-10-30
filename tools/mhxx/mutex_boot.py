"""Register-only SVC13 return and bounded native STR evidence."""
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1

import handle_boot
import watch_boot

SAMPLE_LIMIT = 16


def answer_create(runner, uc, pc, raw, mode, size, result, before_shared):
    before = handle_boot.registers(uc)
    uc.reg_write(UC_ARM_REG_R0, result['result'])
    uc.reg_write(UC_ARM_REG_R1, result['handle'])
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    if len(runner.mutex_calls) < SAMPLE_LIMIT:
        watches = [{'address': before['r0'], 'buffer': 'wrapper_outptr', 'field': 'mutex_handle', 'offset': 0,
                    'expected_value': result['handle'], 'captures': []}]
        if runner.segment_of(before['r4']) in ('data', 'bss'):
            watches.append({'address': before['r4'], 'buffer': 'mutex_handle_global', 'field': 'mutex_handle', 'offset': 0,
                            'expected_value': result['handle'], 'captures': []})
        watch_boot.prepare(runner, uc, 'CreateMutex', pc, watches)
        after_shared = handle_boot.shared_snapshot(runner, uc)
        runner.mutex_calls.append({'pc': pc, 'opcode': raw.hex(), 'mode': mode,
            'initial_locked_r1': result['initial_locked'], 'outptr_r0_observer_only': before['r0'],
            'new_handle': result['handle'], 'result': result['result'],
            'registers_before': before, 'registers_after': handle_boot.registers(uc),
            'entry_at_creation': result['object'].as_record(),
            'registry_before': result['registry_before'], 'registry_after': result['registry_after'],
            'shared_state_before': before_shared, 'shared_state_after': after_shared,
            'shared_state_unchanged': before_shared == after_shared,
            'store_watches': watches, 'store_readbacks': [],
            'note': 'HLE writes only R0/R1/PC; original CPU writes C outptr and caller field'})
    runner.handled_svcs.append({'svc_number': '0x13', 'name': 'CreateMutex', 'pc': pc,
                                'result': result['result'], 'handle': result['handle'],
                                'object': result['object'].as_record(), 'outptr_at_svc': before['r0']})
    runner.events.append({'pc': pc, 'file_off': runner.file_off(pc), 'kind': 'svc_handled',
                          'svc': 0x13, 'name': 'CreateMutex', 'mode': mode})


def answer_close(runner, uc, pc, raw, mode, size, result, before_shared):
    before = handle_boot.registers(uc)
    uc.reg_write(UC_ARM_REG_R0, result['result'])
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    if len(runner.mutex_close_calls) < SAMPLE_LIMIT:
        after_shared = handle_boot.shared_snapshot(runner, uc)
        runner.mutex_close_calls.append({'pc': pc, 'opcode': raw.hex(), 'mode': mode,
            'handle': result['handle'], 'result': result['result'], 'closed_kind': 'Mutex',
            'registers_before': before, 'registers_after': handle_boot.registers(uc),
            'registry_before': result['registry_before'], 'registry_after': result['registry_after'],
            'shared_state_before': before_shared, 'shared_state_after': after_shared,
            'shared_state_unchanged': before_shared == after_shared})


def after_instruction(runner, uc, pc):
    for call in runner.mutex_calls:
        done = {r['watch_index'] for r in call['store_readbacks']}
        for index, watch in enumerate(call['store_watches']):
            if index in done or not any(c.get('matches_expected') for c in watch['captures']):
                continue
            data = watch_boot.read(uc, watch['address'], 4)
            value = int.from_bytes(data, 'little') if len(data) == 4 else None
            call['store_readbacks'].append({'watch_index': index, 'address': watch['address'],
                'readback_pc': pc, 'value': value, 'matches_returned_handle': value == call['new_handle']})


def record(runner):
    kernel = runner.kernel
    if kernel is None or kernel.mutex_registry is None:
        return None
    for call in runner.mutex_calls:
        call['native_stores'] = runner._summarize_store_watches(call['store_watches'])
        call['all_stores_observed'] = bool(call['native_stores']) and all(s['store_observed'] for s in call['native_stores'])
        call['all_store_readbacks_match'] = (len(call['store_readbacks']) == len(call['store_watches'])
                                            and all(r['matches_returned_handle'] for r in call['store_readbacks']))
    return {'policy': kernel.sync_objects, 'create_count': kernel.mutex_creates,
            'close_count': kernel.mutex_closes, 'sample_limit': SAMPLE_LIMIT,
            'create_calls': runner.mutex_calls, 'close_calls': runner.mutex_close_calls,
            'registry_at_end': kernel.mutex_registry.as_record()}
