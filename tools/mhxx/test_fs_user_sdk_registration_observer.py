"""Fault injection of the READ-ONLY 0x861 native witness (observer level).

The positive end-to-end witness is proven by
``test_fs_user_sdk_registration_cli`` over the REAL ``code_boot.main`` run.  This
module reuses a REAL captured runner (real ``Kernel3DS``/``Unicorn``/mapped
guest memory/real registration record) and injects the specific witness defects
the contract must refuse: a missing engine MEM_READ event, a read of the wrong
TLS word, a self-consistent caller LR swap, a wrong follow PC/mode, and an
equal-valued replacement of a private strong root.  A budget stop before the
follow hook is driven through the real CLI.

Every refusal must keep ``transaction_committed=True`` (the ONE program_id write
really happened), mark the witness incomplete and stop as a TOOL error - never a
fake ``native_success`` and never a rollback.
"""
from __future__ import annotations

import copy
import tempfile
import unittest
from pathlib import Path
from typing import Any

import fs_registration_boot
import test_fs_user_sdk_registration_cli as cli
from unicorn import arm_const as arm


def _captured() -> dict:
    with tempfile.TemporaryDirectory() as td:
        return cli.run_cli(Path(td))


def _binding(result: dict) -> tuple[Any, dict, dict]:
    runner = result['runner']
    assert runner is not None
    record = copy.deepcopy(result['report']['fs_user_registration']['transactions'][0])
    record['observers'] = [dict(record['observers'][0], instructions=[],
                                native_execution_witness='pending')]
    kernel = runner.kernel
    backend = kernel.fs_user_backend
    primary = kernel.thread_state
    _session_id, ref = sorted(backend.handoff_refs.items())[0]
    peer = ref.server_session
    registration = backend.registration_backend
    stack_lr = result['report']['fs_user_registration']['transactions'][0][
        'observers'][0]['instructions'][0]['caller_lr_from_guest_stack']
    sp = runner.uc.reg_read(arm.UC_ARM_REG_SP)
    binding = {
        'record': record,
        'plan': {'kernel': kernel, 'manager': kernel.thread_manager,
                 'primary': primary, 'backend': backend, 'ref': ref,
                 'registration': registration, 'session': ref.client_session,
                 'server_session': peer, 'trap_pc': 0,
                 'request_bytes': b'', 'frozen_lr': stack_lr,
                 'frozen_sp': sp},
        'kernel': kernel, 'uc': runner.uc, 'manager': kernel.thread_manager,
        'primary': primary, 'backend': backend, 'ref': ref,
        'registration': registration,
        'resolver': getattr(registration, 'resolver', None),
        'identity': kernel.process_identity, 'state': kernel.process_state,
        'tls': primary.slot_base, 'base': 0, 'stage': 0,
        'last_hook_count': None, 'frozen_lr': stack_lr, 'frozen_sp': sp,
        'stack': {'readable': True, 'sp': sp, 'r4': 0, 'lr': stack_lr},
        'final_cpu': None,
        'read_watch': {'base': primary.slot_base + 0x80, 'size': 16,
                       'captures': [], 'writer_verified': False,
                       'role': 'fs_user_registration_result_word'},
        'wrapper_proof': {'matches_pinned_wrapper': True}, 'closed': False,
        'first': None,
    }
    return runner, binding, record


def _trap_pc() -> int:
    return cli.WRAPPER + 0x20


def _prepare_runner(result: dict) -> tuple[Any, dict, int]:
    runner, binding, record = _binding(result)
    base = _trap_pc()
    binding['base'] = base
    binding['plan']['trap_pc'] = base
    runner.fs_user_registration_records = [record]
    binding['final_cpu'] = fs_registration_boot._cpu(runner.uc)
    fs_registration_boot._OBSERVERS[runner] = [binding]
    runner.stopped = False
    runner.stop_category = None
    runner.stop_detail = None
    runner.uc.reg_write(arm.UC_ARM_REG_SP, binding['frozen_sp'])
    return runner, binding, base


def _write_frame(uc, sp: int, r4: int, lr: int) -> None:
    uc.mem_write(sp, r4.to_bytes(4, 'little') + lr.to_bytes(4, 'little'))


