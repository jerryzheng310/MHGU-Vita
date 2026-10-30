"""Incomplete notification wait, true main resume, recovery and exclusive boundary."""
import copy
import hashlib
import unittest
from unittest import mock

from unicorn import arm_const as arm
from unicorn.unicorn import UcError

import clock_3ds
import kernel_3ds as kernel
import notification_3ds
import thread_boot
import thread_wait_3ds
import thread_wait_boot
from test_create_thread import fixture


def wait_fixture(**kwargs):
    return fixture(waiting=True, wait_policy='notification-infinite', **kwargs)


def notification_record(k):
    service = k.srv_service()
    assert service is not None and service.notification_registry is not None
    return service.notification_registry.records[16]


class NotificationWaitTests(unittest.TestCase):
    def test_real_block_main_resume_two_stores_and_close_retains_strong_wait(self):
        k, runner, r = wait_fixture()
        manager = k.thread_manager
        assert manager is not None and k.handles is not None and k.thread_state is not None
        self.assertEqual((r['stop_category'], r['pc_at_stop']), ('svc_unhandled', 0x100044))
        self.assertEqual(manager.current_id, 1)
        self.assertEqual(manager.status, {1: 'Running', 2: 'WaitSynchAny'})
        self.assertEqual(k.get_thread_id(kernel.CUR_THREAD_HANDLE)['thread_id'], 1)
        wait = manager.waits[2]
        backing = notification_record(k).semaphore
        self.assertIs(wait.backing, backing)
        self.assertIs(manager.backing_waiters[backing][2], wait)
        self.assertIs(wait.thread, manager.threads[2])
        self.assertFalse(wait.as_record()['result_ready'])
        self.assertIsNone(wait.as_record()['result'])
        self.assertFalse(wait.as_record()['timer_scheduled'])
        self.assertEqual(wait.context_record['architecture']['gpr']['pc'], 0x10021C)
        self.assertEqual(wait.context_record['architecture']['gpr']['r0'], wait.original_handle)
        self.assertEqual(wait.deferred_resume_pc, 0x100220)
        self.assertFalse(any(x['thread_id'] == 2 and x['pc'] >= 0x100220 for x in r['trace_ring_decoded']))
        resumed, = r['threading']['parent_resume_calls']
        self.assertTrue(resumed['all_stores_observed'])
        self.assertTrue(resumed['all_readbacks_match'])
        self.assertFalse(resumed['hle_writes_guest_outputs'])
        self.assertEqual(resumed['caller_call_witness']['thread_id'], 1)
        self.assertEqual([x['matching_store']['pc'] for x in resumed['native_stores']], [0x100114, 0x100040])
        self.assertTrue(all(w['owner_thread_id'] == 1 for w in resumed['store_watches']))
        handle = r['threading']['transitions'][0]['handle']
        for address in (0x102030, 0x102034):
            self.assertEqual(int.from_bytes(runner.uc.mem_read(address, 4), 'little'), handle)
        creation = r['threading']['transitions'][0]
        self.assertEqual(creation['parent_output']['watch']['captures'], [])
        self.assertEqual(creation['parent_output']['watch']['closed_reason'], 'owner_descheduled')
        self.assertTrue(creation['historical_creation_phase'])
        self.assertTrue(creation['parent_saved_context_still_held'])
        self.assertNotEqual(r['threading']['current_cpu_context']['architecture_sha256'], creation['parent_saved_context']['architecture_sha256'])
        blocked, = r['threading']['blocked_wait_evidence']
        self.assertTrue(blocked['saved_blocked_context_unchanged'])
        self.assertTrue(blocked['tls_bytes_unchanged_while_blocked'])
        transition, = r['threading']['wait_transitions']
        self.assertTrue(all(transition['conserved_state_checks'].values()))
        event, = [e for e in r['events'] if e['kind'] == 'notification_wait_block_main_resume']
        self.assertEqual((event['thread_id'], event['executing_thread_id'], event['current_after_thread_id']), (2, 2, 1))
        self.assertFalse(event['wake_child'])
        self.assertEqual(runner.uc.cpr_read(15, 0, 13, 0, 3, 0, False), manager.primary.slot_base)
        self.assertEqual(backing.count, 0)
        self.assertEqual(notification_record(k).queue, ())
        self.assertTrue(k.close_handle(wait.original_handle, 1, 1)['ok'])
        self.assertEqual(backing.guest_refs, 0)
        self.assertIs(wait.backing, backing)
        self.assertTrue(backing.service_owned)
        self.assertEqual(manager.as_record(k)['resource']['current'], 2)
        assert k.thread_id_allocator is not None
        self.assertEqual(k.thread_id_allocator.issued, [1, 2])

    def test_context_poison_preserved_and_backend_failure_does_not_publish_wait(self):
        original_request = thread_wait_boot.request
        for failure in (None, 'restore_fail', 'rollback_fail'):
            patcher = None
            child_before: dict = {}
            def request(runner, uc, pc, raw, mode, size, failure_mode=failure, before_snapshot=child_before):
                nonlocal patcher
                uc.reg_write(arm.UC_ARM_REG_D0, 0x9988776655443322)
                uc.reg_write(arm.UC_ARM_REG_D15, 0x1122334455667788)
                uc.reg_write(arm.UC_ARM_REG_FPSCR, 0x02000000)
                uc.reg_write(arm.UC_ARM_REG_R7, 0xBADCAFE)
                uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0x11223344)
                before_snapshot.update(thread_boot.snapshot(uc))
                original_request(runner, uc, pc, raw, mode, size)
                if failure_mode is not None:
                    restore = uc.context_restore
                    calls = 0
                    def failing(context):
                        nonlocal calls
                        calls += 1
                        if calls == 1 or failure_mode == 'rollback_fail':
                            uc.reg_write(arm.UC_ARM_REG_R12, 0xBAD)
                            raise UcError(7)
                        return restore(context)
                    patcher = mock.patch.object(uc, 'context_restore', side_effect=failing)
                    patcher.start()
            try:
                with mock.patch.object(thread_wait_boot, 'request', side_effect=request):
                    k, runner, r = wait_fixture(poison=True)
            finally:
                if patcher is not None:
                    patcher.stop()
            manager = k.thread_manager
            assert manager is not None and k.handles is not None
            self.assertEqual(k.handles.created, 2)
            self.assertEqual(notification_record(k).semaphore.count, 0)
            self.assertEqual(notification_record(k).semaphore.guest_refs, 1)
            if failure is None:
                wait = manager.waits[2]
                self.assertEqual(wait.context_record['architecture'], child_before)
                self.assertEqual(thread_boot.snapshot(runner.uc)['d0_d15'][0], 0x1234567890ABCDEF)
                self.assertEqual(thread_boot.snapshot(runner.uc)['d0_d15'][15], 0xFEDCBA0987654321)
                self.assertEqual(thread_boot.snapshot(runner.uc)['tpidrurw'], 0xAABBCCDD)
                self.assertEqual(hashlib.sha256(bytes(wait.context)).hexdigest(), wait.context_record['unicorn_context_sha256'])
            else:
                self.assertEqual(manager.waits, {})
                self.assertEqual(manager.backing_waiters, {})
                self.assertEqual(manager.current_id, 2)
                self.assertEqual(manager.status, {1: 'Ready', 2: 'Running'})
                self.assertFalse(r['stop_detail']['wait_published'])
                self.assertFalse(r['stop_detail']['result_ready'])
                self.assertEqual(bytes(runner.uc.mem_read(0x102030, 4)), bytes(4))
                expected = 'thread_wait_context_failed' if failure == 'restore_fail' else 'context_rollback_failed'
                self.assertEqual(r['stop_category'], expected)
                self.assertEqual(r['stop_detail']['restoration_confirmed'], failure == 'restore_fail')
                if failure == 'restore_fail':
                    self.assertEqual(thread_boot.snapshot(runner.uc), child_before)

    def test_rejections_wrong_kind_foreign_closed_timeout_no_ready_and_duplicate(self):
        k, _, _ = fixture(waiting=True)
        manager = k.thread_manager
        assert manager is not None and k.handles is not None
        k.thread_waits = 'notification-infinite'
        sem_handle = next(h for h, obj in k.handles.objects.items() if isinstance(obj, notification_3ds.SemaphoreRef))
        self.assertTrue(thread_wait_3ds.validate(k, sem_handle, 0xFFFFFFFF, 0xFFFFFFFF)['ok'])
        arb = k.handles.allocate('AddressArbiter', 0, 0)
        foreign = k.handles.allocate('SemaphoreRef', 0, 0,
            session=notification_3ds.SemaphoreRef(notification_3ds.NotificationSemaphore(), 0, 0))
        before = (copy.deepcopy(manager.as_record(k)), k.handles.as_record())
        for handle, low, high in ((arb.handle, 0xFFFFFFFF, 0xFFFFFFFF), (foreign.handle, 0xFFFFFFFF, 0xFFFFFFFF),
                                  (0x12345678, 0xFFFFFFFF, 0xFFFFFFFF), (sem_handle, 0, 0),
                                  (sem_handle, 1, 0), (sem_handle, None, 0xFFFFFFFF)):
            self.assertFalse(thread_wait_3ds.validate(k, handle, low, high)['ok'])
            self.assertEqual((manager.as_record(k), k.handles.as_record()), before)
        backing = notification_record(k).semaphore
        backing.count = 1
        self.assertFalse(thread_wait_3ds.validate(k, sem_handle, 0xFFFFFFFF, 0xFFFFFFFF)['ok'])
        backing.count = 0
        manager.status[1] = 'NotReady'
        self.assertFalse(thread_wait_3ds.validate(k, sem_handle, 0xFFFFFFFF, 0xFFFFFFFF)['ok'])
        manager.status[1] = 'Ready'
        saved = manager.contexts.pop(1)
        self.assertFalse(thread_wait_3ds.validate(k, sem_handle, 0xFFFFFFFF, 0xFFFFFFFF)['ok'])
        manager.contexts[1] = saved
        k.close_handle(sem_handle, 0, 0)
        self.assertFalse(thread_wait_3ds.validate(k, sem_handle, 0xFFFFFFFF, 0xFFFFFFFF)['ok'])
        self.assertEqual(manager.waits, {})
        for svc in (0x25, 9, 0x16):
            self.assertIsNone(k.dispatch(svc, 1, 1, {}))
        k, _, _ = wait_fixture()
        manager = k.thread_manager
        assert manager is not None
        wait = manager.waits[2]
        with mock.patch.object(k, 'thread_state', wait.thread), mock.patch.object(manager, 'current_id', 2), mock.patch.dict(manager.status, {2: 'Running'}):
            again = thread_wait_3ds.validate(k, wait.original_handle, 0xFFFFFFFF, 0xFFFFFFFF)
            self.assertEqual(again['reason'], 'duplicate_notification_wait')
        self.assertEqual(len(manager.backing_waiters[wait.backing]), 1)

    def test_infinite_wait_does_not_sample_clock_or_charge_application(self):
        provider = mock.Mock(return_value=12345)
        clock = clock_3ds.MonotonicClock(provider)
        provider.reset_mock()  # epoch construction is outside the wait
        original_request = thread_wait_boot.request
        before: dict = {}
        def request(runner, uc, pc, raw, mode, size):
            k = runner.kernel
            k.clock_state, k.system_clock = clock, 'host-monotonic'
            before['ledger'] = copy.deepcopy(k.resource_limit_state.as_record())
            before['physical'] = copy.deepcopy(k.application_physical_pool.as_record())
            before['handles'] = k.handles.as_record()
            before['semaphore'] = notification_record(k).semaphore.as_record()
            original_request(runner, uc, pc, raw, mode, size)
        with mock.patch.object(thread_wait_boot, 'request', side_effect=request):
            k, _, r = wait_fixture()
        provider.assert_not_called()
        self.assertEqual(clock.total_calls, 0)
        assert k.resource_limit_state is not None and k.application_physical_pool is not None and k.handles is not None
        self.assertEqual(k.resource_limit_state.as_record(), before['ledger'])
        self.assertEqual(k.application_physical_pool.as_record(), before['physical'])
        self.assertEqual(k.handles.as_record(), before['handles'])
        self.assertEqual(notification_record(k).semaphore.as_record(), before['semaphore'])
        self.assertFalse(r['threading']['waits'][0]['timer_scheduled'])

    def test_default_off_and_budget_shared_over_both_context_loads(self):
        k, _, old = fixture(waiting=True)
        self.assertEqual(old['stop_detail']['svc_immediate'], 0x24)
        assert k.thread_manager is not None
        self.assertEqual(k.thread_manager.status, {1: 'Ready', 2: 'Running'})
        self.assertEqual(k.thread_manager.waits, {})
        _, _, limited = wait_fixture(budget=28)
        self.assertEqual(limited['instruction_count'], 28)
        self.assertEqual(limited['stop_category'], 'stopped_budget')
        self.assertEqual(limited['threading']['current_thread_id'], 1)
        self.assertFalse(limited['threading']['waits'][0]['result_ready'])
        self.assertTrue(limited['threading']['blocked_wait_evidence'][0]['saved_blocked_context_unchanged'])
        with self.assertRaises(ValueError):
            kernel.Kernel3DS(thread_waits='notification-infinite')


