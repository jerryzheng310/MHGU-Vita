import unittest
from types import SimpleNamespace

from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc

import event_3ds
import event_boot
import kernel_3ds
import resource_3ds
import thread_boot


class FailOnce:
    def __init__(self, uc, reg):
        self.uc, self.reg, self.failed = uc, reg, False

    def __getattr__(self, name):
        return getattr(self.uc, name)

    def reg_write(self, reg, value):
        if reg == self.reg and not self.failed:
            self.failed = True
            raise RuntimeError('injected register failure')
        return self.uc.reg_write(reg, value)


class EventTransactionTests(unittest.TestCase):
    def setUp(self):
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.reg_write(arm.UC_ARM_REG_PC, 0x1000)
        self.uc.reg_write(arm.UC_ARM_REG_R0, 0xdeadbeef)
        self.uc.reg_write(arm.UC_ARM_REG_R1, 0)
        app = resource_3ds.ResourceLimit(0, 0x5000000, 'test')
        self.kernel = SimpleNamespace(event_registry=event_3ds.ApplicationEventRegistry(app),
                                      handles=kernel_3ds.HandleTable(), thread_state=SimpleNamespace(thread_id=1))

    def create(self, uc=None):
        return event_boot.create(self.kernel, uc or self.uc, 0x1000, 'arm', 4, 1)

    def test_success_ignores_poison_r0_and_releases_quota(self):
        result = self.create()
        self.assertTrue(result['ok'], result)
        self.assertEqual(self.uc.reg_read(arm.UC_ARM_REG_R0), 0)
        self.assertEqual(self.uc.reg_read(arm.UC_ARM_REG_R1), 1)
        self.assertEqual(self.uc.reg_read(arm.UC_ARM_REG_PC), 0x1004)
        ref = self.kernel.handles.lookup(1)
        self.assertIsInstance(ref, event_3ds.EventRef)
        self.assertFalse(ref.backing.signaled)
        self.assertEqual(self.kernel.event_registry.as_record()['current'], 1)
        self.kernel.handles.close(1)
        self.assertEqual(self.kernel.event_registry.as_record()['current'], 0)

    def test_refusals_do_not_modify_state(self):
        self.uc.reg_write(arm.UC_ARM_REG_R1, 1)
        before = thread_boot.snapshot(self.uc)
        self.assertEqual(self.create()['reason'], 'unsupported_reset_type')
        self.assertEqual(thread_boot.snapshot(self.uc), before)
        self.uc.reg_write(arm.UC_ARM_REG_R1, 0)
        self.kernel.handles.capacity = 0
        self.assertEqual(self.create()['reason'], 'handle_namespace_full')
        self.kernel.handles.capacity = 256
        self.kernel.event_registry.maximum = 0
        self.assertEqual(self.create()['reason'], 'application_event_full')
        self.assertEqual(self.kernel.handles.open_count, 0)

    def test_each_cpu_write_failure_rolls_back(self):
        for reg in (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_PC):
            with self.subTest(reg=reg):
                before = thread_boot.snapshot(self.uc)
                result = self.create(FailOnce(self.uc, reg))
                self.assertEqual(result['reason'], 'create_failed_rolled_back', result)
                self.assertEqual(thread_boot.snapshot(self.uc), before)
                self.assertEqual(self.kernel.handles.open_count, 0)
                self.assertEqual(self.kernel.event_registry.as_record()['current'], 0)

    def test_publication_failure_rolls_back_handle(self):
        from unittest.mock import patch

        before = thread_boot.snapshot(self.uc)
        with patch.object(self.kernel.event_registry, 'publish', side_effect=RuntimeError('injected publication failure')):
            result = self.create()
        self.assertEqual(result['reason'], 'create_failed_rolled_back')
        self.assertEqual(thread_boot.snapshot(self.uc), before)
        self.assertEqual(self.kernel.handles.as_record()['created'], 0)
        self.assertEqual(self.kernel.handles._next_handle, 1)
        self.assertEqual(self.kernel.event_registry.as_record()['current'], 0)

    def test_failed_restoration_is_terminal(self):
        class FailAlways(FailOnce):
            def reg_write(self, reg, value):
                if reg == self.reg:
                    raise RuntimeError('persistent register failure')
                return self.uc.reg_write(reg, value)

        result = self.create(FailAlways(self.uc, arm.UC_ARM_REG_R1))
        self.assertEqual(result['reason'], 'rollback_failed')
        self.assertFalse(result['restoration_confirmed'])
        self.assertEqual(self.kernel.handles.open_count, 0)

    def test_real_kernel_close_and_internal_alias(self):
        from test_thread_refs import answer, make_kernel

        app = resource_3ds.ResourceLimit(0, 0x5000000, 'test')
        k = make_kernel(sync_events='event-create-oneshot', resource_limit_state=app)
        result = event_boot.create(k, self.uc, 0x1000, 'arm', 4, 1)
        self.assertTrue(result['ok'])
        assert k.handles is not None and k.event_registry is not None
        ref = k.handles.lookup(result['handle'])
        assert isinstance(ref, event_3ds.EventRef) and ref.backing is not None
        backing = ref.backing
        alias = k.handles.allocate('ApplicationEventRef', 0, 0, session=event_3ds.EventRef(backing, 0, 0))
        self.assertEqual(answer(k, 0x23, {'handle': result['handle']})['closed_kind'], 'ApplicationEventRef')
        self.assertEqual(k.event_registry.as_record()['current'], 1)
        self.assertFalse(backing.destroyed)
        self.assertEqual(answer(k, 0x23, {'handle': alias.handle})['closed_kind'], 'ApplicationEventRef')
        self.assertEqual(k.event_registry.as_record()['current'], 0)
        self.assertTrue(backing.destroyed)

    def test_default_profile_does_not_dispatch_svc17(self):
        self.assertIsNone(kernel_3ds.Kernel3DS().dispatch(0x17, 0x1000, 1, {'reset_type': 0}))


