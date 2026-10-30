"""Synthetic SVC14 hook, model/CPU transaction and native waiter instruction."""
# ruff: noqa: B023 -- synchronous per-subtest fault injection
import copy
import unittest
from unittest import mock

import apt_contended_boot
import apt_release_3ds as graph
import apt_release_boot as boot
import thread_boot
from test_apt_release_context import setup
from test_apt_release_graph import graph_state
from unicorn import UC_HOOK_CODE
from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcError


def fixture(remove_runner_hook=False):
    original = Uc.hook_add
    hooks = []
    def add(uc, kind, *args, **kwargs):
        result = original(uc, kind, *args, **kwargs)
        if kind == UC_HOOK_CODE:
            hooks.append((uc, result))
        return result
    with mock.patch.object(Uc, 'hook_add', add):
        k, runner, h, pc = setup()
    uc = runner.uc
    if remove_runner_hook:
        for target, hook in hooks:
            if target is uc:
                uc.hook_del(hook)
    uc.mem_write(pc, bytes.fromhex('140000ef'))  # synthetic owner SVC14
    plan = graph.prepare(k, h)
    return k, runner, pc, plan


def request(runner, pc):
    return boot.request(runner, runner.uc, pc, bytes.fromhex('140000ef'), 'arm', 4)


class TransactionTests(unittest.TestCase):
    def test_native_hook_and_waiter_instruction(self):
        k, runner, pc, p = fixture(remove_runner_hook=True)
        uc = runner.uc
        m, owner, waiter, b = (p[x] for x in ('manager', 'owner', 'waiter', 'backing'))
        sem_tid = next(t for t in m.waits if t != waiter.thread_id)
        sem, semctx = m.waits[sem_tid], m.contexts[sem_tid]
        owner_before = thread_boot.snapshot(uc)
        boundary = apt_contended_boot.boundary_snapshot(runner, uc, p, 'transaction')
        tls = bytes(uc.mem_read(owner.page_start, 0x1000))
        waiter_pc = p['wait'].deferred_resume_pc
        # Synthetic original waiter continuation: ARM NOP (MOV r0,r0); not game code.
        uc.mem_write(waiter_pc, bytes.fromhex('0000a0e1'))
        observed = []
        def hook(active, address, size, unused):
            observed.append((address, size, bytes(active.mem_read(address, size))))
            request_result = boot.request(runner, active, address, observed[-1][2], 'arm', size)
            self.assertTrue(request_result['ok'], request_result)
        handle = uc.hook_add(UC_HOOK_CODE, hook, begin=pc, end=pc + 3)
        uc.emu_start(pc, 0, count=1)
        uc.hook_del(handle)
        self.assertEqual(observed, [(pc, 4, bytes.fromhex('140000ef'))])
        self.assertEqual(thread_boot.snapshot(uc), owner_before)
        result = boot.apply_transition(runner, uc)
        self.assertTrue(result['ok'], result)
        self.assertTrue(result['context_loaded'])
        self.assertFalse(result['guest_resumed'])
        self.assertIs(result['selected_candidate'], waiter)
        self.assertIs(k.thread_state, waiter)
        self.assertIs(b.holding_owner, waiter)
        self.assertEqual((m.status[owner.thread_id], m.status[waiter.thread_id], m.status[sem_tid]),
                         ('Ready', 'Running', 'WaitSynchAny'))
        self.assertIs(m.waits[sem_tid], sem)
        self.assertIs(m.contexts[sem_tid], semctx)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_PC), waiter_pc)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_R0), 0)
        self.assertEqual(m.contexts[owner.thread_id].reg_read(arm.UC_ARM_REG_PC), pc + 4)
        self.assertEqual(bytes(uc.mem_read(owner.page_start, 0x1000)), tls)
        self.assertEqual(result['history']['waiter_actual_architecture'], thread_boot.snapshot(uc))
        after = apt_contended_boot.boundary_snapshot(runner, uc, p, 'transaction')
        for key in boundary['stable']:
            if key != 'mutex':
                self.assertEqual(boundary['stable'][key], after['stable'][key], key)
        executed = []
        def witness(active, address, size, unused):
            executed.append((m.current_id, address, bytes(active.mem_read(address, size))))
        wh = uc.hook_add(UC_HOOK_CODE, witness, begin=waiter_pc, end=waiter_pc + 3)
        uc.emu_start(waiter_pc, 0, count=1)
        uc.hook_del(wh)
        self.assertEqual(executed, [(waiter.thread_id, waiter_pc, bytes.fromhex('0000a0e1'))])
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_PC), waiter_pc + 4)
        self.assertEqual(uc.reg_read(arm.UC_ARM_REG_R0), 0)

    def test_transaction_rollback_each_graph_phase(self):
        for phase in ('release', 'acquire', 'contexts', 'remove_waiter', 'ready_history', 'scheduler'):
            with self.subTest(phase=phase):
                k, runner, pc, p = fixture()
                before = graph_state(k, runner, p)
                self.assertTrue(request(runner, pc)['ok'])
                def fault(actual, expected=phase):
                    if actual == expected:
                        raise RuntimeError('injected')
                with mock.patch.object(graph, '_model_checkpoint', side_effect=fault):
                    result = boot.apply_transition(runner, runner.uc)
                self.assertEqual(result['reason'], 'release_transaction_rolled_back', result)
                self.assertTrue(result['restoration_confirmed'])
                self.assertEqual(before, graph_state(k, runner, p))
                self.assertIs(k.thread_state, p['owner'])
                self.assertEqual(p['manager'].current_id, p['owner'].thread_id)

    def test_cpu_and_stage_failures(self):
        for failure in ('stage', 'waiter_restore', 'cpr', 'readback', 'rollback_failure'):
            with self.subTest(failure=failure):
                k, runner, pc, p = fixture()
                uc = runner.uc
                before = graph_state(k, runner, p)
                self.assertTrue(request(runner, pc)['ok'])
                restore, reg_write, cpr, snap = uc.context_restore, uc.reg_write, uc.cpr_write, thread_boot.snapshot
                calls = {'restore': 0, 'cpr': 0, 'reg': 0}
                def fault_restore(ctx):
                    calls['restore'] += 1
                    restore(ctx)
                    if (failure == 'waiter_restore' and calls['restore'] == 3) or (
                            failure == 'rollback_failure' and calls['restore'] >= 3):
                        raise UcError(7)
                def fault_cpr(*args):
                    calls['cpr'] += 1
                    cpr(*args)
                    if failure == 'cpr' and calls['cpr'] == 5:
                        raise UcError(7)
                def fault_reg(reg, value):
                    calls['reg'] += 1
                    reg_write(reg, value)
                    if failure == 'stage' and calls['reg'] == 1:
                        raise UcError(7)
                def fault_snapshot(active):
                    actual = snap(active)
                    if failure == 'readback' and calls['restore'] == 3:
                        actual = copy.deepcopy(actual)
                        actual['gpr']['r1'] ^= 1
                    return actual
                with (mock.patch.object(uc, 'context_restore', side_effect=fault_restore),
                      mock.patch.object(uc, 'cpr_write', side_effect=fault_cpr),
                      mock.patch.object(uc, 'reg_write', side_effect=fault_reg),
                      mock.patch.object(thread_boot, 'snapshot', side_effect=fault_snapshot)):
                    result = boot.apply_transition(runner, uc)
                self.assertFalse(result['ok'], result)
                expected = ('release_context_stage_failed' if failure == 'stage' else
                            'release_transaction_rollback_failed' if failure == 'rollback_failure' else
                            'release_transaction_rolled_back')
                self.assertEqual(result['reason'], expected, result)
                self.assertEqual(result['restoration_confirmed'], failure != 'rollback_failure')
                self.assertTrue(result['terminal'])
                self.assertEqual(before[1:], graph_state(k, runner, p)[1:])
                if result['restoration_confirmed']:
                    self.assertEqual(before[0], graph_state(k, runner, p)[0])


if __name__ == '__main__':
    unittest.main()
