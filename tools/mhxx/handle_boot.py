"""Narrow Runner wiring for typed references to the existing current thread.

SVC27 kernel input is ONLY R1. R0 at the trap is the C ABI outptr residue,
used solely for observing the original wrapper store, never dereferenced by
HLE to fill an output. Azahar's C++ out_handle is host-local before marshalling.
"""
from __future__ import annotations

import copy
import hashlib
import json

from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1

import memory_boot
import watch_boot

SAMPLE_LIMIT = 16


def shared_snapshot(runner, uc):
    kernel = runner.kernel
    ts = kernel.thread_state
    if ts is None:
        return {'current_thread': None}
    tls = watch_boot.read(uc, ts.slot_base, ts.slot_size)
    return {'thread_id': ts.thread_id, 'tls_base': ts.slot_base,
            'tls_bytes_sha256': hashlib.sha256(tls).hexdigest() if len(tls) == ts.slot_size else None,
            'tls_readable_bytes': len(tls),
            'thread_state': copy.deepcopy(ts.as_record()),
            'tid_allocator': kernel.thread_id_allocator.as_record(),
            'app_commit': (kernel.resource_limit_state.commit_value()
                           if kernel.resource_limit_state is not None and kernel.resource_limit_state.seeded else None),
            'physical_used': kernel.application_physical_pool.used if kernel.application_physical_pool else None,
            'vma_sha256': hashlib.sha256(json.dumps(kernel.memory_map.as_record(), sort_keys=True).encode()).hexdigest()
                          if kernel.memory_map is not None else None,
            'clock_calls': kernel.clock_state.total_calls if kernel.clock_state is not None else None}


def registers(uc):
    return {name: uc.reg_read(reg) for name, reg in zip(memory_boot._REG_NAMES, memory_boot._REG_IDS, strict=True)}


def answer_duplicate(runner, uc, pc, raw, mode, size, result, before_shared):
    before = registers(uc)
    outptr = before['r0']  # observer only, NOT a kernel input
    uc.reg_write(UC_ARM_REG_R0, result['result'])
    uc.reg_write(UC_ARM_REG_R1, result['handle'])
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    if len(runner.handle_calls) >= SAMPLE_LIMIT:
        return
    watches = [{'address': outptr, 'buffer': 'wrapper_outptr', 'field': 'thread_ref_handle',
                'offset': 0, 'expected_value': result['handle'], 'captures': []}]
    global_address = before['r4']
    if runner.segment_of(global_address) in ('data', 'bss'):
        watches.append({'address': global_address, 'buffer': 'thread_handle_global',
                        'field': 'thread_ref_handle', 'offset': 0,
                        'expected_value': result['handle'], 'captures': []})
    watch_boot.prepare(runner, uc, 'DuplicateHandle', pc, watches)
    after_shared = shared_snapshot(runner, uc)
    runner.handle_calls.append({
        'svc_number': '0x27', 'name': 'DuplicateHandle', 'pc': pc,
        'opcode': raw.hex(), 'mode': mode,
        'contract': 'libctru svc.s:280-286/svc.h svcDuplicateHandle: input R1 source ONLY; Result R0/new handle R1; guest wrapper writes C outptr',
        'source_handle_r1': result['source_handle'], 'source_resolution': result['source_resolution'],
        'outptr_r0_observer_only': outptr, 'new_handle': result['handle'], 'result': result['result'],
        'registers_before': before, 'registers_after': registers(uc),
        'entry_at_creation': result['object'].as_record(),
        'same_backing_as_current': result['same_backing_as_current'],
        'object_graph_before': result['object_graph_before'], 'object_graph_after': result['object_graph_after'],
        'shared_state_before': before_shared, 'shared_state_after': after_shared,
        'shared_state_unchanged': before_shared == after_shared,
        'store_watches': watches, 'store_readbacks': [],
        'note': 'no guest memory write by HLE; distinct opaque handle to SAME existing ThreadState, not a new thread/TID/TLS'})
    runner.handled_svcs.append({'svc_number': '0x27', 'name': 'DuplicateHandle', 'pc': pc,
                                'result': result['result'], 'handle': result['handle'],
                                'object': result['object'].as_record(), 'outptr_at_svc': outptr})
    runner.events.append({'pc': pc, 'file_off': runner.file_off(pc), 'kind': 'svc_handled',
                          'svc': 0x27, 'source_handle': result['source_handle'],
                          'new_handle': result['handle'], 'mode': mode})


def after_instruction(runner, uc, pc):
    """Freeze readback at the instruction AFTER each verified native store."""
    for call in runner.handle_calls:
        done = {r['watch_index'] for r in call['store_readbacks']}
        for index, watch in enumerate(call['store_watches']):
            if index in done or not any(c.get('matches_expected') for c in watch['captures']):
                continue
            data = watch_boot.read(uc, watch['address'], 4)
            value = int.from_bytes(data, 'little') if len(data) == 4 else None
            call['store_readbacks'].append({'watch_index': index, 'address': watch['address'],
                                            'readback_pc': pc, 'value': value,
                                            'matches_returned_handle': value == call['new_handle'],
                                            'source': 'read only AFTER actual verified UC store, before later stack reuse'})


def answer_close(runner, uc, pc, raw, mode, size, result, before_shared):
    before = registers(uc)
    uc.reg_write(UC_ARM_REG_R0, result['result'])
    uc.reg_write(UC_ARM_REG_PC, pc + size)
    if len(runner.thread_ref_close_calls) < SAMPLE_LIMIT:
        after_shared = shared_snapshot(runner, uc)
        runner.thread_ref_close_calls.append({
            'svc_number': '0x23', 'name': 'CloseHandle', 'closed_kind': 'ThreadRef',
            'pc': pc, 'opcode': raw.hex(), 'mode': mode, 'handle': result['handle'],
            'result': result['result'], 'registers_before': before, 'registers_after': registers(uc),
            'object_graph_before': result['object_graph_before'], 'object_graph_after': result['object_graph_after'],
            'shared_state_before': before_shared, 'shared_state_after': after_shared,
            'shared_state_unchanged': before_shared == after_shared,
            'current_thread_survives': result['current_thread_survives']})


def record(runner):
    kernel = runner.kernel
    if kernel is None or kernel.handle_ops == 'none':
        return None
    for call in runner.handle_calls:
        call['native_stores'] = runner._summarize_store_watches(call['store_watches'])
        call['all_stores_observed'] = bool(call['native_stores']) and all(s['store_observed'] for s in call['native_stores'])
        call['all_store_readbacks_match'] = (len(call['store_readbacks']) == len(call['store_watches'])
                                             and all(r['matches_returned_handle'] for r in call['store_readbacks']))
        call['run_end_words'] = [{'address': w['address'],
                                  'value': (int.from_bytes(data, 'little') if len(data) == 4 else None)}
                                 for w in call['store_watches']
                                 for data in [watch_boot.read(runner.uc, w['address'], 4)]]
    return {'policy': kernel.handle_ops, 'duplicate_count': kernel.thread_ref_duplicates,
            'close_count': kernel.thread_ref_closes, 'sample_limit': SAMPLE_LIMIT,
            'duplicate_calls': runner.handle_calls, 'close_calls': runner.thread_ref_close_calls,
            'object_graph_at_end': kernel.thread_ref_graph(),
            'note': 'host guest-handle reference counts only; retail refcount unknown; no scheduling/exit/TLS ownership transfer'}
