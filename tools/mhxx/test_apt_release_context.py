"""Real Unicorn staging and fault-injected restoration, without guest execution."""
# ruff: noqa: B023 -- synchronous per-subtest fault injection
import copy
import unittest
from unittest import mock

import apt_contended_boot
import apt_release_3ds
import apt_release_context as model
import thread_boot
from test_apt_release import fixture, snapshot
from unicorn import arm_const as arm
from unicorn.unicorn import UcContext, UcError


def setup():
    k, runner, h = fixture()
    uc = runner.uc
    # Synthetic live SVC14 boundary, intentionally distinct from the creation archive.
    uc.reg_write(arm.UC_ARM_REG_R0, h)
    uc.reg_write(arm.UC_ARM_REG_R7, 0xabcdef12)
    uc.reg_write(arm.UC_ARM_REG_D0, 0x123456789abcdef0)
    uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0x12345678)
    return k, runner, h, uc.reg_read(arm.UC_ARM_REG_PC)


class ContextStageTests(unittest.TestCase):
    def test_real_contexts_restored_and_independent(self):
        k, runner, h, pc = setup()
        uc, m = runner.uc, k.thread_manager
        assert m is not None
        plan = apt_release_3ds.prepare(k, h)
        before = snapshot(k, runner)
        boundary = apt_contended_boot.boundary_snapshot(runner, uc, plan, 'stage')
        result = model.stage(k, uc, plan, pc)
        self.assertTrue(result['ok'], result)
        self.assertEqual(before, snapshot(k, runner))
        self.assertEqual(boundary, apt_contended_boot.boundary_snapshot(runner, uc, plan, 'stage'))
        self.assertFalse(m.exclusive['trusted'])
        self.assertFalse(m.exclusive['backend_monitor_clear_verified'])
        self.assertEqual(result['owner_before']['gpr']['r7'], 0xabcdef12)
        self.assertNotEqual(result['owner_before'], m.transitions[-1]['parent_saved_context']['architecture'])
        self.assertIsInstance(result['owner_context'], UcContext)
        self.assertIsInstance(result['waiter_context'], UcContext)
        self.assertIsNot(result['owner_context'], result['waiter_context'])
        self.assertEqual(result['owner_context'].reg_read(arm.UC_ARM_REG_PC), pc + 4)
        self.assertEqual(result['owner_context'].reg_read(arm.UC_ARM_REG_R0), 0)
        self.assertEqual(result['owner_context'].reg_read(arm.UC_ARM_REG_R7), 0xabcdef12)
        self.assertEqual(result['owner_context'].reg_read(arm.UC_ARM_REG_D0), 0x123456789abcdef0)
        self.assertEqual(result['waiter_context'].reg_read(arm.UC_ARM_REG_PC), plan['wait'].deferred_resume_pc)
        self.assertEqual(result['waiter_context'].reg_read(arm.UC_ARM_REG_R0), 0)
        self.assertEqual(result['waiter_staged']['tpidruro'], plan['waiter'].slot_base)
        self.assertEqual(result['owner_staged']['tpidrurw'], 0x12345678)
        for prefix in ('owner', 'waiter'):
            expected = copy.deepcopy(result[prefix + '_before'])
            expected['gpr']['r0'] = 0
            expected['gpr']['pc'] += 4
            self.assertEqual(expected, result[prefix + '_staged'])
        self.assertFalse(result['guest_resumed'])

    def test_rejected_preconditions(self):
        for variant in ('stale', 'wrongpc', 'wrongr0', 'timeout', 'epoch', 'thumb'):
            with self.subTest(variant=variant):
                k, runner, h, pc = setup()
                plan = apt_release_3ds.prepare(k, h)
                if variant == 'stale': plan['owner_effective_before'] += 1
                elif variant == 'wrongpc': pc += 4
                elif variant == 'wrongr0': runner.uc.reg_write(arm.UC_ARM_REG_R0, 0)
                elif variant == 'timeout': plan['wait'].timeout_s64 = 0
                elif variant == 'epoch':
                    assert k.thread_manager is not None
                    k.thread_manager.creation_context_archives_by_child.pop(plan['waiter'].thread_id)
                elif variant == 'thumb': runner.uc.reg_write(arm.UC_ARM_REG_CPSR, runner.uc.reg_read(arm.UC_ARM_REG_CPSR) | 0x20)
                before = snapshot(k, runner)
                result = model.stage(k, runner.uc, plan, pc)
                self.assertFalse(result['ok'], result)
                self.assertEqual(before, snapshot(k, runner))

    def test_faults_and_restoration(self):
        for variant in ('reg_write', 'waiter_restore', 'owner_restore_once', 'owner_restore_always',
                        'cpr_write', 'save', 'initial_save'):
            with self.subTest(variant=variant):
                k, runner, h, pc = setup()
                uc = runner.uc
                plan = apt_release_3ds.prepare(k, h)
                before = snapshot(k, runner)
                restore = uc.context_restore
                reg_write = uc.reg_write
                cpr_write = uc.cpr_write
                save = uc.context_save
                calls = {'restore': 0, 'reg_write': 0, 'cpr_write': 0, 'save': 0}
                def faulty_restore(ctx):
                    calls['restore'] += 1
                    restore(ctx)  # inject after actual backend mutation
                    if ((variant == 'waiter_restore' and calls['restore'] == 1)
                            or (variant == 'owner_restore_once' and calls['restore'] == 2)
                            or (variant == 'owner_restore_always' and calls['restore'] >= 2)):
                        raise UcError(7)
                def faulty_reg(reg, value):
                    calls['reg_write'] += 1
                    reg_write(reg, value)
                    if variant == 'reg_write' and calls['reg_write'] == 1:
                        raise UcError(7)
                def faulty_cpr(*args):
                    calls['cpr_write'] += 1
                    cpr_write(*args)
                    if variant == 'cpr_write' and calls['cpr_write'] == 1:
                        raise UcError(7)
                def faulty_save():
                    calls['save'] += 1
                    if ((variant == 'save' and calls['save'] == 2)
                            or (variant == 'initial_save' and calls['save'] == 1)):
                        raise UcError(7)
                    return save()
                with (mock.patch.object(uc, 'context_restore', side_effect=faulty_restore),
                      mock.patch.object(uc, 'reg_write', side_effect=faulty_reg),
                      mock.patch.object(uc, 'cpr_write', side_effect=faulty_cpr),
                      mock.patch.object(uc, 'context_save', side_effect=faulty_save)):
                    result = model.stage(k, uc, plan, pc)
                self.assertFalse(result['ok'], result)
                self.assertTrue(result['terminal'])
                unconfirmed = variant in ('owner_restore_always', 'initial_save')
                self.assertEqual(result['restoration_confirmed'], not unconfirmed)
                self.assertEqual(result['reason'], 'release_context_rollback_failed' if unconfirmed
                                 else 'release_context_stage_failed')
                self.assertEqual(before[1:], snapshot(k, runner)[1:])
                if result['restoration_confirmed']:
                    self.assertEqual(before[0], thread_boot.snapshot(uc))


if __name__ == '__main__':
    unittest.main()
