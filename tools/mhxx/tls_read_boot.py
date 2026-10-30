"""Bounded read-only TLS evidence: memory hook -> next same-owner CPU code hook.

No end-of-run register substitution, register/memory writes or hardware claims.
Internal strong references bind owners; only primitive/cycle-free data is reported.
"""
from capstone import CS_OP_REG
from capstone.arm import ARM_INS_LDR

import thread_boot

PER_OWNER = 4
TOTAL = 32
WINDOW_START, WINDOW_END = 0x180, 0x190  # four words starting 0x180..0x18c


class Observer:
    def __init__(self):
        self.owners = {}
        self.pending = {}
        self.failed = False
        self.data = {'scope': 'actual Unicorn memory/code-hook observations, NOT hardware or game-boot evidence',
                     'slot_window': {'begin': WINDOW_START, 'end_exclusive': WINDOW_END, 'last_word_start': 0x18C},
                     'per_owner_limit': PER_OWNER, 'total_limit': TOTAL, 'observations': [],
                     'sampled_by_owner': {}, 'suppressed_reads': 0, 'pending_count': 0,
                     'failure': None, 'completion_rule': 'next actual code hook for the same strong current thread; never run-end readback'}

    def current(self, runner, uc):
        k = runner.kernel
        m = k.thread_manager if k is not None else None
        owner = k.thread_state if k is not None else None
        if (m is None or owner is None or not m.owns(owner) or m.current_id != owner.thread_id
                or m.status.get(owner.thread_id) != 'Running'):
            return None
        if runner.uc is not uc:
            raise RuntimeError('foreign engine in TLS read observer')
        old = self.owners.get(owner.thread_id)
        if old is not None and (old[0] is not owner or old[1:] != (owner.slot_base, owner.slot_index)):
            raise RuntimeError('changed strong TLS read owner identity')
        return owner

    def read(self, runner, uc, slot, address, size):
        offset = address - slot.slot_base
        if not (offset < WINDOW_END and offset + size > WINDOW_START):
            return
        owner = self.current(runner, uc)
        m = runner.kernel.thread_manager
        if (owner is None or not m.owns(slot) or not 0 <= slot.slot_index < 8
                or slot.slot_size != 0x200 or slot.slot_base != m.primary.page_start + slot.slot_index * 0x200
                or not slot.slot_base <= address < address + size <= slot.slot_end()
                or not slot.is_initialized(address, size)):
            return
        tid = owner.thread_id
        count = self.data['sampled_by_owner'].get(tid, 0)
        if count >= PER_OWNER or len(self.data['observations']) >= TOTAL or (tid not in self.owners and len(self.owners) >= 8):
            self.data['suppressed_reads'] += 1
            return
        architecture = thread_boot.snapshot(uc)  # before the actual memory access, not instruction retirement
        pc, cpsr = architecture['gpr']['pc'], architecture['gpr']['cpsr']
        mode = 'thumb' if cpsr & 0x20 else 'arm'
        md = runner.thumb_md if mode == 'thumb' else runner.arm_md
        raw = bytes(uc.mem_read(pc, 2 if mode == 'thumb' else 4))
        ins = next(md.disasm(raw, pc, count=1), None)
        if ins is None and mode == 'thumb':
            raw = bytes(uc.mem_read(pc, 4))
            ins = next(md.disasm(raw, pc, count=1), None)
        if ins is None or len(raw) < ins.size:
            raise RuntimeError('cannot decode actual TLS read instruction')
        destination = None
        if ins.id == ARM_INS_LDR and size == 4 and ins.operands and ins.operands[0].type == CS_OP_REG:
            name = ins.reg_name(ins.operands[0].reg)
            name = {'sb': 'r9', 'sl': 'r10', 'fp': 'r11', 'ip': 'r12'}.get(name, name)
            if name in architecture['gpr'] and name not in ('pc', 'cpsr'):
                destination = name
        actual = bytes(uc.mem_read(address, size))
        if len(actual) != size:
            raise RuntimeError('short actual TLS read witness')
        guest = [int(bool(slot.initialized[offset + i])) for i in range(size)]
        kernel = [int(bool(slot.kernel_written[offset + i])) for i in range(size)]
        known = [int(bool(g or k)) for g, k in zip(guest, kernel, strict=True)]
        if not all(known):
            raise RuntimeError('TLS read provenance changed after legal-read guard')
        event = {'thread_id': tid, 'tls_owner_thread_id': slot.thread_id,
                 'owner_identity_verified': True, 'current_tls_base': owner.slot_base,
                 'slot_base': slot.slot_base, 'slot_index': slot.slot_index,
                 'address': address, 'size': size, 'slot_offset': offset,
                 'pc': pc, 'mode': mode, 'instruction_size': ins.size,
                 'instruction_bytes': raw[:ins.size].hex(), 'mnemonic': ins.mnemonic, 'op_str': ins.op_str,
                 'read_observation': runner.count, 'owner_sample': count + 1,
                 'actual_bytes_hex': actual.hex(), 'value_little_endian': int.from_bytes(actual, 'little'),
                 'known_mask': known, 'guest_mask': guest, 'kernel_mask': kernel,
                 'known_count': sum(known), 'guest_known_count': sum(guest), 'kernel_known_count': sum(kernel),
                 'both_known_count': sum(g and k for g, k in zip(guest, kernel, strict=True)),
                 'kernel_provenance_is_historical_not_a_zero_value_assertion': True,
                 'pre_architecture': architecture, 'destination_register': destination,
                 'status': 'pending_next_owner_hook', 'next_hook': None, 'load_completion_witnessed': False,
                 'destination_value_after': None, 'destination_matches_read_value': None}
        self.owners[tid] = (owner, owner.slot_base, owner.slot_index)
        self.data['observations'].append(event)
        self.data['sampled_by_owner'][tid] = count + 1
        self.pending.setdefault(tid, []).append((event, slot))
        self.data['pending_count'] = sum(map(len, self.pending.values()))

    def code(self, runner, uc, pc):
        owner = self.current(runner, uc)
        if owner is None or owner.thread_id not in self.pending:
            return
        entries = self.pending[owner.thread_id]
        for event, slot in entries:
            if (not runner.kernel.thread_manager.owns(slot) or slot.thread_id != event['tls_owner_thread_id']
                    or slot.slot_base != event['slot_base'] or slot.slot_index != event['slot_index']):
                raise RuntimeError('changed observed TLS slot identity before next hook')
        architecture = thread_boot.snapshot(uc)  # genuinely fresh next-hook CPU readback
        if architecture['gpr']['pc'] != pc or any(runner.count <= event['read_observation'] for event, _ in entries):
            raise RuntimeError('invalid actual next-owner code hook')
        mode = 'thumb' if architecture['gpr']['cpsr'] & 0x20 else 'arm'
        for event, _ in entries:
            sequential = pc == event['pc'] + event['instruction_size'] and mode == event['mode']
            destination = event['destination_register']
            value = architecture['gpr'].get(destination) if destination is not None else None
            matches = value == event['value_little_endian'] if destination is not None else None
            event.update({'status': 'next_owner_hook_observed' if sequential else 'incomplete_nonsequential_next_hook',
                          'next_hook': {'pc': pc, 'mode': mode, 'observation': runner.count,
                                        'thread_id': owner.thread_id, 'current_tls_base': owner.slot_base,
                                        'same_strong_thread_identity': True, 'same_strong_tls_owner_identity': True,
                                        'architecture': architecture},
                          'destination_value_after': value, 'destination_matches_read_value': matches,
                          'load_completion_witnessed': bool(sequential and destination is not None and matches)})
        del self.pending[owner.thread_id]
        self.data['pending_count'] = sum(map(len, self.pending.values()))

    def finish(self):
        for entries in self.pending.values():
            for event, _ in entries:
                event['status'] = 'incomplete_observer_failure' if self.failed else 'incomplete_no_next_owner_hook'
        # Deliberately no CPU read and no completion at end-of-run.


