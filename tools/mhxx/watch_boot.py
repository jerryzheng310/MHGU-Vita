"""Bounded, per-invocation observation; never guest execution or EA emulation.

Confirmed evidence requires the actual UC access address/PC/size/value AND
verified instruction bytes. Caller PCs come from executed call events followed
by recognized stores, not from stale LR or a fabricated unwind. Unknown shapes
remain bounded generic observations and cannot confirm an original wrapper.
"""
from __future__ import annotations

from collections import Counter

from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_PC
from unicorn.unicorn import UcError

CAPTURE_LIMIT = 4
LIFETIME = 512
SIMPLE_SUFFIX = bytes.fromhex('00209de5001082e504d08de21eff2fe1')
QUERY_SUFFIX = bytes.fromhex('00609de5001086e5042086e5083086e50c4086e504609de5005086e508d08de27000bde81eff2fe1')
PROCESS_SUFFIX = bytes.fromhex('00309de5001083e5042083e504d08de21eff2fe1')
MEMORY_SUFFIX = bytes.fromhex('00209de5001082e504d08de204409de41eff2fe1')


def read(uc, pc, size):
    try:
        return bytes(uc.mem_read(pc, size))
    except UcError:
        return b''


def traced_store(runner, uc, patterns: tuple[bytes, ...]) -> tuple[int, bytes] | None:
    """Recognize a store after an ACTUALLY observed call, without guessing LR."""
    for event in reversed(runner.events):
        if (event.get('kind') != 'call' or event.get('mode') != 'arm'
                or (runner.watch_scope.owner_thread_id is not None
                    and event.get('thread_id') != runner.watch_scope.owner_thread_id)):
            continue
        start = event['pc'] + 4
        code = read(uc, start, 96)
        for offset in range(0, len(code), 4):
            raw = code[offset:offset + 4]
            if raw in patterns:
                return start + offset, raw
            # Never search beyond the caller's first unconditional return.
            word = int.from_bytes(raw, 'little')
            if (raw in (bytes.fromhex('1eff2fe1'), bytes.fromhex('04f09de4'))
                    or (word & 0x0FFF0000 == 0x08BD0000 and word & 0x8000)):
                break
    return None