class RunnerWiringTests(unittest.TestCase):
    def test_real_hook_profile_on_and_off(self):
        import code_boot
        import cro
        import system_3ds
        from test_code_boot import (
            REAL_EXHEADER_KERNEL_CAPS,
            make_crs,
            make_exheader,
            synth_code,
        )

        code = synth_code(bytes.fromhex('0000a0e3170000ef7f0000ef'))
        exh = bytearray(make_exheader(text=(0x100000, 1, 12), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
        exh[0x20e] = 0x30
        exh = bytes(exh)
        ps = kernel_3ds.ProcessState.from_exheader(exh)
        crs = make_crs([(0x100000, 12, 0), (0x101000, 0x40, 1), (0x102000, 0x160, 2)], bss_size=0x60)
        layout = code_boot.build_layout(code, code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None, ps)
        for policy, stop_pc in (('none', 0x100004), ('event-create-oneshot', 0x100008)):
            with self.subTest(policy=policy):
                k = kernel_3ds.Kernel3DS('minimal-srv-connect', thread_context='kernel-tls', process_state=ps,
                                        sync_events=policy, resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
                                        resource_limits='application-commit',
                                        system_state=system_3ds.select_profile(exh, 'old3ds-exheader'))
                k.allocate_main_thread([])
                result = code_boot.Runner(layout, code, 200, 64, 64, k).run()
                self.assertEqual(result['stop_category'], 'svc_unhandled')
                self.assertEqual(result['pc_at_stop'], stop_pc)
                if policy != 'none':
                    self.assertEqual(result['sync_events']['registry_at_end']['current'], 1)
                    self.assertEqual(result['handled_svcs'][-1]['name'], 'CreateEvent')


if __name__ == '__main__':
    unittest.main()
