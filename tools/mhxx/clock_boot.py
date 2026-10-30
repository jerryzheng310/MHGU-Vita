"""Thin SVC28 register return and observation of the original constructor.

The inline constructor is recognized by its actual post-SVC byte sequence,
not LR (which is stale here). Arithmetic is executed by the CPU; its output
unit is deliberately unknown. No host store initializes timestamp fields.
"""
from __future__ import annotations

from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R5

import clock_3ds
import watch_boot

# Original 0x9D8850..0x9D8928, including literal pool. Relocatable fixture
# retains these bytes and PC-relative loads. NOT an arithmetic implementation.
CONSTRUCTOR_POST = bytes.fromhex(
    'c8209fe50370a0e30730a0e102c0a0e1908282e0917788e0918c89e0c1efa0e1'
    '0060a0e39e9c2ce0042092e091c621e00470a7e000e0a0e39380a1e090009fe5'
    '082092e00710a1e00630a0e1918087e0c1cfa0e192a089e09c7027e0949020e0'
    '70609fe5920320e0917327e0080090e0918689e00430a7e09c962ce092968ae0'
    '91ce2ce094a626e0090090e0926e22e00400a2e0c02fa0e1030090e0c33fa2e0'
    '002098e00300ace0a13fa0e12229a0e1001782e1031091e04009a4e01c0085e5'
    '0500a0e1181085e5f087bde844cece00ee4ad3badb34b6d782de1b43')


def answer_tick(runner, uc, addr, raw, mode, size, result):
    import memory_boot  # register naming only; no Runner import cycle

    before = {n: uc.reg_read(r) for n, r in zip(memory_boot._REG_NAMES, memory_boot._REG_IDS, strict=True)}
    uc.reg_write(UC_ARM_REG_R0, result['low_r0'])
    uc.reg_write(UC_ARM_REG_R1, result['high_r1'])
    uc.reg_write(UC_ARM_REG_PC, addr + size)
    after = {n: uc.reg_read(r) for n, r in zip(memory_boot._REG_NAMES, memory_boot._REG_IDS, strict=True)}
    if len(runner.clock_calls) >= clock_3ds.SAMPLE_LIMIT:
        return
    watches = []
    obj = uc.reg_read(UC_ARM_REG_R5)
    recognized = mode == 'arm' and watch_boot.read(uc, addr + 4, len(CONSTRUCTOR_POST)) == CONSTRUCTOR_POST
    if recognized:
        for offset, pc_delta, raw_word in ((0x1C, 0xC0, '1c0085e5'), (0x18, 0xC8, '181085e5')):
            watch = {'address': obj + offset, 'buffer': 'constructor_timestamp',
                     'field': f'object_plus_{offset:x}', 'offset': offset,
                     'expected_value': None, 'value_policy': 'observed_CPU_only', 'captures': []}
            runner.watch_scope.bind(watch, runner.count,
                                   (addr + pc_delta, bytes.fromhex(raw_word)),
                                   (addr + 4, addr + 0xD0), key=('timestamp', obj + offset))
            watches.append(watch)
    runner.clock_store_watches.extend(watches)
    runner.clock_calls.append({
        'name': 'GetSystemTick', 'svc_number': '0x28', 'pc': addr, 'opcode': raw.hex(),
        'mode': mode, 'sample': dict(result), 'registers_before': before, 'registers_after': after,
        'return_semantics': 'raw u64 R0 low/R1 high; NO Result, inputs, outptr, guest memory write or handle',
        'constructor_recognized_from_bytes': recognized,
        'constructor_object_r5': obj if recognized else None,
        'store_watches': watches,
        'timestamp_unit': 'unknown: original CPU executes magic division; not labelled milliseconds/seconds',
        'caller_scope': 'actual inline post-SVC bytes; NOT the stale LR helper'})


def record(runner):
    kernel = runner.kernel
    if kernel is None or kernel.clock_state is None:
        return None
    for call in runner.clock_calls:
        call['native_stores'] = runner._summarize_store_watches(call['store_watches'])
        call['all_constructor_stores_observed'] = bool(call['native_stores']) and all(
            s['store_observed'] for s in call['native_stores'])
    return {**kernel.clock_state.as_record(), 'guest_call_sample_limit': clock_3ds.SAMPLE_LIMIT,
            'guest_calls': runner.clock_calls,
            'note': 'raw host-elapsed compatibility ticks; constructor fields are original native CPU stores, units unknown'}