class ObserverFaultTests(unittest.TestCase):
    def test_missing_mem_read_event_is_incomplete_and_committed(self):
        result = _captured()
        runner, binding, base = _prepare_runner(result)
        binding['stage'] = 3
        binding['first'] = {'caller_lr': binding['frozen_lr'], 'saved_r4': 0,
                            'pc': base + 4, 'hook_count': 1}
        binding['last_hook_count'] = 1
        binding['read_watch']['captures'] = []
        runner.uc.reg_write(arm.UC_ARM_REG_PC, base + 16)
        runner.uc.reg_write(arm.UC_ARM_REG_R0, 0)
        fs_registration_boot.observe(runner, runner.uc, base + 16, 4)
        detail = runner.stop_detail or {}
        self.assertEqual(runner.stop_category,
                         'fs_user_registration_postcommit_observation_failed')
        self.assertIs(detail.get('transaction_committed'), True)
        self.assertEqual(detail.get('reason'),
                         'native_result_word_read_event_missing')
        self.assertTrue(binding['record']['observers'][0]['incomplete_reason'])

    def test_read_of_the_wrong_tls_word_is_refused(self):
        result = _captured()
        runner, binding, base = _prepare_runner(result)
        binding['stage'] = 3
        binding['first'] = {'caller_lr': binding['frozen_lr'], 'saved_r4': 0,
                            'pc': base + 4, 'hook_count': 1}
        binding['last_hook_count'] = 1
        binding['read_watch']['writer_verified'] = True
        binding['read_watch']['captures'] = [{
            'pc': base + 12, 'address': hex(binding['tls'] + 0x88), 'size': 4,
            'value': 0}]
        runner.uc.reg_write(arm.UC_ARM_REG_PC, base + 16)
        runner.uc.reg_write(arm.UC_ARM_REG_R0, 0)
        fs_registration_boot.observe(runner, runner.uc, base + 16, 4)
        self.assertEqual((runner.stop_detail or {}).get('reason'),
                         'native_result_word_read_event_missing')

    def test_self_consistent_caller_lr_swap_is_refused(self):
        result = _captured()
        runner, binding, base = _prepare_runner(result)
        swapped = (binding['frozen_lr'] & 0xFFFFFFFE) + 0x40
        if not swapped & 1:
            swapped |= 1
        binding['frozen_lr'] = swapped ^ 0x2
        _write_frame(runner.uc, binding['frozen_sp'], 0x1111, swapped)
        binding['stack'] = {'readable': True, 'sp': binding['frozen_sp'],
                            'r4': 0x1111, 'lr': swapped}
        runner.uc.reg_write(arm.UC_ARM_REG_PC, base + 4)
        runner.uc.reg_write(arm.UC_ARM_REG_R0, 0)
        runner.uc.reg_write(arm.UC_ARM_REG_R4, 0x1111)
        binding['final_cpu'] = fs_registration_boot._cpu(runner.uc)
        fs_registration_boot.observe(runner, runner.uc, base + 4, 4)
        self.assertEqual((runner.stop_detail or {}).get('reason'),
                         'caller_stack_lr_is_not_the_frozen_caller_lr')

    def test_wrong_follow_pc_is_refused(self):
        result = _captured()
        runner, binding, base = _prepare_runner(result)
        binding['stage'] = 4
        binding['first'] = {'caller_lr': 0x101005, 'saved_r4': 0x33,
                            'pc': base + 4, 'hook_count': 1}
        binding['last_hook_count'] = 1
        runner.uc.reg_write(arm.UC_ARM_REG_PC, 0x101007)
        runner.uc.reg_write(arm.UC_ARM_REG_R4, 0x33)
        fs_registration_boot.observe(runner, runner.uc, 0x101007, 2)
        self.assertEqual((runner.stop_detail or {}).get('reason'),
                         'caller_follow_pc_mismatch')

    def test_equal_valued_private_root_clone_is_refused(self):
        result = _captured()
        runner, binding, base = _prepare_runner(result)
        _write_frame(runner.uc, binding['frozen_sp'], 0x10, binding['frozen_lr'])
        runner.uc.reg_write(arm.UC_ARM_REG_PC, base + 4)
        runner.uc.reg_write(arm.UC_ARM_REG_R0, 0)
        runner.kernel.process_state = copy.deepcopy(runner.kernel.process_state)
        fs_registration_boot.observe(runner, runner.uc, base + 4, 4)
        self.assertEqual((runner.stop_detail or {}).get('reason'),
                         'observer_private_root_replaced')

    def test_budget_stop_before_the_follow_hook_is_a_tool_error(self):
        with tempfile.TemporaryDirectory() as td:
            first = cli.run_cli(Path(td))
        hook = first['report']['fs_user_registration']['transactions'][0][
            'observers'][0]['instructions'][0]['hook_count']
        with tempfile.TemporaryDirectory() as td:
            budget = cli.run_cli(Path(td),
                                 extra=tuple(cli.INIT_FLAGS + [
                                     '--max-instructions', str(hook + 1)]))
        self.assertEqual(budget['exit'], 2)
        self.assertEqual(budget['report']['execution']['stop_category'],
                         'fs_user_registration_postcommit_observation_failed')
        detail = budget['report']['execution']['stop_detail']
        self.assertIs(detail.get('transaction_committed'), True)
        record = budget['report']['fs_user_registration']['transactions'][0]
        self.assertEqual(record['observers'][0]['native_execution_witness'], 'pending')
        self.assertTrue(record.get('observer_truncated'))


if __name__ == '__main__':
    unittest.main()