def _failure(runner, observer, phase, error):
    observer.failed = True
    observer.data['failure'] = {'phase': phase, 'error': str(error)}
    observer.finish()
    binding = getattr(runner, '_main_tls_allocation', None)
    state = getattr(binding, 'state', 'not_bound')
    runner.stop('tls_read_observer_failure',
                {'terminal': True, 'phase': phase, 'error': str(error), 'rollback_attempted': False,
                 'transaction_scope': 'previous TLS initialization, NOT a read-observer write transaction',
                 'transaction_committed': True if state == 'committed' else None,
                 'tls_initialization_status': {'profile': runner.tls_init, 'main_allocation_state': state,
                                               'current_thread_id': runner.kernel.thread_state.thread_id,
                                               'current_child_allocation_recorded': any(
                                                   t['to_thread_id'] == runner.kernel.thread_state.thread_id
                                                   and 'tls_allocation' in t
                                                   for t in runner.kernel.thread_manager.transitions)}})


def on_read(runner, uc, slot, address, size):
    if getattr(runner, 'tls_init', 'none') != 'azahar-zero-slot':
        return
    observer = runner._tls_read_observer
    if observer is None or observer.failed:
        return
    try:
        observer.read(runner, uc, slot, address, size)
    except Exception as error:  # noqa: BLE001 - evidence failure cannot undo committed initialization
        _failure(runner, observer, 'memory_read', error)


def on_code(runner, uc, pc):
    observer = getattr(runner, '_tls_read_observer', None)
    if (getattr(runner, 'tls_init', 'none') != 'azahar-zero-slot' or observer is None
            or observer.failed or not observer.pending):
        return
    try:
        observer.code(runner, uc, pc)
    except Exception as error:  # noqa: BLE001 - no fabricated completion or initialization rollback
        _failure(runner, observer, 'next_owner_code_hook', error)


def finish(runner):
    observer = getattr(runner, '_tls_read_observer', None)
    if observer is not None:
        observer.finish()