class Scope:
    def __init__(self):
        self.active: list[dict] = []
        self.owner_thread_id: int | None = None
        self.created = 0
        self.retired = 0
        self.max_active = 0
        self.close_reasons: Counter = Counter()
        self.max_samples = 0
        self.deferred_after: dict[int, dict] = {}

    def bind(self, watch: dict, now: int, witness=None, window=None, kind='store', key=None):
        if 'capture_limit' in watch:
            return
        if key is not None:
            for old in self.active:
                if old.get('invocation_key') == key:
                    self.close(old, 'superseded_by_new_invocation')
        pc, raw = witness if witness is not None else (None, None)
        watch.update({'owner_thread_id': self.owner_thread_id, 'expected_pc': pc, 'expected_instruction_bytes': raw.hex() if raw else None,
                      'writer_verified': pc is not None, 'capture_limit': CAPTURE_LIMIT,
                      'total_accesses': 0, 'rejected_pc_accesses': 0,
                      'closed': False, 'closed_reason': None, 'kind': kind,
                      'scope_start_count': now,
                      'scope_deadline_count': (None if kind == 'read' and key is not None
                                               and key[0] == 'config' else now + LIFETIME),
                      'scope_window': window, 'invocation_key': key,
                      'expected_instruction_seen': False})
        self.active = [w for w in self.active if not w['closed']]
        self.active.append(watch)
        self.created += 1
        self.max_active = max(self.max_active, len(self.active))

    def defer_until_capture(self, watch, predecessor):
        """Leave a bounded watch dormant until its predecessor actually reads."""
        self.deferred_after[id(watch)] = predecessor

    def _deferred(self, watch):
        predecessor = self.deferred_after.get(id(watch))
        if predecessor is None:
            return False
        if predecessor['closed_reason'] == 'verified_access_observed':
            del self.deferred_after[id(watch)]
            return False
        return True

    def close(self, watch, reason):
        if not watch.get('closed'):
            self.deferred_after.pop(id(watch), None)
            watch['closed'] = True
            watch['closed_reason'] = reason
            self.retired += 1
            self.close_reasons[reason] += 1

    def step(self, pc, count):
        if not self.active:
            return
        for watch in self.active:
            if watch['closed'] or watch.get('owner_thread_id') != self.owner_thread_id:
                continue
            window = watch['scope_window']
            if watch['scope_deadline_count'] is not None and count > watch['scope_deadline_count']:
                self.close(watch, 'instruction_lifetime_expired')
            elif self._deferred(watch):
                continue
            elif window is not None and not window[0] <= pc < window[1]:
                self.close(watch, 'left_verified_wrapper_scope')
            elif watch['expected_instruction_seen']:
                self.close(watch, 'expected_instruction_no_matching_access')
            elif pc == watch['expected_pc']:
                watch['expected_instruction_seen'] = True
        self.active = [w for w in self.active if not w['closed']]

    def eligible(self, watch, uc, pc, size):
        if (watch.get('closed', True) or watch.get('owner_thread_id') != self.owner_thread_id
                or self._deferred(watch)):
            return False
        watch['total_accesses'] += 1
        if watch.get('expected_mode') is not None:
            observed_mode = 'thumb' if uc.reg_read(UC_ARM_REG_CPSR) & 0x20 else 'arm'
            if observed_mode != watch['expected_mode']:
                watch['rejected_pc_accesses'] += 1
                return False
            watch['last_observed_mode'] = observed_mode
        if (watch['expected_pc'] is not None
                and (pc != watch['expected_pc'] or size != 4
                     or read(uc, pc, len(bytes.fromhex(watch['expected_instruction_bytes']))).hex() != watch['expected_instruction_bytes'])):
            watch['rejected_pc_accesses'] += 1
            return False
        return len(watch['captures']) < CAPTURE_LIMIT

    def record(self, watch, capture):
        if watch['closed'] or len(watch['captures']) >= CAPTURE_LIMIT:
            return
        capture['writer_verified'] = watch['writer_verified']
        if watch.get('expected_mode') is not None:
            capture['mode'] = watch['last_observed_mode']
            capture['owner_thread_id'] = watch['owner_thread_id']
        watch['captures'].append(capture)
        self.max_samples = max(self.max_samples, len(watch['captures']))
        self.close(watch, 'verified_access_observed' if watch['writer_verified'] else 'generic_access_only_unconfirmed')

    def finish(self):
        for watch in self.active:
            self.close(watch, 'run_stopped')
        self.active = []

    def as_record(self):
        return {'capture_limit_per_watch': CAPTURE_LIMIT, 'instruction_lifetime': LIFETIME,
                'created': self.created, 'retired': self.retired, 'active': len(self.active),
                'max_active': self.max_active, 'max_samples_per_watch': self.max_samples,
                'close_reasons': dict(self.close_reasons),
                'confirmation': 'actual UC addr/PC/size/value plus verified instruction bytes; unknown caller never confirmed'}


