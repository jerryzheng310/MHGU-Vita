"""Two actual Unicorn contexts, slot ownership and strict deferred preemption."""
import copy
import struct
import unittest
from unittest import mock

from unicorn import arm_const as arm
from unicorn.unicorn import UcError

import code_boot
import cro
import kernel_3ds as kernel
import notification_3ds
import resource_3ds
import system_3ds
import thread_boot
import watch_boot
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader

WRAPPER = bytes.fromhex('11002de908009de50c409de5080000ef00209de5001082e504d08de204409de41eff2fe1')


def fixture(policy='create-preempt-core0', budget=200, unknown_tls=False, poison=False, failure=None,
            waiting=False, wait_policy='none', exclusive_words=None, three=False, failure_on_second=False,
            before_second_request=None, program_id=0, three_wait=False, mrc_burst=0, child_mrc_burst=0,
            third_stop_svc=0x7F, diagnose_wait_n=False):
    body = bytearray(0x3000)
    words = [0xEE1D6F70, 0xE3A07044, 0xE5867000, 0xE24DD010,
             0xE3A00018, 0xE58D0000, 0xE3E04001, 0xE58D4004,
             0xE59F0058, 0xE59F1058, 0xE59F2058, 0xE59F3058,
             0xEB000032, 0xEF00007F]
    for i, word in enumerate(words):
        struct.pack_into('<I', body, i * 4, word)
    struct.pack_into('<IIII', body, 0x80, 0x102030, 0x100200, 0x102020, 0x102100)
    body[0x100:0x100 + len(WRAPPER)] = WRAPPER
    for i, word in enumerate([0xEE1D4F70, 0xE3A01055, 0xE5841000, 0xE5942000,
                              0xE5943004 if unknown_tls else 0xEF00007F]):
        struct.pack_into('<I', body, 0x200 + i * 4, word)
    if waiting:
        for offset, word in ((0x34, 0xE59F4058), (0x38, 0xE59F0058), (0x3C, 0xE5900000),
                             (0x40, 0xE5840000), (0x44, 0xEF00007F),
                             (0x94, 0x102034), (0x98, 0x102030),
                             (0x210, 0xE59F0028), (0x214, 0xE3E02000), (0x218, 0xE1A03002),
                             (0x21C, 0xEF000024), (0x220, 0xE3A08099), (0x224, 0xEF00007E)):
            struct.pack_into('<I', body, offset, word)
    if three:
        assert waiting
        # Main resumes from child 2's wait, then calls the same native wrapper
        # with a second output location and a separate ARM entry.
        for offset, word in ((0x44, 0xE24DD010), (0x48, 0xE3A00019), (0x4C, 0xE58D0000),
                             (0x50, 0xE3E04001), (0x54, 0xE58D4004),
                             (0x58, 0xE59F0040), (0x5C, 0xE59F1040),
                             (0x60, 0xE59F2040), (0x64, 0xE59F3040),
                             (0x68, 0xEB000024), (0x6C, 0xEF00007F),
                             (0xA0, 0x102038), (0xA4, 0x100280),
                             (0xA8, 0x102020), (0xAC, 0x102120),
                             (0x280, 0xEE1D4F70), (0x284, 0xE3A01066),
                             (0x288, 0xE5841000), (0x28C, 0xEF00007F)):
            struct.pack_into('<I', body, offset, word)
        struct.pack_into('<I', body, 0x28C, 0xEF000000 | third_stop_svc)
        if three_wait:
            for offset, word in ((0x28C, 0xE51F0054), (0x290, 0xE3E02000),
                                 (0x294, 0xE1A03002), (0x298, 0xEF000024)):
                struct.pack_into('<I', body, offset, word)
    if exclusive_words is not None:
        for index, word in enumerate((*exclusive_words, 0xEF00007F)):
            struct.pack_into('<I', body, 0x210 + index * 4, word)
    if mrc_burst:
        struct.pack_into('<I', body, 0, 0xEA0000BE)  # branch to 0x100300
        for i in range(mrc_burst):
            struct.pack_into('<I', body, 0x300 + 4 * i, 0xEE1D6F70)
        offset = 0x300 + 4 * mrc_burst
        struct.pack_into('<I', body, offset, 0xEA000000 | (((4 - offset - 8) // 4) & 0xFFFFFF))
    if child_mrc_burst:
        assert three and child_mrc_burst <= 32
        for entry, target in ((0x200, 0x400), (0x280, 0x500)):
            struct.pack_into('<I', body, entry, 0xEA000000 | (((target - entry - 8) // 4) & 0xFFFFFF))
            for i in range(child_mrc_burst):
                struct.pack_into('<I', body, target + 4 * i, 0xEE1D4F70)
            end = target + 4 * child_mrc_burst
            struct.pack_into('<I', body, end, 0xEA000000 | (((entry + 4 - end - 8) // 4) & 0xFFFFFF))
    exh = bytearray(make_exheader(text=(0x100000, 1, 0x600), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, program_id)
    exh = bytes(exh)
    ps = kernel.ProcessState.from_exheader(exh)
    crs = make_crs([(0x100000, 0x600, 0), (0x101000, 0x40, 1), (0x102000, 0x160, 2)], bss_size=0x60)
    k = kernel.Kernel3DS('minimal-srv-connect', process_state=ps, thread_context='kernel-tls',
        fp_context='kernel-enabled-vfp', resource_limits='application-commit',
        resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture explicit Application'),
        system_state=system_3ds.select_profile(exh, 'old3ds-exheader'), memory_control='application-linear',
        handle_ops='current-thread-duplicate', thread_queries='current-id', threading=policy,
        srv_protocol='app-notifications' if waiting else 'none', thread_waits=wait_policy)
    k.allocate_main_thread([])
    if three and policy != 'create-preempt-core0-page8':
        assert k.thread_manager is not None
        k.thread_manager.implementation_capacity = 8  # internal legacy fixture only
    if waiting:
        service = k.srv_service()
        assert service is not None and service.notification_registry is not None and k.handles is not None
        process = service.notification_registry.records[16]
        process.notification_enabled = True  # unit fixture precondition; actual run uses original cmd2
        ref = notification_3ds.SemaphoreRef(process.semaphore, 0, 0)
        k.handles.allocate('SemaphoreRef', 0, 0, session=ref)
        struct.pack_into('<I', body, 0x240, ref.handle)
    layout = code_boot.build_layout(bytes(body), code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None, ps)
    runner = code_boot.Runner(layout, bytes(body), budget, 128, 128, k,
                              cpu='arm11mpcore', fp_context='kernel-enabled-vfp')
    runner.diagnose_wait_n = diagnose_wait_n
    original_request = thread_boot.request
    restore_patch = None
    requests = 0

    def request(r, uc, pc, raw, mode, size):
        nonlocal restore_patch, requests
        requests += 1
        if requests == 2 and before_second_request is not None:
            before_second_request(r, uc)
        if poison:
            uc.reg_write(arm.UC_ARM_REG_D0, 0x1234567890ABCDEF)
            uc.reg_write(arm.UC_ARM_REG_D15, 0xFEDCBA0987654321)
            uc.reg_write(arm.UC_ARM_REG_FPSCR, 0x01000000)
            uc.reg_write(arm.UC_ARM_REG_CPSR, 0xA00000D0)
            uc.reg_write(arm.UC_ARM_REG_R12, 0xDEADBEEF)
            uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xAABBCCDD)
        original_request(r, uc, pc, raw, mode, size)
        if failure_on_second and requests != 2:
            return
        if failure == 'prepare_save_fail':
            original_save = uc.context_save
            saves = 0
            def save():
                nonlocal saves
                saves += 1
                if saves == 3:
                    raise UcError(7)
                return original_save()
            restore_patch = mock.patch.object(uc, 'context_save', side_effect=save)
            restore_patch.start()
        elif failure:
            original_restore = uc.context_restore
            calls = 0
            def restore(context):
                nonlocal calls
                calls += 1
                if calls == 2 or (calls >= 3 and failure == 'rollback_fail'):
                    uc.reg_write(arm.UC_ARM_REG_R12, 0xBAD)
                    raise UcError(7)
                return original_restore(context)
            restore_patch = mock.patch.object(uc, 'context_restore', side_effect=restore)
            restore_patch.start()

    try:
        with mock.patch.object(thread_boot, 'request', side_effect=request):
            result = runner.run()
    finally:
        if restore_patch is not None:
            restore_patch.stop()
    return k, runner, result


class CreateThreadNativeTests(unittest.TestCase):
    def test_real_preemption_entry_tls_owner_and_parent_return_not_stored(self):
        k, runner, r = fixture()
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['pc_at_stop'], 0x100210)
        manager = k.thread_manager
        assert manager is not None and k.thread_state is not None and k.handles is not None
        self.assertEqual(k.thread_state.thread_id, 2)
        self.assertEqual(manager.status, {1: 'Ready', 2: 'Running'})
        self.assertEqual(manager.priorities, {1: 48, 2: 24})
        self.assertEqual(manager.primary.slot_base, 0x1FF82000)
        self.assertEqual(k.thread_state.slot_base, 0x1FF82200)
        self.assertEqual(bytes(runner.uc.mem_read(0x102030, 4)), bytes(4))
        self.assertEqual(r['threading']['resource']['current'], 2)
        transition, = r['threading']['transitions']
        handle = transition['handle']
        ref = k.handles.lookup(handle)
        assert isinstance(ref, kernel.ThreadRef)
        self.assertIs(ref.backing, k.thread_state)
        self.assertEqual(transition['parent_return_status'], 'ParentReturnStaged')
        self.assertEqual(transition['parent_output']['status'], 'NativeOutStorePending')
        self.assertEqual(transition['parent_output']['watch']['closed_reason'], 'owner_descheduled')
        self.assertFalse(transition['parent_output']['watch']['captures'])
        self.assertEqual(transition['parent_saved_context']['architecture']['gpr']['pc'], 0x100110)
        self.assertEqual(transition['parent_saved_context']['architecture']['gpr']['r1'], handle)
        self.assertTrue(transition['parent_saved_context_still_held'])
        self.assertTrue(all(transition['conserved_state_checks'].values()))
        self.assertTrue(transition['primary_tls_bytes_unchanged_by_creation'])
        self.assertEqual(runner.uc.reg_read(arm.UC_ARM_REG_R2), 0x55)
        self.assertEqual(int.from_bytes(runner.uc.mem_read(manager.primary.slot_base, 4), 'little'), 0x44)
        self.assertEqual(int.from_bytes(runner.uc.mem_read(k.thread_state.slot_base, 4), 'little'), 0x55)
        self.assertEqual(manager.primary.initialized[:4], b'\1' * 4)
        self.assertEqual(k.thread_state.initialized[:4], b'\1' * 4)
        self.assertEqual(sum(k.thread_state.initialized), 4)
        self.assertEqual(sum(k.thread_state.kernel_written), 0)
        writes = r['threading']['native_tls_write_samples']
        self.assertEqual(writes[2][0]['address'], k.thread_state.slot_base)
        self.assertEqual(writes[2][0]['value'], 0x55)
        self.assertEqual(writes[2][0]['thread_id'], 2)
        self.assertTrue(all(len(samples) <= 16 for samples in writes.values()))
        self.assertTrue(all('thread_id' in event for event in r['events']))
        self.assertTrue(all(w['owner_thread_id'] == 1 for w in runner.config_read_watches))
        self.assertEqual([e['thread_id'] for e in r['threading']['entries_observed']], [2])
        self.assertTrue(any(e['thread_id'] == 2 and e['value_matches_tls_base'] for e in r['threading']['native_mrc_observations']))
        self.assertTrue(runner._guest_byte_readable(manager.primary.slot_base)[0])
        self.assertFalse(runner._guest_byte_readable(k.thread_state.slot_base + 4)[0])

    def test_full_context_poison_isolation_and_restore(self):
        k, runner, r = fixture(poison=True)
        assert k.thread_manager is not None
        transition = r['threading']['transitions'][0]
        initial = transition['child_initial_context']['architecture']
        self.assertEqual(initial['d0_d15'], [0] * 16)
        self.assertEqual(initial['fpscr'], 0x03C00000)
        self.assertEqual(initial['gpr']['cpsr'], 0x10)
        self.assertEqual(initial['gpr']['r12'], 0)
        self.assertEqual(initial['tpidrurw'], 0)
        runner.uc.context_restore(k.thread_manager.contexts[1])
        restored = thread_boot.snapshot(runner.uc)
        self.assertEqual(restored, transition['parent_saved_context']['architecture'])
        self.assertEqual(restored['d0_d15'][0], 0x1234567890ABCDEF)
        self.assertEqual(restored['d0_d15'][15], 0xFEDCBA0987654321)
        self.assertEqual(restored['gpr']['r12'], 0xDEADBEEF)
        self.assertEqual(restored['gpr']['cpsr'], 0xA00000D0)
        self.assertEqual(restored['tpidruro'], k.thread_manager.primary.slot_base)
        self.assertEqual(restored['tpidrurw'], 0xAABBCCDD)

    def test_child_unknown_tls_default_off_and_global_budget(self):
        k, _, r = fixture(unknown_tls=True)
        self.assertEqual(r['stop_category'], 'tls_uninitialized_read')
        self.assertEqual(r['stop_detail']['addr'], 0x1FF82204)
        assert k.thread_state is not None
        self.assertEqual(k.thread_state.thread_id, 2)
        k, _, old = fixture(policy='none')
        self.assertEqual(old['stop_detail']['svc_immediate'], 8)
        self.assertIsNone(old['threading'])
        assert k.thread_id_allocator is not None
        self.assertEqual(k.thread_id_allocator.issued, [1])
        _, _, limited = fixture(budget=20)
        self.assertEqual(limited['instruction_count'], 20)
        self.assertEqual(limited['stop_category'], 'stopped_budget')
        self.assertEqual(limited['threading']['current_thread_id'], 2)
        self.assertTrue(limited['threading']['entries_observed'])

    def test_backend_failure_cleans_transaction_and_rollback_failure_is_honest(self):
        for failure, reason in (('prepare_save_fail', 'thread_context_prepare_failed'),
                                ('prepare_fail', 'thread_context_prepare_failed'), ('rollback_fail', 'context_rollback_failed')):
            with self.subTest(failure=failure):
                k, runner, r = fixture(failure=failure)
                self.assertEqual(r['stop_category'], reason)
                assert k.thread_manager is not None and k.handles is not None and k.thread_id_allocator is not None
                self.assertEqual(k.thread_id_allocator.issued, [1])
                self.assertEqual(k.handles.created, 0)
                self.assertEqual(k.handles._next_handle, 1)
                self.assertEqual(len(k.thread_manager.threads), 1)
                self.assertEqual(k.thread_manager.current_id, 1)
                self.assertEqual(r['stop_detail']['restoration_confirmed'], failure != 'rollback_fail')
                self.assertEqual(r['stop_detail']['terminal_mismatch'], failure == 'rollback_fail')
                self.assertNotEqual(runner.uc.reg_read(arm.UC_ARM_REG_PC), 0x100110)


class RegistryAndValidationTests(unittest.TestCase):
    def test_owned_aliases_pseudo_close_survives_foreign_identity_rejected(self):
        k, _, r = fixture()
        manager = k.thread_manager
        assert manager is not None and k.handles is not None and k.thread_state is not None
        mainref = kernel.ThreadRef(manager.primary, 0, 1, 1)
        main = k.handles.allocate('ThreadRef', 1, 1, session=mainref)
        child_handle = r['threading']['transitions'][0]['handle']
        self.assertEqual(k.get_thread_id(main.handle)['thread_id'], 1)
        self.assertEqual(k.get_thread_id(child_handle)['thread_id'], 2)
        self.assertEqual(k.get_thread_id(kernel.CUR_THREAD_HANDLE)['thread_id'], 2)
        for h in (main.handle, child_handle):
            self.assertTrue(k.close_handle(h, 1, 1)['ok'])
        self.assertEqual(len(manager.threads), 2)
        self.assertEqual(k.get_thread_id(kernel.CUR_THREAD_HANDLE)['thread_id'], 2)
        fake = kernel.ThreadState(k.thread_state.slot_base, 2, 1)
        foreign = k.handles.allocate('ThreadRef', 1, 1, session=kernel.ThreadRef(fake, 0, 1, 1))
        self.assertFalse(k.get_thread_id(foreign.handle)['ok'])
        self.assertFalse(k.close_handle(foreign.handle, 1, 1)['ok'])

    def test_validation_failures_leave_registry_handle_tls_allocator_unchanged(self):
        k, _, _ = fixture(policy='none')
        # Reuse its actual mappings/context; explicitly seed the limited registry.
        import threading_3ds
        assert k.thread_state is not None
        k.thread_manager = threading_3ds.ThreadManager(k.thread_state, 48)
        k.threading = 'create-preempt-core0'
        assert k.handles is not None and k.thread_id_allocator is not None
        manager = k.thread_manager
        valid = {'priority': 24, 'entry': 0x100200, 'arg': 0x102020, 'stack': 0x102100, 'processor': 0xFFFFFFFE}
        before = (copy.deepcopy(manager.as_record(k)), k.handles.as_record(), k.thread_id_allocator.as_record())
        for overrides in ({'priority': 23}, {'priority': 48}, {'processor': 1}, {'processor': 0xFFFFFFFF},
                          {'entry': 0x100201}, {'entry': 0x102000}, {'stack': 3}, {'stack': 0x101008}):
            with self.subTest(overrides=overrides):
                self.assertFalse(manager.validate(k, {**valid, **overrides})['ok'])
                self.assertEqual((manager.as_record(k), k.handles.as_record(), k.thread_id_allocator.as_record()), before)
        k.handles.capacity = 0
        self.assertFalse(manager.validate(k, valid)['ok'])
        k.handles.capacity = 256
        manager.implementation_capacity = 1
        self.assertFalse(manager.validate(k, valid)['ok'])
        manager.implementation_capacity = 2
        manager.system_maximum = 1
        self.assertFalse(manager.validate(k, valid)['ok'])
        self.assertEqual(sum(manager.primary.initialized), 4)

    def test_watch_owner_isolation_at_same_pc_and_value(self):
        scope = watch_boot.Scope()
        scope.owner_thread_id = 1
        watch = {'captures': []}
        scope.bind(watch, 1)
        scope.owner_thread_id = 2
        scope.step(0, 900)
        self.assertFalse(watch['closed'])
        self.assertFalse(scope.eligible(watch, None, 0, 4))
        self.assertEqual(watch['total_accesses'], 0)
        scope.owner_thread_id = 1
        self.assertTrue(scope.eligible(watch, None, 0, 4))


if __name__ == '__main__':
    unittest.main()
