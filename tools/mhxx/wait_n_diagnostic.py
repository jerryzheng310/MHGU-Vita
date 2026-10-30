"""Read-only, opt-in inspection at an unimplemented ARM SVC 0x25 boundary."""
import struct

from unicorn import UC_PROT_READ
from unicorn import arm_const as arm
from unicorn.unicorn import UcError

WRAPPER = bytes.fromhex('11002de908009de50c409de5250000ef00209de5001082e504d08de204409de41eff2fe1')


def guarded_read(runner, uc, address, size):
    if type(address) is not int or address < 0 or address >= 2**32 or address + size > 2**32:
        return {'ok': False, 'reason': 'address_overflow'}
    for i in range(size):
        ok, reason, detail = runner._guest_byte_readable(address + i)
        if not ok:
            return {'ok': False, 'reason': reason, 'offset': i, 'detail': detail}
    try:
        regions = list(uc.mem_regions())
        for i in range(size):
            if not any(start <= address + i <= end and perm & UC_PROT_READ for start, end, perm in regions):
                return {'ok': False, 'reason': 'engine_not_mapped_readable', 'offset': i}
        data = bytes(uc.mem_read(address, size))
    except UcError as error:
        return {'ok': False, 'reason': 'engine_read_error', 'detail': str(error)}
    if len(data) != size:
        return {'ok': False, 'reason': 'engine_short_read', 'actual_size': len(data)}
    return {'ok': True, 'raw_hex': data.hex()}


def inspect(runner, uc, pc):
    address = uc.reg_read(arm.UC_ARM_REG_R1)
    count = uc.reg_read(arm.UC_ARM_REG_R2)
    record = {'observer_only': True, 'array_address': address, 'count': count,
              'no_consume_acquire_result_guest_write_time_or_slot_change': True}
    if count != 3:
        record.update(ok=False, reason='unsupported_count')
    else:
        record.update(guarded_read(runner, uc, address, 12))
        if record['ok']:
            values = struct.unpack('<III', bytes.fromhex(record['raw_hex']))
            table = runner.kernel.handles if runner.kernel is not None else None
            handles = []
            for value in values:
                obj = table.lookup(value) if table is not None else None
                entry = {'value': value, 'open': obj is not None, 'type': obj.type if obj is not None else None}
                backing = getattr(obj, 'backing', None)
                if backing is not None:
                    state: dict = {'type': type(backing).__name__}
                    for key in ('name', 'object_id', 'signaled', 'count', 'maximum_count', 'recursion', 'service_owned', 'destroyed'):
                        if hasattr(backing, key):
                            state[key] = getattr(backing, key)
                    owner = getattr(backing, 'holding_owner', None)
                    if hasattr(backing, 'holding_owner'):
                        state['holding_owner_thread_id'] = getattr(owner, 'thread_id', None)
                    entry['backing_state'] = state
                handles.append(entry)
            record['handles'] = handles
    wrapper = guarded_read(runner, uc, pc - 12, len(WRAPPER))
    if wrapper.get('ok') and wrapper['raw_hex'] == WRAPPER.hex():
        sp = uc.reg_read(arm.UC_ARM_REG_SP)
        saved = guarded_read(runner, uc, sp, 4)
        record['wrapper_saved_outptr'] = {'wrapper_verified': True, 'stack_address': sp, **saved,
                                         'observation_only_not_svc_input_or_written': True}
        if saved['ok']:
            record['wrapper_saved_outptr']['value'] = int.from_bytes(bytes.fromhex(saved['raw_hex']), 'little')
    else:
        record['wrapper_saved_outptr'] = {'wrapper_verified': False, 'reason': 'wrapper_unverified'}
    return record