def prepare(runner, uc, service, svc_pc, watches):
    """Attach concrete witnesses to existing report dictionaries, no ABI changes."""
    scope = runner.watch_scope
    suffix = {'QueryMemory': QUERY_SUFFIX, 'GetProcessInfo': PROCESS_SUFFIX,
              'ControlMemory': MEMORY_SUFFIX}.get(service, SIMPLE_SUFFIX)
    verified = read(uc, svc_pc + 4, len(suffix)) == suffix
    for index, watch in enumerate(watches):
        witness = None
        window = None
        buffer = watch.get('buffer', '')
        wrapper = (buffer in ('MemInfo', 'PageInfo', 'wrapper_outptr')
                   or watch.get('label') == 'wrapper_store_through_outptr')
        if wrapper and verified:
            offset = ((8, 12, 16, 20, 28)[index] if service == 'QueryMemory'
                      else 8 + index * 4 if service == 'GetProcessInfo' else 8)
            witness = svc_pc + offset, read(uc, svc_pc + offset, 4)
            window = (svc_pc + 4, svc_pc + 4 + len(suffix))
        elif buffer == 'caller_field_r4_plus_0x38':
            witness = traced_store(runner, uc, (bytes.fromhex('380084e5'),))
        elif buffer == 'mutex_handle_global' and service == 'CreateMutex':
            witness = traced_store(runner, uc, (bytes.fromhex('002084e5'),))
        elif buffer == 'thread_handle_global' and service == 'DuplicateHandle':
            witness = traced_store(runner, uc, (bytes.fromhex('000084e5'),))
        elif buffer == 'caller_global':
            witness = traced_store(runner, uc, (bytes.fromhex('040081e5'),))
        elif watch.get('label') == 'caller_store_to_global' and service == 'CreateAddressArbiter':
            witness = traced_store(runner, uc, (bytes.fromhex('000084a5'),))
        elif buffer == 'caller_heap_size_cache':
            witness = traced_store(runner, uc, tuple(bytes.fromhex(v) for v in ('084085e5', '083085e5', '083086e5')))
        elif buffer == 'linear_pool':
            raw = bytes.fromhex('00108505' if watch['offset'] == 0 else '044085e5')
            witness = traced_store(runner, uc, (raw,))
        key = (service, watch.get('address'), watch.get('field', watch.get('label')))
        scope.bind(watch, runner.count, witness, window, key=key)


def prepare_resource_read(runner, uc, pc, watch):
    suffix = bytes.fromhex('08009de5230000ef00009de514d08de204f09de4')
    witness = (pc + 12, bytes.fromhex('00009de5')) if read(uc, pc + 4, len(suffix)) == suffix else None
    runner.watch_scope.bind(watch, runner.count, witness,
                           (pc + 4, pc + 24) if witness else None,
                           kind='read', key=('Commit', watch['base']))


def prepare_reply_read(runner, uc, pc, watch):
    witness = None
    for offset in range(4, 32, 4):
        raw = read(uc, pc + offset, 4)
        if raw in (bytes.fromhex('040094a5'), bytes.fromhex('040094e5')):
            witness = pc + offset, raw
            break
    runner.watch_scope.bind(watch, runner.count, witness,
                           (pc + 4, pc + 36) if witness else None,
                           kind='read', key=('IPC reply', watch['base']))


def capture_stores(runner, uc, address, size, value, segment):
    pc = uc.reg_read(UC_ARM_REG_PC)
    for watch in tuple(runner.watch_scope.active):
        dynamic_address = (watch.get('address_policy') == 'observed_CPU_only'
                           and watch.get('writer_verified') and watch.get('address') is None)
        if watch['kind'] != 'store' or (not dynamic_address and watch.get('address') != address):
            continue
        if not runner.watch_scope.eligible(watch, uc, pc, size):
            continue
        if dynamic_address:
            watch['address'] = address  # actual verified CPU store, never computed ARM EA
        expected = watch.get('expected_value', watch.get('expected_handle'))
        if watch.get('value_policy') == 'observed_CPU_only':
            watch['expected_value'] = value  # observation, NOT a host-computed timestamp
            expected = value
        matched = watch['writer_verified'] and expected == value and size == 4
        capture = {'addr': address, 'size': size, 'value': value, 'pc': pc,
                   'instruction_bytes': read(uc, pc, len(bytes.fromhex(watch['expected_instruction_bytes'])) if watch.get('expected_instruction_bytes') else 4).hex(), 'segment': segment,
                   'matches_expected': matched}
        runner.watch_scope.record(watch, capture)
        rec = runner._query_by_watch.get(id(watch))
        if (rec is not None and 'readback_after_wrapper_stores' not in rec
                and all(any(c['matches_expected'] for c in w['captures'])
                        for w in rec['wrapper_store_watches'])):
            runner._pending_query_readback = rec
