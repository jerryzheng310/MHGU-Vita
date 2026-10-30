"""Bounded synthetic ARM SVC32/continuation and real-UC transaction faults.

No MHXX code or public Runner/CLI/dispatch integration is exercised.
"""
# ruff: noqa: B023 -- fault closures are used synchronously within each subtest
import copy
import json
import struct
import unittest
from dataclasses import replace
from typing import Any
from unittest import mock

import apt_glance_3ds as model
import apt_glance_boot as boot
import apt_init_3ds
import kernel_3ds as k3
import srv_ipc
import test_apt_glance as prep_tests
from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_READ, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc


class Harness:
    def __init__(self, kernel):
        self.kernel = kernel


def fixture() -> tuple[Any, Harness, int, model.GlancePlan]:
    case: Any = prep_tests.GlanceTests()
    case.setUp()
    pc = 0x100000
    # ARM SVC32; LDR header/signal/null-handle/first payload word.
    case.uc.mem_write(pc, struct.pack('<5I', 0xEF000032, 0xE5941000, 0xE594200C, 0xE5943018, 0xE5956000))
    case.uc.reg_write(arm.UC_ARM_REG_PC, pc)
    case.uc.reg_write(arm.UC_ARM_REG_R4, case.address)
    case.uc.reg_write(arm.UC_ARM_REG_R5, case.target)
    case.uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0x12345678)
    answer = model.prepare(case.k, case.session, case.snap, case.uc)
    assert answer['ok'], answer
    return case, Harness(case.k), pc, answer['plan']


def _without_guard(boundary):
    """Boundary minus the ONE allowed post-context-restore guard revocation."""
    boundary = copy.deepcopy(boundary)
    for key in ('exclusive', 'exclusive_generation', 'exclusive_pending'):
        boundary['manager'].pop(key, None)
    return boundary


