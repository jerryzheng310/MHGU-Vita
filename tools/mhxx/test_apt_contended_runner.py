"""Real Runner, guest SVC and native parent store across two creation epochs."""
import hashlib
import json
import struct
import unittest
from unittest import mock

import apt_contended_boot
import apt_mutex_3ds
import code_boot
import event_3ds
import kernel_3ds
import test_create_thread
import thread_boot
import watch_boot
from test_apt_lock import acquire_ref, apt_session, lock_backing
from test_service_handles import EXHEADER
from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcError


class ContendedRunnerTests(unittest.TestCase):
    def _contended_fixture(self, captured, budget=None):
        real_kernel = kernel_3ds.Kernel3DS
        real_runner = code_boot.Runner

        class AptKernel(real_kernel):
            def __init__(self, *args, **kw):
                kw.update(process_state=kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes()),
                          service_handles='apt-a', apt_lock='get-lock-attr0',
                          sync_objects='mutex-create-unlocked', mutex_waits='apt-unlocked-and-contended',
                          apt_init='application-first', sync_events='event-create-oneshot',
                          system_clock='host-monotonic')
                super().__init__(*args, **kw)

        class Runner(real_runner):
            def __init__(self, layout, code, *args, **kw):
                body = bytearray(code)
                struct.pack_into('<I', body, 0x48, 0xE3A0002F)  # third priority 47
                super().__init__(layout, bytes(body), *args, **kw)

        def setup(runner, uc):
            k = runner.kernel
            backend = k.service_registry['APT:A'].transport.server_backend
            backend.application.initialize(0x300, 0, 0x4000000000001)
            event = event_3ds.ApplicationEventBacking(k.event_registry, 1)
            event.guest_refs = 1
            k.event_registry.publish(event)
            k.handles.allocate('ApplicationEventRef', 0, 0, session=event_3ds.EventRef(event, 0, 0))
            handle = acquire_ref(k, apt_session(k))[1]['handle']
            plan = apt_mutex_3ds.prepare(k, handle, 0xffffffff, 0xffffffff)
            self.assertTrue(plan['ok'])
            apt_mutex_3ds.publish(plan)
            uc.mem_write(0x100240, struct.pack('<I', handle))
            captured.update(handle=handle, old_wait=k.thread_manager.waits[2],
                            old_context=bytes(k.thread_manager.contexts[2]),
                            old_tls=bytes(uc.mem_read(k.thread_manager.threads[2].slot_base, 512)))

        with (mock.patch.object(test_create_thread.kernel, 'Kernel3DS', AptKernel),
              mock.patch.object(code_boot, 'Runner', Runner)):
            if budget is None:
                return test_create_thread.fixture(
                    policy='create-preempt-core0-page8', waiting=True,
                    wait_policy='notification-infinite', three=True, three_wait=True,
                    before_second_request=setup, program_id=0x4000000000001)
            return test_create_thread.fixture(
                policy='create-preempt-core0-page8', waiting=True,
                wait_policy='notification-infinite', three=True, three_wait=True,
                budget=budget, before_second_request=setup, program_id=0x4000000000001)

    def test_guest_wait_deferred_resume_and_native_store(self):
        captured = {}
        k, runner, report = self._contended_fixture(captured)
        m = k.thread_manager
        assert m is not None
        self.assertEqual(report['stop_category'], 'svc_unhandled')
        self.assertEqual(m.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
        self.assertIs(m.waits[2], captured['old_wait'])
        self.assertEqual(m.waits[2].backing.count, 0)
        self.assertEqual(bytes(m.contexts[2]), captured['old_context'])
        self.assertEqual(bytes(runner.uc.mem_read(m.threads[2].slot_base, 512)), captured['old_tls'])
        b = lock_backing(k)
        self.assertEqual((m.priorities[1], b.priority, b.recursion), (47, 47, 1))
        self.assertIs(b.holding_owner, m.primary)
        self.assertIs(b.waiters[0], m.threads[3])
        wait = m.waits[3]
        self.assertEqual((wait.trap_pc, wait.context_record['architecture']['gpr']['r0']),
                         (0x100298, captured['handle']))
        self.assertFalse(wait.result_ready)
        first, second = m.transitions
        decision = m.mutex_reschedules[-1]
        expected = decision['expected_parent_architecture']
        actual = decision['actual_parent_architecture']
        self.assertIsNot(actual, expected)
        self.assertIsNot(expected, second['parent_saved_context']['architecture'])
        self.assertEqual(actual, expected)
        self.assertTrue(decision['parent_architecture_equal'])
        self.assertEqual(expected, second['parent_saved_context']['architecture'])
        self.assertNotEqual(expected, first['parent_saved_context']['architecture'])
        pre, post, checks = (decision['boundary_pre'], decision['boundary_post'], decision['boundary_checks'])
        self.assertEqual(pre['phase'], 'pre_commit_child_trap_saved')
        self.assertEqual(post['phase'], 'post_commit_owner_loaded_before_guest')
        self.assertEqual(pre['stable'], post['stable'])
        self.assertTrue(checks['stable_fields_equal'])
        self.assertTrue(checks['scheduler_exact_supported_delta'])
        self.assertTrue(checks['preconditions'])
        self.assertTrue(all(checks['stable_components'].values()))
        self.assertEqual((pre['scheduler']['current_id'], post['scheduler']['current_id']), (3, 1))
        self.assertEqual((pre['scheduler']['priorities'][1], post['scheduler']['priorities'][1]), (48, 47))
        self.assertEqual((pre['scheduler']['mutex_waiter_ids'], post['scheduler']['mutex_waiter_ids']), ([], [3]))
        self.assertEqual((pre['scheduler']['mutex_priority'], post['scheduler']['mutex_priority']), (48, 47))
        stable = pre['stable']
        self.assertEqual(stable['event_registry']['current'], 1)
        self.assertEqual(stable['apt_application']['active_slot'], 'Application')
        self.assertTrue(stable['apt_application']['parameter_event']['signaled'])
        self.assertFalse(stable['apt_application']['notification_event']['signaled'])
        self.assertIsNotNone(stable['apt_application']['pending'])
        self.assertIsNotNone(stable['sm_registry'])
        self.assertEqual(stable['sm_registry']['records'][0]['notification_semaphore']['count'], 0)
        assert k.handles is not None
        self.assertEqual(stable['handles']['open'], k.handles.open_count)
        for key in ('app_commit', 'physical_used', 'vma_sha256', 'clock_calls',
                    'resource_backing_sha256', 'physical_pool_sha256', 'mutex_registry_sha256'):
            self.assertIsNotNone(stable['conserved'][key], key)
        peer = stable['blocked_peers']['2']
        self.assertEqual(peer['context_sha256'], hashlib.sha256(captured['old_context']).hexdigest())
        self.assertEqual(peer['tls_opaque_sha256'], hashlib.sha256(captured['old_tls']).hexdigest())
        self.assertEqual(peer['guest_known_mask_hex'], bytes(m.threads[2].initialized).hex())
        self.assertEqual(peer['kernel_known_mask_hex'], bytes(m.threads[2].kernel_written).hex())
        self.assertFalse(peer['wait']['result_ready'])
        self.assertEqual(second['parent_saved_context']['architecture']['gpr']['pc'], 0x100110)
        self.assertEqual(int.from_bytes(runner.uc.mem_read(0x102038, 4), 'little'), second['handle'])
        call = m.resume_calls[-1]
        self.assertEqual(call['expected_handle'], second['handle'])
        capture, = call['store_watches'][0]['captures']
        self.assertEqual((capture['pc'], capture['instruction_bytes'], call['store_watches'][0]['owner_thread_id'],
                          capture['value'], capture['matches_expected']),
                         (0x100114, '001082e5', 1, second['handle'], True))
        self.assertTrue(call['store_readbacks'][0]['matches_handle'])
        self.assertEqual(len(report['threading']['blocked_wait_evidence']), 2)
        json.dumps(report)

    def test_boundary_observer_failure_before_commit_is_read_only(self):
        captured = {}
        real_snapshot = apt_contended_boot.boundary_snapshot

        def fail_pre(runner, uc, plan, phase):
            self.assertEqual(phase, 'pre_commit_child_trap_saved')
            captured['architecture'] = thread_boot.snapshot(uc)
            captured['plan'] = plan
            ts = plan['waiter']
            captured['child_tls'] = bytes(uc.mem_read(ts.slot_base, ts.slot_size))
            captured['child_masks'] = (bytes(ts.initialized), bytes(ts.kernel_written))
            captured['exclusive'] = dict(plan['manager'].exclusive)
            captured['exclusive_generation'] = plan['manager'].exclusive_generation
            captured['state'] = real_snapshot(runner, uc, plan, phase)
            raise RuntimeError('injected pre observation failure')

        with mock.patch.object(apt_contended_boot, 'boundary_snapshot', side_effect=fail_pre):
            k, runner, report = self._contended_fixture(captured)
        m = k.thread_manager
        assert m is not None and k.thread_state is not None
        self.assertEqual(report['stop_category'], 'contended_precommit_observation_failed')
        self.assertFalse(report['stop_detail']['transaction_committed'])
        self.assertEqual(thread_boot.snapshot(runner.uc), captured['architecture'])
        self.assertEqual(real_snapshot(runner, runner.uc, captured['plan'], 'pre_commit_child_trap_saved'),
                         captured['state'])
        ts = m.threads[3]
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base, ts.slot_size)), captured['child_tls'])
        self.assertEqual((bytes(ts.initialized), bytes(ts.kernel_written)), captured['child_masks'])
        self.assertEqual((m.current_id, k.thread_state.thread_id), (3, 3))
        self.assertEqual(m.status[3], 'Running')
        self.assertEqual(m.exclusive, captured['exclusive'])
        self.assertEqual(m.exclusive_generation, captured['exclusive_generation'])
        self.assertEqual(sorted(m.waits), [2])
        self.assertIs(m.waits[2], captured['old_wait'])
        self.assertEqual((m.priorities[1], lock_backing(k).priority, lock_backing(k).waiters), (48, 48, ()))
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R0), captured['handle'])
        self.assertFalse(report['stop_detail']['result_ready'])
        self.assertEqual(captured['state']['stable']['blocked_peers']['2']['tls_opaque_sha256'],
                         hashlib.sha256(captured['old_tls']).hexdigest())

    def test_boundary_observer_failure_after_commit_is_honest(self):
        captured = {}
        real_snapshot = apt_contended_boot.boundary_snapshot

        def fail_post(runner, uc, plan, phase):
            if phase == 'post_commit_owner_loaded_before_guest':
                captured['post_architecture'] = thread_boot.snapshot(uc)
                captured['post_state'] = real_snapshot(runner, uc, plan, phase)
                raise RuntimeError('injected post observation failure')
            return real_snapshot(runner, uc, plan, phase)

        with mock.patch.object(apt_contended_boot, 'boundary_snapshot', side_effect=fail_post):
            k, runner, report = self._contended_fixture(captured)
        m = k.thread_manager
        assert m is not None and k.thread_state is not None
        detail = report['stop_detail']
        self.assertEqual(report['stop_category'], 'contended_postcommit_observation_failed')
        self.assertTrue(detail['transaction_committed'])
        self.assertTrue(detail['owner_context_loaded'])
        self.assertTrue(detail['child_wait_published'])
        self.assertNotIn('restoration_confirmed', detail)
        self.assertFalse(detail['result_ready'])
        self.assertEqual(thread_boot.snapshot(runner.uc), captured['post_architecture'])
        self.assertEqual(captured['post_architecture'], m.transitions[1]['parent_saved_context']['architecture'])
        self.assertEqual((m.current_id, k.thread_state.thread_id), (1, 1))
        self.assertEqual(m.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
        self.assertEqual(sorted(m.waits), [2, 3])
        self.assertIs(m.waits[2], captured['old_wait'])
        self.assertFalse(m.waits[3].result_ready)
        self.assertEqual((m.priorities[1], lock_backing(k).priority), (47, 47))
        self.assertEqual(lock_backing(k).waiters, (m.threads[3],))
        self.assertFalse(m.exclusive['trusted'])
        self.assertEqual(captured['post_state']['scheduler']['current_id'], 1)
        self.assertEqual(m.mutex_reschedules[-1]['boundary_pre']['stable'], captured['post_state']['stable'])

    def test_budget_shared_across_contended_contexts(self):
        captured = {}
        k, _runner, report = self._contended_fixture(captured, budget=58)
        m = k.thread_manager
        assert m is not None
        # The budget is a single global count across every context load, never
        # re-derived per emu_start: the run stops exactly at the budget.
        self.assertEqual(report['instruction_count'], 58)
        self.assertEqual(report['budget'], 58)
        self.assertEqual(report['stop_category'], 'stopped_budget')
        self.assertEqual(report['threading']['current_thread_id'], 1)
        # The count spans real context transactions: both creations and the APT
        # contended wait already committed, so child3 is blocked on the mutex.
        self.assertEqual(m.status, {1: 'Running', 2: 'WaitSynchAny', 3: 'WaitSynchAny'})
        self.assertEqual(sorted(m.waits), [2, 3])
        self.assertEqual(len(m.transitions), 2)
        self.assertEqual(m.waits[3].trap_pc, 0x100298)

    def test_context_restore_failure_rolls_back_child_and_model(self):
        for failure, expected_category, confirmed in (('restore_fail', 'contended_context_failed', True),
                                                       ('rollback_fail', 'contended_context_rollback_failed', False)):
            with self.subTest(failure=failure):
                captured = {}
                original_request = apt_contended_boot.request
                patcher = None

                def contended_request(r, uc, pc, raw, mode, size, _failure=failure, _orig=original_request):
                    nonlocal patcher
                    result = _orig(r, uc, pc, raw, mode, size)
                    if r.pending_apt_contention is not None:
                        restore = uc.context_restore
                        calls = 0

                        def failing(context, _failure=_failure):
                            nonlocal calls
                            calls += 1
                            if _failure == 'restore_fail' and calls == 1:
                                restore(context)  # first call really restores owner, then fails
                                raise UcError(7)
                            if _failure == 'rollback_fail' or calls == 1:
                                uc.reg_write(arm.UC_ARM_REG_R12, 0xBAD)
                                raise UcError(7)  # every restore fails; rollback unconfirmed
                            return restore(context)  # restore_fail: child rollback succeeds

                        patcher = mock.patch.object(uc, 'context_restore', side_effect=failing)
                        patcher.start()
                    return result

                try:
                    with mock.patch.object(apt_contended_boot, 'request', side_effect=contended_request):
                        k, _runner, report = self._contended_fixture(captured)
                finally:
                    if patcher is not None:
                        patcher.stop()
                m = k.thread_manager
                assert m is not None
                b = lock_backing(k)
                self.assertEqual(report['stop_category'], expected_category)
                self.assertEqual(report['stop_detail']['restoration_confirmed'], confirmed)
                # The failed transaction never published a waiter: child3's wait is absent,
                # the mutex is unchanged, owner priority is unchanged, and child2's original
                # blocked sem is intact. No fake guest result is produced.
                self.assertEqual(sorted(m.waits), [2])
                self.assertIs(m.waits[2], captured['old_wait'])
                self.assertFalse(m.waits[2].as_record()['result_ready'])
                self.assertEqual(b.waiters, ())
                self.assertEqual((b.priority, b.recursion), (48, 1))  # pre-transaction owner priority
                self.assertIs(b.holding_owner, m.primary)
                self.assertEqual(m.priorities[1], 48)  # owner priority unchanged from pre-transaction
                if failure == 'restore_fail':
                    # The child CPU and model were both rolled back and confirmed.
                    self.assertIs(k.thread_state, m.threads[3])
                    self.assertEqual(m.current_id, 3)
                    self.assertEqual(m.status[3], 'Running')
                else:
                    # Rollback failed: the model is restored but the CPU cannot be
                    # attested, so no CPU-restoration claim is made; the stop is
                    # terminal and restoration_confirmed is already asserted false.
                    self.assertEqual(report['stop_detail']['terminal'], True)

    def test_owner_isolation_same_pc_value_in_contended_runner(self):
        captured = {}
        k, _runner, _report = self._contended_fixture(captured)
        m = k.thread_manager
        assert m is not None
        second = m.transitions[1]
        real_watch = m.resume_calls[-1]['store_watches'][0]
        # Real evidence taken from the accepted contended fixture's second-epoch
        # store watch; the historical captured watch itself is left untouched.
        expected_pc = real_watch['expected_pc']
        instruction_bytes = real_watch['expected_instruction_bytes']
        owner = real_watch['owner_thread_id']
        address = real_watch['address']
        handle = real_watch['expected_value']
        self.assertEqual((owner, expected_pc, instruction_bytes), (1, 0x100114, '001082e5'))
        self.assertEqual(handle, second['handle'])
        self.assertGreater(address, 0)

        # Fresh independent Scope + a new watch bound with that real evidence.
        scope = watch_boot.Scope()
        scope.owner_thread_id = owner
        watch = {'address': address, 'expected_value': handle, 'captures': []}
        scope.bind(watch, 0, (expected_pc, bytes.fromhex(instruction_bytes)),
                   key=('owner-isolation fixture', address))
        self.assertEqual(watch['owner_thread_id'], owner)
        self.assertEqual(watch['expected_pc'], expected_pc)
        self.assertEqual(watch['expected_instruction_bytes'], instruction_bytes)
        self.assertTrue(watch['writer_verified'])

        # Runner adapter exposing only the fields the production capture path reads.
        class _Adapter:
            def __init__(self, sc):
                self.watch_scope = sc
                self._query_by_watch = {}

        adapter = _Adapter(scope)

        # Synthetic UC mapping the real instruction bytes at the real PC and the real
        # store target. This is a fixture-local execution of the real guest STR, not
        # original-game behavior: no game file is read or modified.
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x4000)
        uc.mem_write(expected_pc, bytes.fromhex(instruction_bytes))
        counter = {'n': 0}
        writes = []

        def on_code(uc_, addr, size, ud):
            counter['n'] += 1
            scope.step(addr, counter['n'])

        def on_write(uc_, access, addr, size, value, ud):
            writes.append((uc_.reg_read(arm.UC_ARM_REG_PC),
                           uc_.mem_read(uc_.reg_read(arm.UC_ARM_REG_PC), 4).hex(),
                           addr, value, size))
            watch_boot.capture_stores(adapter, uc_, addr, size, value, 'fixture-synthetic')

        uc.hook_add(UC_HOOK_CODE, on_code)
        uc.hook_add(UC_HOOK_MEM_WRITE, on_write)

        def run_str(owner_id):
            scope.owner_thread_id = owner_id
            uc.reg_write(arm.UC_ARM_REG_R1, handle)
            uc.reg_write(arm.UC_ARM_REG_R2, address)
            uc.emu_start(expected_pc, expected_pc + 4, 0, 1)

        # First real native write by owner3 (child3): the same guest address is really
        # written with the same handle value at the same PC/bytes, yet the owner1 watch
        # captures nothing and records no PC rejection (the miss is an owner miss).
        self.assertEqual(int.from_bytes(uc.mem_read(address, 4), 'little'), 0)
        run_str(3)
        self.assertEqual(int.from_bytes(uc.mem_read(address, 4), 'little'), handle)
        write_pc, write_bytes, write_addr, write_value, write_size = writes[0]
        self.assertEqual((write_pc, write_bytes, write_addr, write_value, write_size),
                         (expected_pc, instruction_bytes, address, handle, 4))
        self.assertEqual(watch['captures'], [])
        self.assertEqual(watch['rejected_pc_accesses'], 0)
        self.assertFalse(watch['closed'])

        # Second identical real guest STR by owner1: the production capture path records
        # exactly one verified capture that really matches the real evidence.
        run_str(1)
        self.assertEqual(int.from_bytes(uc.mem_read(address, 4), 'little'), handle)
        self.assertEqual(writes[1], (expected_pc, instruction_bytes, address, handle, 4))
        capture, = watch['captures']
        self.assertEqual(capture['pc'], expected_pc)
        self.assertEqual(capture['instruction_bytes'], instruction_bytes)
        self.assertEqual(capture['addr'], address)
        self.assertEqual(capture['value'], handle)
        self.assertEqual(capture['size'], 4)
        self.assertTrue(capture['matches_expected'])
        self.assertTrue(capture['writer_verified'])
        self.assertEqual(watch['owner_thread_id'], owner)
        self.assertEqual(watch['closed_reason'], 'verified_access_observed')


if __name__ == '__main__':
    unittest.main()
