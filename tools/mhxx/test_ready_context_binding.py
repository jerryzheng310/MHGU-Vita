"""Sealed Ready-context provenance on real Kernel/ThreadManager/Unicorn fixtures.

The fixture chain is the real one from ``test_apt_owner_release``: main thread 1
executes the actual single-waiter ReleaseMutex transfer (child 3 becomes the real
APT mutex owner and the current Running thread) and then the owner/no-waiter
release leaves main Ready 48, child 2 blocked on its SM semaphore and child 3
Running.  No original game is executed.
"""
from __future__ import annotations

import json
import unittest
from unittest import mock

from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc

import apt_release_3ds
import ready_context_binding as model
from test_apt_owner_release import fixture as owner_fixture
from test_apt_release_context import setup
from test_apt_release_graph import staged_fixture
from test_apt_release_transaction import fixture as transaction_fixture
from test_apt_release_transaction import request


def fixture():
    k, runner, report, _captured = owner_fixture()
    return k, runner, report


def primitives_only(value):
    if isinstance(value, dict):
        return all(primitives_only(item) for item in value.values())
    if isinstance(value, list):
        return all(primitives_only(item) for item in value)
    return value is None or type(value) in (bool, int, str)


class ReadyContextBindingTests(unittest.TestCase):
    def test_real_transfer_ready_context_is_the_staged_main_context(self):
        k, runner, report = fixture()
        m = k.thread_manager
        assert m is not None
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(m.status, {1: 'Ready', 2: 'WaitSynchAny', 3: 'Running'})
        checked = model.lookup(k, runner.uc, m, m.primary)
        self.assertTrue(checked['ok'], checked)
        binding = checked['binding']
        self.assertIs(binding.context, m.contexts[m.primary.thread_id])
        self.assertIs(binding.thread, m.primary)
        self.assertIs(binding.manager, m)
        self.assertIs(binding.kernel, k)
        self.assertIs(binding.uc, runner.uc)
        record = binding.as_record()
        self.assertTrue(primitives_only(record))
        json.dumps(record)
        self.assertEqual((record['pc'], record['r0']), (0x100074, 0))
        self.assertEqual(record['status_at_bind'], 'Ready')
        self.assertEqual(record['source'], 'apt_mutex_release_transfer')
        self.assertEqual(record['thread_id'], m.primary.thread_id)
        self.assertEqual(record['slot_base'], m.primary.slot_base)
        self.assertEqual(record['slot_index'], m.primary.slot_index)
        assert k.process_identity is not None
        self.assertEqual(record['pid'], k.process_identity.pid)
        self.assertEqual(record['tpidruro'], m.primary.slot_base)
        self.assertEqual(record['spsr'], binding.context.reg_read(arm.UC_ARM_REG_SPSR))
        self.assertEqual(record['spsr'], record['architecture']['spsr'])
        # The staged SVC14 continuation, not the creation-archive/CreateThread return.
        archive = m.creation_context_archives_by_child[m.threads[3].thread_id]
        self.assertEqual(archive.reg_read(arm.UC_ARM_REG_PC), 0x100110)
        self.assertIsNot(binding.context, archive)
        self.assertIsNot(binding.context, m.creation_context_archives.get(m.primary.thread_id))
        history = runner.release_transactions[0]['history']
        self.assertEqual(history['kind'], 'mutex_release_transaction')
        staged_arch = history['owner_staged_not_executed']
        self.assertEqual(record['pc'], staged_arch['gpr']['pc'])
        self.assertEqual(record['cpacr'], staged_arch['cpacr'])
        self.assertEqual(record['tpidrurw'], staged_arch['tpidrurw'])
        self.assertEqual(record['architecture_sha256'],
                         model._digest(binding.architecture))
        self.assertEqual(history['ready_context_binding'], record)
        # The later owner/no-waiter release does not disturb the sealed binding.
        self.assertEqual(len(runner.release_transactions), 2)
        self.assertEqual(runner.release_transactions[1]['history']['kind'],
                         'mutex_owner_release_no_waiter')
        self.assertEqual(binding.epoch, 0)
        self.assertIs(model.lookup(k, runner.uc, m, m.primary)['binding'], binding)

    def test_lookup_refuses_replaced_foreign_stale_or_forged_bindings(self):
        def fresh():
            k, runner, _ = fixture()
            m = k.thread_manager
            assert m is not None
            return k, runner, m, m.primary

        def check(variant):
            k, runner, m, main = fresh()
            binding = model.lookup(k, runner.uc, m, main)['binding']
            store = model._debug_store(m)
            assert store is not None
            uc, archive = runner.uc, m.creation_context_archives_by_child[3]
            if variant == 'archive':
                m.contexts[main.thread_id] = archive
            elif variant == 'same_values_other_context':
                other = Uc(UC_ARCH_ARM, UC_MODE_ARM)
                other.mem_map(0x1000, 0x1000)
                other.context_restore(binding.context)
                same = other.context_save()
                self.assertEqual(same.reg_read(arm.UC_ARM_REG_PC),
                                 binding.context.reg_read(arm.UC_ARM_REG_PC))
                self.assertIsNot(same, binding.context)
                m.contexts[main.thread_id] = same
            elif variant == 'foreign_uc':
                uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
            elif variant == 'not_ready':
                m.status[main.thread_id] = 'Running'
            elif variant == 'tls':
                main.slot_base += 0x200
            elif variant == 'pid':
                binding.pid += 1
            elif variant == 'digest':
                binding.context_sha256 = '0' * 64
            elif variant == 'epoch':
                store.epochs[main.thread_id] = binding.epoch + 1
            elif variant == 'missing':
                store.bindings.clear()
            elif variant == 'archive_identity':
                binding.context = archive
                m.contexts[main.thread_id] = archive
            else:  # pragma: no cover - guards a typo in the variant list
                raise AssertionError(variant)
            return model.lookup(k, uc, m, main)

        expected = {
            'archive': 'ready_context_replaced',
            'same_values_other_context': 'ready_context_replaced',
            'foreign_uc': 'binding_uc_mismatch',
            'not_ready': 'ready_context_not_ready',
            'tls': 'ready_context_tls_mismatch',
            'pid': 'ready_context_pid_mismatch',
            'digest': 'ready_context_modified',
            'epoch': 'binding_epoch_stale',
            'missing': 'missing_ready_context_binding',
            'archive_identity': 'ready_context_is_creation_archive',
        }
        for variant, reason in expected.items():
            with self.subTest(variant=variant):
                result = check(variant)
                self.assertFalse(result['ok'], result)
                self.assertEqual(result['reason'], reason)

    def test_legacy_ready_context_without_binding_is_refused(self):
        k, runner, _ = fixture()
        m = k.thread_manager
        assert m is not None
        store = model._debug_store(m)
        assert store is not None
        store.bindings.clear()
        store.epochs.clear()
        self.assertEqual(model.lookup(k, runner.uc, m, m.primary)['reason'],
                         'missing_ready_context_binding')
        # A model that never ran a release transaction has the same shape.
        k2, runner2, _h, _pc = setup()
        m2 = k2.thread_manager
        assert m2 is not None
        m2.status[m2.primary.thread_id] = 'Ready'
        m2.contexts[m2.primary.thread_id] = runner2.uc.context_save()
        self.assertEqual(model.lookup(k2, runner2.uc, m2, m2.primary)['reason'],
                         'missing_ready_context_binding')

    def test_publish_refuses_non_staged_sources(self):
        k, runner, _h, plan, stage = staged_fixture()
        m, owner = plan['manager'], plan['owner']
        self.assertEqual(model.publish(k, runner.uc, m, owner, {'ok': False})['reason'],
                         'invalid_stage')
        replaced = dict(stage)
        replaced['owner_context'] = runner.uc.context_save()
        self.assertEqual(model.publish(k, runner.uc, m, owner, replaced)['reason'],
                         'staged_context_not_published')
        self.assertFalse(apt_release_3ds.commit_model(k, runner.uc, plan, replaced)['ok'])
        self.assertEqual(model.lookup(k, runner.uc, m, owner)['reason'],
                         'missing_ready_context_binding')

    def test_frozen_architecture_source_and_epoch_replacement(self):
        k, runner, _h, plan, stage = staged_fixture()
        m, owner = plan['manager'], plan['owner']
        self.assertTrue(apt_release_3ds.commit_model(k, runner.uc, plan, stage)['ok'])
        binding = model.lookup(k, runner.uc, m, owner)['binding']
        record = binding.as_record()
        source = stage['owner_staged']
        source['gpr']['r0'] = 0xBAD
        source['d0_d15'][0] = 0xBAD
        source['cpacr'] = 0xBAD
        source['tpidrurw'] = 0xBAD
        self.assertEqual(binding.as_record(), record)
        self.assertEqual(record['architecture']['gpr']['r0'], 0)
        self.assertEqual(record['architecture_sha256'], binding.architecture_sha256)
        self.assertTrue(model.lookup(k, runner.uc, m, owner)['ok'])
        # A mutated source dict cannot be republished: the readback no longer matches.
        self.assertEqual(model.publish(k, runner.uc, m, owner, stage)['reason'],
                         'staged_architecture_unreadable')
        # Epoch replacement/last-writer detection on an independent real transfer.
        k2, runner2, _h2, plan2, stage2 = staged_fixture()
        m2, owner2 = plan2['manager'], plan2['owner']
        self.assertTrue(apt_release_3ds.commit_model(k2, runner2.uc, plan2, stage2)['ok'])
        first = model.lookup(k2, runner2.uc, m2, owner2)['binding']
        store = model._debug_store(m2)
        assert store is not None
        self.assertEqual(store.generation, 1)
        again = model.publish(k2, runner2.uc, m2, owner2, stage2)
        self.assertTrue(again['ok'], again)
        self.assertIs(store.bindings[owner2.thread_id], again['binding'])
        self.assertIsNot(again['binding'], first)
        self.assertEqual(again['binding'].epoch, 1)
        self.assertEqual(store.generation, 2)
        store.epochs[owner2.thread_id] = first.epoch
        self.assertEqual(model.lookup(k2, runner2.uc, m2, owner2)['reason'], 'binding_epoch_stale')
        store.generation = model.MAX_PUBLICATIONS
        self.assertEqual(model.publish(k2, runner2.uc, m2, owner2, stage2)['reason'],
                         'generation_exhausted')
        self.assertIs(store.bindings[owner2.thread_id], again['binding'])
        self.assertEqual(len(store.bindings), 1)  # one bounded binding per thread

    def test_rollback_boundary_restores_or_removes_the_binding(self):
        k, runner, _ = fixture()
        m = k.thread_manager
        assert m is not None
        store = model._debug_store(m)
        assert store is not None
        state = model.checkpoint(m)
        store.bindings[99] = object()
        store.epochs[99] = 7
        store.generation += 1
        self.assertTrue(model.rollback(state))
        self.assertIs(model._debug_store(m), store)
        self.assertEqual((store.bindings, store.epochs, store.generation),
                         (state['bindings'], state['epochs'], state['generation']))
        self.assertTrue(model.lookup(k, runner.uc, m, m.primary)['ok'])
        for point in ('release', 'acquire', 'contexts', 'remove_waiter', 'ready_history', 'scheduler'):
            with self.subTest(point=point):
                k2, runner2, pc, plan = transaction_fixture()
                m2 = plan['manager']
                self.assertIsNone(model._debug_store(m2))
                self.assertTrue(request(runner2, pc)['ok'])

                def fault(name, expected=point):
                    if name == expected:
                        raise RuntimeError('injected')

                with mock.patch.object(apt_release_3ds, '_model_checkpoint', side_effect=fault):
                    import apt_release_boot
                    result = apt_release_boot.apply_transition(runner2, runner2.uc)
                self.assertEqual(result['reason'], 'release_transaction_rolled_back', result)
                self.assertTrue(result['restoration_confirmed'])
                self.assertIsNone(model._debug_store(m2))
                self.assertEqual(model.lookup(k2, runner2.uc, m2, plan['owner'])['reason'],
                                 'missing_ready_context_binding')
                self.assertIs(m2.status[plan['owner'].thread_id], 'Running')


if __name__ == '__main__':
    unittest.main()