class TransactionTests(unittest.TestCase):
    def assert_recovered(self, case, before, result):
        self.assertEqual(result['reason'], 'apt_glance_rolled_back', result)
        self.assertIs(result['committed'], False)
        self.assertIs(result['reply_sent'], False)
        self.assertFalse(result['reply_visibility_unknown'])
        self.assertTrue(result['terminal'] and result['restoration_confirmed'])
        self.assertFalse(result['guest_resumed'])
        # The real context restore distrusts the exclusive monitor exactly like
        # exclusive_boot.context_loaded; it is NEVER restored as trusted and no
        # backend clear is claimed.
        guard = result['exclusive_guard']
        self.assertEqual(guard['reason'], boot.GUARD_REASON)
        self.assertIs(guard['trusted'], False)
        self.assertIs(guard['backend_monitor_clear_verified'], False)
        self.assertEqual(guard['thread_id'], case.ts.thread_id)
        self.assertEqual(case.k.thread_manager.exclusive_generation,
                         before['manager']['exclusive_generation'] + 1)
        self.assertEqual(case.k.thread_manager.exclusive, guard)
        self.assertEqual(_without_guard(case.boundary()), _without_guard(before))

    def test_real_svc_hook_commit_and_native_ldr_consumers(self):
        c, runner, pc, p = fixture()
        uc = c.uc
        observed = []
        def stop(active, address, size, unused):
            observed.append((address, size, bytes(active.mem_read(address, size)).hex()))
            active.emu_stop()
        h = uc.hook_add(UC_HOOK_CODE, stop, begin=pc, end=pc)
        uc.emu_start(pc, pc + 4, count=1)
        uc.hook_del(h)
        self.assertEqual(observed, [(pc, 4, '320000ef')])
        # Full project ARM arch includes explicit SPSR; compare like with like.
        cpu = boot.architecture_snapshot(uc)
        baseline = [getattr(obj, attr) for obj, attr in boot._counter_targets(p)]
        order = []
        original = uc.mem_write
        def write(address, data):
            order.append((address, len(data)))
            return original(address, data)
        with mock.patch.object(uc, 'mem_write', side_effect=write):
            result = boot.commit(runner, uc, p, pc)
        self.assertTrue(result['ok'], result)
        self.assertIs(result['committed'], True)
        self.assertEqual(order, [(c.address, 32), (c.target, 4096), (c.address + 32, 4)])
        self.assertTrue(all(result['checks'].values()))
        self.assertEqual(result['pre']['cpu'], cpu)
        self.assertEqual(result['post']['cpu'], boot.architecture_snapshot(uc))
        expected = copy.deepcopy(cpu)
        expected['gpr'].update(r0=0, pc=pc + 4)
        self.assertEqual(boot.architecture_snapshot(uc), expected)
        self.assertEqual(boot.architecture_snapshot(uc)['tpidruro'], c.ts.slot_base)
        self.assertEqual(boot.architecture_snapshot(uc)['tpidrurw'], 0x12345678)
        self.assertEqual(struct.unpack('<9I', bytes(uc.mem_read(c.address, 36))),
                         (0xE0104, 0, 0, 1, 0, 0x10, 0, 0x04000002, c.target))
        self.assertEqual(bytes(uc.mem_read(c.target, 4096)), bytes(4096))
        self.assertEqual(result['post']['counters'], [v + 1 for v in baseline])
        self.assertEqual(result['actual_size'], 0)
        self.assertEqual(c.slot.pending, {'sender_id': 0, 'destination_id': 0x300,
                                         'signal': 1, 'buffer': b'', 'object': None})
        self.assertLess(len(json.dumps(result)), 65536)
        reads = []
        hook = uc.hook_add(UC_HOOK_MEM_READ, lambda active, access, addr, size, value, unused:
                           reads.append((addr, size)))
        uc.emu_start(pc + 4, pc + 20, count=4)
        uc.hook_del(hook)
        self.assertEqual([uc.reg_read(r) for r in (arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2,
                                                  arm.UC_ARM_REG_R3, arm.UC_ARM_REG_R6)],
                         [0xE0104, 1, 0, 0])
        self.assertEqual(reads, [(c.address, 4), (c.address + 12, 4), (c.address + 24, 4), (c.target, 4)])
        # Replay cannot charge another completion after reply overwrote the request.
        self.assertFalse(boot.commit(runner, uc, p, pc)['ok'])
        self.assertEqual([getattr(obj, attr) for obj, attr in boot._counter_targets(p)], [v + 1 for v in baseline])

    def test_partial_each_write_rolls_back_both_full_buffers(self):
        for stage in ('prefix', 'payload', 'tail'):
            with self.subTest(stage=stage):
                c, runner, pc, p = fixture()
                before = c.boundary()
                original, fired = c.uc.mem_write, []
                at, size = {'prefix': (c.address, 32), 'payload': (c.target, 4096),
                            'tail': (c.address + 32, 4)}[stage]
                def partial(address, data):
                    if not fired and (address, len(data)) == (at, size):
                        fired.append(True)
                        original(address, data[:max(1, len(data) // 2)])
                        raise RuntimeError('injected partial ' + stage)
                    return original(address, data)
                with mock.patch.object(c.uc, 'mem_write', side_effect=partial):
                    result = boot.commit(runner, c.uc, p, pc)
                self.assertTrue(fired)
                self.assert_recovered(c, before, result)

    def test_each_readback_failure_is_real_memory_rollback(self):
        for phase, size, address_kind in (('prefix_written', 32, 'reply'),
                                         ('payload_written', 4096, 'target'),
                                         ('tail_written', 36, 'reply'),
                                         ('tail_written', 4096, 'target')):
            with self.subTest(phase=phase, size=size):
                c, runner, pc, p = fixture()
                before = c.boundary()
                original = c.uc.mem_read
                active, fired = [], []
                def checkpoint(name):
                    active[:] = [name]
                def read(address, count):
                    data = original(address, count)
                    target = c.address if address_kind == 'reply' else c.target
                    if active == [phase] and not fired and (address, count) == (target, size):
                        fired.append(True)
                        return bytes([data[0] ^ 1]) + bytes(data[1:])
                    return data
                with (mock.patch.object(boot, '_checkpoint', side_effect=checkpoint),
                      mock.patch.object(c.uc, 'mem_read', side_effect=read)):
                    result = boot.commit(runner, c.uc, p, pc)
                self.assertTrue(fired)
                self.assert_recovered(c, before, result)

    def test_return_helper_failure_and_independent_full_arch_check(self):
        for fault in ('pc_partial', 'hidden_arch'):
            c, runner, pc, p = fixture()
            before = c.boundary()
            original_write, original_return = c.uc.reg_write, boot.apt_mutex_boot.return_verified
            fired = []
            def write(reg, value):
                original_write(reg, value)
                if not fired and reg == arm.UC_ARM_REG_PC and value == pc + 4:
                    fired.append(True)
                    raise RuntimeError('injected partial PC return')
            def real_return(uc, at):
                result = original_return(uc, at)
                self.assertTrue(result['ok'])
                uc.reg_write(arm.UC_ARM_REG_D3, 0xDEADBEEF12345678)
                uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0x44556677)
                return result
            patch = (mock.patch.object(c.uc, 'reg_write', side_effect=write) if fault == 'pc_partial'
                     else mock.patch.object(boot.apt_mutex_boot, 'return_verified', side_effect=real_return))
            with patch:
                result = boot.commit(runner, c.uc, p, pc)
            self.assert_recovered(c, before, result)

    def test_provenance_counters_and_metadata_failures_restore_graph(self):
        phases = ('readbacks_verified', 'returned', 'provenance', *boot.COUNTERS, 'metadata_ready')
        for phase in phases:
            with self.subTest(phase=phase):
                c, runner, pc, p = fixture()
                before = c.boundary()
                masks = (c.ts.initialized, c.ts.kernel_written, c.ts.kernel_writes)
                pending, namespace = c.slot.pending, c.k.handles.objects
                def checkpoint(name):
                    if name == phase:
                        if phase == 'metadata_ready':
                            c.slot.pending = dict(c.slot.pending, signal=8)
                            c.slot.parameter_event.signaled = False
                            c.k.handles.objects = dict(c.k.handles.objects)
                            c.ts.initialized = bytearray(b'\1' * 512)
                            c.ts.kernel_written[:] = b'\1' * 512
                            c.uc.reg_write(arm.UC_ARM_REG_R7, 0)
                            c.uc.cpr_write(15, 0, 13, 0, 3, 0, False, 0x77770000)
                            c.uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0x88880000)
                        raise RuntimeError('injected ' + phase)
                with mock.patch.object(boot, '_checkpoint', side_effect=checkpoint):
                    result = boot.commit(runner, c.uc, p, pc)
                self.assert_recovered(c, before, result)
                self.assertIs(c.slot.pending, pending)
                self.assertIs(c.k.handles.objects, namespace)
                for actual, expected in zip((c.ts.initialized, c.ts.kernel_written, c.ts.kernel_writes), masks, strict=True):
                    self.assertIs(actual, expected)
        # Failure INSIDE the marking method, after it really altered provenance.
        c, runner, pc, p = fixture()
        mark, before = c.ts.record_kernel_write, c.boundary()
        def partial_mark(*args):
            mark(*args)
            raise RuntimeError('mark failed after mutation')
        with mock.patch.object(c.ts, 'record_kernel_write', side_effect=partial_mark):
            # The patch is itself an enlisted actual instance field.
            patched_before = c.boundary()
            result = boot.commit(runner, c.uc, p, pc)
            self.assert_recovered(c, patched_before, result)
        self.assertEqual(_without_guard(c.boundary()), _without_guard(before))

    def test_pretrusted_monitor_is_revoked_never_restored_trusted(self):
        def pretrust(c):
            manager = c.k.thread_manager
            assert manager is not None
            manager.exclusive_generation = 9
            manager.exclusive = {'thread_id': c.ts.thread_id, 'generation': 9, 'trusted': True,
                                 'reason': 'fixture pretrusted native ldrex witness',
                                 'backend_monitor_clear_verified': False}
            manager.exclusive_pending = {'pc': 0x100000, 'kind': 'ldrex', 'thread_id': c.ts.thread_id,
                                         'memory_read_seen': True, 'bytes': '00000000'}
            return manager

        def metadata_fault(name):
            if name == 'metadata_ready':
                raise RuntimeError('injected ' + name)

        # Confirmed rollback: the restored TRUSTED monitor must be distrusted.
        c, runner, pc, p = fixture()
        manager = pretrust(c)
        manager_identity, vars_identity = id(manager), id(vars(manager))
        containers = {name: id(value) for name, value in vars(manager).items()
                      if name not in ('exclusive', 'exclusive_generation', 'exclusive_pending')}
        before = c.boundary()
        with mock.patch.object(boot, '_checkpoint', side_effect=metadata_fault):
            result = boot.commit(runner, c.uc, p, pc)
        self.assert_recovered(c, before, result)
        self.assertEqual(id(manager), manager_identity)
        self.assertEqual(id(vars(manager)), vars_identity)
        for name, identity in containers.items():
            self.assertEqual(id(getattr(manager, name)), identity, name)
        self.assertIn('pretrusted native ldrex witness', before['manager']['exclusive']['reason'])
        self.assertIs(manager.exclusive['trusted'], False)
        self.assertIsNone(manager.exclusive_pending)
        # Unrecoverable rollback: the guard is STILL honestly reported untrusted/unknown.
        c, runner, pc, p = fixture()
        manager = pretrust(c)
        before_cpu = boot.architecture_snapshot(c.uc)
        original_write = c.uc.mem_write

        def refuse_target(address, data):
            if address == c.target:
                raise RuntimeError('target cannot restore')
            return original_write(address, data)

        with (mock.patch.object(boot, '_checkpoint', side_effect=metadata_fault),
              mock.patch.object(c.uc, 'mem_write', side_effect=refuse_target)):
            result = boot.commit(runner, c.uc, p, pc)
        self.assertEqual(result['reason'], 'apt_glance_rollback_failed', result)
        self.assertIsNone(result['committed'])
        self.assertIsNone(result['reply_sent'])
        self.assertTrue(result['reply_visibility_unknown'])
        self.assertIs(result['exclusive_guard']['trusted'], False)
        self.assertEqual(manager.exclusive_generation, 10)
        self.assertEqual(boot.architecture_snapshot(c.uc), before_cpu)

    def test_unconfirmed_graph_memory_context_or_cp15_recovery_is_terminal(self):
        for fault in ('graph', 'target_restore', 'context_restore', 'cp15_restore'):
            with self.subTest(fault=fault):
                c, runner, pc, p = fixture()
                before_cpu = boot.architecture_snapshot(c.uc)
                before_reply = bytes(c.uc.mem_read(c.address, 36))
                original_write, original_cp = c.uc.mem_write, c.uc.cpr_write
                returning = []
                def checkpoint(phase):
                    if phase == 'metadata_ready':
                        returning.append(True)
                        c.slot.pending['signal'] = 8
                        c.uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xDEAD0000)
                        raise RuntimeError('trigger rollback')
                def write(address, data):
                    if returning and address == c.target:
                        raise RuntimeError('target cannot restore')
                    return original_write(address, data)
                def cp(*args):
                    if returning and args[4] == 2 and args[-1] == before_cpu['tpidrurw']:
                        raise RuntimeError('CP15 cannot restore')
                    return original_cp(*args)
                patches = {'graph': mock.patch.object(boot._Graph, 'restore', side_effect=RuntimeError('graph cannot restore')),
                           'target_restore': mock.patch.object(c.uc, 'mem_write', side_effect=write),
                           'context_restore': mock.patch.object(c.uc, 'context_restore', side_effect=RuntimeError('context cannot restore')),
                           'cp15_restore': mock.patch.object(c.uc, 'cpr_write', side_effect=cp)}
                with mock.patch.object(boot, '_checkpoint', side_effect=checkpoint), patches[fault]:
                    result = boot.commit(runner, c.uc, p, pc)
                self.assertEqual(result['reason'], 'apt_glance_rollback_failed', result)
                self.assertIsNone(result['committed'])
                self.assertIsNone(result['reply_sent'])
                self.assertTrue(result['reply_visibility_unknown'])
                self.assertFalse(result['restoration_confirmed'] or result['guest_resumed'])
                self.assertTrue(result['terminal'])
                self.assertEqual(bytes(c.uc.mem_read(c.address, 36)), before_reply)
                if fault in ('graph', 'target_restore'):
                    self.assertEqual(boot.architecture_snapshot(c.uc), before_cpu)
                if fault != 'target_restore':
                    self.assertEqual(bytes(c.uc.mem_read(c.target, 4096)), p.expected_target_before)

    def test_late_stale_plan_and_trap_refuse_without_writes(self):
        for fault in ('pending_identity', 'event_flag', 'event_unknown', 'event_identity', 'table_target',
                      'target_bytes', 'reply_backup', 'guest_mask', 'kernel_mask', 'provenance',
                      'mask_identity', 'expected_refs', 'wrong_backend', 'plan_payload', 'plan_reply',
                      'closed', 'pc', 'r0', 'thumb', 'opcode', 'TLS', 'request_word'):
            with self.subTest(fault=fault):
                c, runner, pc, p = fixture()
                if fault == 'pending_identity': c.slot.pending = dict(c.slot.pending)
                elif fault == 'event_flag': c.slot.parameter_event.signaled = False
                elif fault == 'event_unknown': c.slot.parameter_event.signaled = None
                elif fault == 'event_identity':
                    event = apt_init_3ds.ServiceEventBacking('APT:Parameter')
                    vars(event).update(vars(c.slot.parameter_event))
                    c.slot.parameter_event = event
                elif fault == 'table_target': c.uc.mem_write(c.table + 4, struct.pack('<I', c.target + 4))
                elif fault == 'target_bytes': c.uc.mem_write(c.target, b'\x22')
                elif fault == 'reply_backup': c.uc.mem_write(c.address + 35, b'\x22')
                elif fault == 'guest_mask': c.ts.initialized[0xA0] = 1
                elif fault == 'kernel_mask': c.ts.kernel_written[0xA0] = 1
                elif fault == 'provenance': c.ts.kernel_writes.append({'reason': 'stale'})
                elif fault == 'mask_identity': c.ts.initialized = bytearray(c.ts.initialized)
                elif fault == 'expected_refs': p = replace(p, expected_identities=p.expected_identities[:-1])
                elif fault == 'wrong_backend': p = replace(p, backend=k3.APTServerService('get-lock-attr0', 'application-first'))
                elif fault == 'plan_payload': p = replace(p, static_payload=b'\1' * 4096)
                elif fault == 'plan_reply': p = replace(p, reply=replace(p.reply, wire_words=(0,) * 9))
                elif fault == 'closed': c.session.closed = True
                elif fault == 'pc': c.uc.reg_write(arm.UC_ARM_REG_PC, pc + 4)
                elif fault == 'r0': c.uc.reg_write(arm.UC_ARM_REG_R0, c.session.handle + 1)
                elif fault == 'thumb': c.uc.reg_write(arm.UC_ARM_REG_CPSR, c.uc.reg_read(arm.UC_ARM_REG_CPSR) | 0x20)
                elif fault == 'opcode': c.uc.mem_write(pc, bytes.fromhex('330000ef'))
                elif fault == 'request_word': c.uc.mem_write(c.address + 4, struct.pack('<I', 0x301))
                elif fault == 'TLS': c.uc.cpr_write(15, 0, 13, 0, 3, 0, False, c.ts.slot_base + 0x200)
                before = c.boundary()
                with mock.patch.object(c.uc, 'mem_write', side_effect=AssertionError('stale refusal wrote memory')):
                    result = boot.commit(runner, c.uc, p, pc)
                self.assertFalse(result['ok'], result)
                self.assertIs(result['committed'], False)
                self.assertFalse(result['reply_sent'])
                self.assertEqual(c.boundary(), before)

    def test_malformed_commit_inputs_refuse_before_any_write(self):
        plain: Any = object()
        for name in ('not_a_plan', 'foreign_runner', 'foreign_engine', 'misaligned_pc',
                     'negative_pc', 'high_pc'):
            with self.subTest(fault=name):
                c, runner, pc, p = fixture()
                engine, plan, at = c.uc, p, pc
                if name == 'not_a_plan':
                    plan = plain
                elif name == 'foreign_runner':
                    runner = Harness(plain)
                elif name == 'foreign_engine':
                    engine = Uc(UC_ARCH_ARM, UC_MODE_ARM)
                elif name == 'misaligned_pc':
                    at = pc + 2
                elif name == 'negative_pc':
                    at = -4
                elif name == 'high_pc':
                    at = 0xFFFFFFFC
                before = c.boundary()
                with mock.patch.object(c.uc, 'mem_write', side_effect=AssertionError('refusal wrote memory')):
                    result = boot.commit(runner, engine, plan, at)
                self.assertFalse(result['ok'], result)
                self.assertEqual(result['reason'], 'apt_glance_invalid_input', result)
                self.assertIs(result['committed'], False)
                self.assertFalse(result['reply_sent'] or result['guest_resumed'])
                self.assertEqual(c.boundary(), before)
        for name, patcher in (
                ('recovery_context', mock.patch.object(Uc, 'context_save', return_value=plain)),
                ('preflight_graph', mock.patch.object(boot, '_Graph', side_effect=RuntimeError('graph cannot build')))):
            with self.subTest(fault=name):
                c, runner, pc, p = fixture()
                before = c.boundary()
                with (patcher, mock.patch.object(c.uc, 'mem_write',
                                                side_effect=AssertionError('refusal wrote memory'))):
                    result = boot.commit(runner, c.uc, p, pc)
                self.assertFalse(result['ok'], result)
                self.assertEqual(result['reason'], 'apt_glance_preflight_failed'
                                 if name == 'preflight_graph' else 'apt_glance_invalid_recovery_context')
                self.assertIs(result['committed'], False)
                self.assertFalse(result['reply_sent'] or result['guest_resumed'])
                self.assertEqual(c.boundary(), before)
        c, runner, pc, p = fixture()
        p.backend.requests_received = -1  # only a live counter mutation can reach this refusal
        before = c.boundary()
        with mock.patch.object(c.uc, 'mem_write', side_effect=AssertionError('refusal wrote memory')):
            result = boot.commit(runner, c.uc, p, pc)
        self.assertEqual(result['reason'], 'apt_glance_invalid_counters', result)
        self.assertFalse(result['ok'] or result['reply_sent'])
        self.assertEqual(c.boundary(), before)

    def test_existing_strong_SM_child2_wait_context_and_mutex_unchanged(self):
        from test_apt_init import TransactionBoundaryTests
        original_add = Uc.hook_add
        hooks = []
        def add(uc, kind, *args, **kwargs):
            h = original_add(uc, kind, *args, **kwargs)
            hooks.append((uc, h))
            return h
        with mock.patch.object(Uc, 'hook_add', add):
            k, runner, session, _answer, _unused_pc = TransactionBoundaryTests().make_fixture()
        uc: Any = runner.uc
        for active, h in hooks:
            if active is uc:
                active.hook_del(h)
        backend = model.apt_lock_3ds.owned_backend(k, session)
        assert isinstance(backend, k3.APTServerService) and backend.application is not None
        assert k.process_state is not None and k.process_state.program_id is not None
        slot = backend.application
        slot.initialize(0x300, 0, k.process_state.program_id)
        ts, manager = k.thread_state, k.thread_manager
        assert ts is not None and manager is not None and k.memory_map is not None
        wait, ctx = manager.waits[2], manager.contexts[2]
        pc, target, address, table = 0x100500, 0x08100000, ts.slot_base + 0x80, ts.slot_base + 0x180
        uc.mem_map(target, 0x1000, 3)
        uc.mem_write(target, b'\xC3' * 4096)
        mm = k3.GuestMemoryMap()
        for r in k.memory_map.regions:
            mm.register(r['base'], r['size'], r['perm'], r['state'], r['origin'], r['state_source'])
        mm.register(target, 0x1000, 3, k3.MEMSTATE_PRIVATE, 'actual additional fixture target')
        mm.finalize()
        k.attach_memory_map(mm)
        uc.mem_write(pc, bytes.fromhex('320000ef'))
        uc.mem_write(address, struct.pack('<3I', *model.REQUEST_WORDS))
        uc.mem_write(table, struct.pack('<2I', model.STATIC_DESCRIPTOR, target))
        ts.record_write(address, 12)
        ts.record_write(table, 8)
        uc.reg_write(arm.UC_ARM_REG_PC, pc)
        uc.reg_write(arm.UC_ARM_REG_R0, session.handle)
        snap = srv_ipc.RequestSnapshot(address, 256, srv_ipc.IpcWord('header', 0, address, True, 0xE0080),
            (srv_ipc.IpcWord('normal', 0, address + 4, True, 0x300),
             srv_ipc.IpcWord('normal', 1, address + 8, True, 0x1000)))
        checked = model.prepare(k, session, snap, uc)
        self.assertTrue(checked['ok'], checked)
        result = boot.commit(runner, uc, checked['plan'], pc)
        self.assertTrue(result['ok'], result)
        self.assertIs(manager.waits[2], wait)
        self.assertIs(manager.contexts[2], ctx)
        self.assertEqual(manager.status[2], 'WaitSynchAny')
        self.assertEqual(result['pre']['stable']['blocked'], result['post']['stable']['blocked'])
        assert backend.lock is not None
        self.assertIs(backend.lock.holding_owner, ts)


if __name__ == '__main__':
    unittest.main()