class ExclusiveBoundaryTests(unittest.TestCase):
    def test_unknown_strex_false_conditional_ldrex_and_fault_never_grant_permission(self):
        for words, category in (((0xE1840F91,), 'exclusive_failclosed'),
                                ((0x01943F9F, 0xE1840F91), 'exclusive_failclosed'),
                                ((0xE3A04000, 0xE1943F9F, 0xE1840F91), 'unmapped_access')):
            k, runner, r = fixture(exclusive_words=words)
            self.assertEqual(r['stop_category'], category)
            assert k.thread_manager is not None
            self.assertFalse(k.thread_manager.exclusive['trusted'])
            self.assertEqual(k.thread_manager.exclusive_events, [])
            if words[0] == 0x01943F9F:
                self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_CPSR) & 0x40000000, 0)  # EQ is false
                self.assertEqual(r['stop_detail']['reason'], 'conditional_or_thumb_exclusive_unsupported')
            self.assertEqual(int.from_bytes(runner.uc.mem_read(0x1FF82200, 4), 'little'), 0x55)

    def test_only_completed_unconditional_native_ldrex_read_or_clrex_permits_strex(self):
        for words, expected_status, expected_word in (((0xE1943F9F, 0xE3A01066, 0xE1840F91), 0, 0x66),
                                                     ((0xF57FF01F, 0xE1840F91), 1, 0x55)):
            k, runner, r = fixture(exclusive_words=words)
            self.assertEqual(r['stop_category'], 'svc_unhandled')
            self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R0), expected_status)
            self.assertEqual(int.from_bytes(runner.uc.mem_read(0x1FF82200, 4), 'little'), expected_word)
            assert k.thread_manager is not None
            event, = k.thread_manager.exclusive_events
            self.assertTrue(event['completed'])
            self.assertFalse(k.thread_manager.exclusive['trusted'])  # STREX consumes permission
            self.assertFalse(k.thread_manager.exclusive['backend_monitor_clear_verified'])
            if event['kind'] == 'ldrex':
                self.assertTrue(event['memory_read_seen'])
                self.assertEqual(event['actual_read_address'], 0x1FF82200)


if __name__ == '__main__':
    unittest.main()
