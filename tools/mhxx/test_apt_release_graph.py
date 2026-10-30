"""Synthetic, model-only release graph with genuine staged Unicorn contexts."""
import copy
import unittest
from unittest import mock

import apt_contended_boot
import apt_release_3ds as model
import apt_release_context
from apt_lock_3ds import ServiceMutexBacking
from kernel_3ds import APTServerService
from test_apt_release import snapshot
from test_apt_release_context import setup
from unicorn import arm_const as arm


def staged_fixture():
    k, runner, h, pc = setup()
    plan = model.prepare(k, h)
    stage = apt_release_context.stage(k, runner.uc, plan, pc)
    assert stage['ok'], stage
    return k, runner, h, plan, stage


def graph_state(k, runner, plan):
    m, b, owner, waiter = (plan[x] for x in ('manager', 'backing', 'owner', 'waiter'))
    return (snapshot(k, runner), copy.deepcopy(m.wait_transitions), copy.deepcopy(m.transitions),
            dict(m.nominal_priorities), id(m.waits), id(m.backing_waiters), id(m.contexts),
            id(m.status), id(m.priorities), id(m.nominal_priorities), id(m.wait_transitions),
            id(owner.held_mutexes), id(owner.pending_mutexes), id(waiter.held_mutexes),
            id(waiter.pending_mutexes), id(b.waiters), b.guest_refs)


class ReleaseModelTests(unittest.TestCase):
    def test_model_transfer_and_history(self):
        k, runner, _h, p, stage = staged_fixture()
        m, b, owner, waiter, wait = (p[x] for x in ('manager', 'backing', 'owner', 'waiter', 'wait'))
        old_arch = copy.deepcopy(stage['owner_before'])
        old_epochs = copy.deepcopy(m.transitions)
        old_wait = copy.deepcopy(wait.as_record())
        sem_tid = next(t for t in m.waits if t != waiter.thread_id)
        sem_wait, sem_context = m.waits[sem_tid], m.contexts[sem_tid]
        boundary = apt_contended_boot.boundary_snapshot(runner, runner.uc, p, 'graph')
        result = model.commit_model(k, runner.uc, p, stage)
        self.assertTrue(result['ok'], result)
        self.assertIs(result['selected_candidate'], waiter)
        self.assertIs(b.holding_owner, waiter)
        self.assertNotIn(b, owner.held_mutexes)
        self.assertIn(b, waiter.held_mutexes)
        self.assertNotIn(b, waiter.pending_mutexes)
        self.assertEqual((b.recursion, b.priority, b.waiters), (1, 63, ()))
        self.assertEqual((m.priorities[owner.thread_id], m.priorities[waiter.thread_id]), (48, 47))
        self.assertEqual((m.status[owner.thread_id], m.status[waiter.thread_id]), ('Ready', 'Ready'))
        self.assertEqual(m.current_id, owner.thread_id)
        self.assertIs(k.thread_state, owner)
        self.assertIs(m.contexts[owner.thread_id], stage['owner_context'])
        self.assertIs(m.contexts[waiter.thread_id], stage['waiter_context'])
        self.assertIs(m.waits[sem_tid], sem_wait)
        self.assertIs(m.contexts[sem_tid], sem_context)
        self.assertNotIn(waiter.thread_id, m.waits)
        self.assertNotIn(b, m.backing_waiters)
        self.assertEqual(result['history']['blocked_wait_before'], old_wait)
        self.assertEqual(m.transitions, old_epochs)
        self.assertFalse(result['context_loaded'])
        self.assertFalse(result['guest_resumed'])
        self.assertFalse(result['result_consumed'])
        import thread_boot
        self.assertEqual(thread_boot.snapshot(runner.uc), old_arch)
        after = apt_contended_boot.boundary_snapshot(runner, runner.uc, p, 'graph')
        for key in boundary['stable']:
            if key != 'mutex':
                self.assertEqual(boundary['stable'][key], after['stable'][key], key)
        self.assertEqual(result['history']['blocked_wait_before']['backing']['holding_owner']['thread_id'], owner.thread_id)
        self.assertFalse(model.commit_model(k, runner.uc, p, stage)['ok'])

    def test_stale_and_forged_stages(self):
        for variant in ('stale', 'foreign', 'multiple', 'fake_context', 'tampered_context',
                        'changed_live_cpu', 'failed_stage', 'other_uc', 'blocked_record'):
            with self.subTest(variant=variant):
                k, runner, _h, p, stage = staged_fixture()
                b = p['backing']
                if variant == 'stale': p['owner_nominal'] += 1
                elif variant == 'foreign':
                    backend = k.service_registry['APT:A'].transport.server_backend
                    assert isinstance(backend, APTServerService)
                    backend.lock = ServiceMutexBacking()
                elif variant == 'multiple': b.waiters = (p['waiter'], p['waiter'])
                elif variant == 'fake_context': stage['waiter_context'] = runner.uc.context_save()
                elif variant == 'tampered_context': stage['waiter_context'].reg_write(arm.UC_ARM_REG_R1, 123)
                elif variant == 'changed_live_cpu': runner.uc.reg_write(arm.UC_ARM_REG_R1, 888)
                elif variant == 'failed_stage': stage = {'ok': False}
                elif variant == 'other_uc':
                    _, other, _, _ = setup()
                    runner = other
                elif variant == 'blocked_record': p['wait'].context_record['architecture']['gpr']['r1'] += 1
                before = graph_state(k, runner, p)
                self.assertFalse(model.commit_model(k, runner.uc, p, stage)['ok'])
                self.assertEqual(before, graph_state(k, runner, p))

    def test_each_checkpoint_rolls_back(self):
        for point in ('release', 'acquire', 'contexts', 'remove_waiter', 'ready_history'):
            with self.subTest(point=point):
                k, runner, _, p, stage = staged_fixture()
                before = graph_state(k, runner, p)
                def fault(actual, requested=point):
                    if actual == requested:
                        raise RuntimeError('injected')
                with mock.patch.object(model, '_model_checkpoint', side_effect=fault):
                    result = model.commit_model(k, runner.uc, p, stage)
                self.assertEqual(result['reason'], 'release_model_rolled_back')
                self.assertTrue(result['restoration_confirmed'])
                self.assertEqual(before, graph_state(k, runner, p))
                self.assertEqual(model.commit_model(k, runner.uc, p, stage)['reason'], 'invalid_stage_receipt')

    def test_unconfirmable_rollback_is_terminal(self):
        k, runner, _, p, stage = staged_fixture()
        m = p['manager']
        def corrupt(point):
            if point == 'release':
                m.waits = {}
                raise RuntimeError('injected container replacement')
        with mock.patch.object(model, '_model_checkpoint', side_effect=corrupt):
            result = model.commit_model(k, runner.uc, p, stage)
        self.assertEqual(result['reason'], 'release_model_rollback_failed')
        self.assertFalse(result['restoration_confirmed'])
        self.assertTrue(result['terminal'])


if __name__ == '__main__':
    unittest.main()
