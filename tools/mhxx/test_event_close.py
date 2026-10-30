"""Production event-close transaction on real Unicorn and real handle tables."""
import unittest
from unittest import mock

from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc

import event_3ds
import event_boot
import resource_3ds
import thread_boot
from test_thread_refs import make_kernel


class EventCloseTests(unittest.TestCase):
    def setUp(self):
        self.k = make_kernel(sync_events='event-create-oneshot',
                             resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'))
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.reg_write(arm.UC_ARM_REG_PC, 0x1000)
        self.uc.reg_write(arm.UC_ARM_REG_R1, 0)
        result = event_boot.create(self.k, self.uc, 0x1000, 'arm', 4, 1)
        self.assertTrue(result['ok'], result)
        self.handle = result['handle']
        self.uc.reg_write(arm.UC_ARM_REG_R0, self.handle)
        self.uc.reg_write(arm.UC_ARM_REG_PC, 0x2000)
        assert self.k.handles is not None and self.k.event_registry is not None
        self.handles, self.registry = self.k.handles, self.k.event_registry
        ref = self.handles.lookup(self.handle)
        assert isinstance(ref, event_3ds.EventRef) and ref.backing is not None
        self.ref, self.backing = ref, ref.backing

    def close(self):
        return event_boot.close(self.k, self.uc, 0x2000, 'arm', 4)

    def state(self):
        return (thread_boot.snapshot(self.uc), self.handles.as_record(), self.registry.as_record(),
                dict(vars(self.ref)), dict(vars(self.backing)))

    def test_last_ref_and_two_refs(self):
        alias = self.handles.allocate('ApplicationEventRef', 0, 0,
                                        session=event_3ds.EventRef(self.backing, 0, 0))
        result = self.close()
        self.assertTrue(result['ok'], result)
        self.assertEqual((self.uc.reg_read(arm.UC_ARM_REG_R0), self.uc.reg_read(arm.UC_ARM_REG_PC)), (0, 0x2004))
        self.assertEqual(self.backing.guest_refs, 1)
        self.assertFalse(self.backing.destroyed)
        self.assertEqual(self.registry.as_record()['current'], 1)
        self.uc.reg_write(arm.UC_ARM_REG_R0, alias.handle)
        self.uc.reg_write(arm.UC_ARM_REG_PC, 0x2000)
        self.assertTrue(self.close()['ok'])
        self.assertTrue(self.backing.destroyed)
        self.assertEqual(self.registry.as_record()['current'], 0)

    def test_cpu_write_failure_and_unconfirmed_restore(self):
        for reg in (arm.UC_ARM_REG_R0, arm.UC_ARM_REG_PC):
            with self.subTest(reg=reg):
                before = self.state()
                original = self.uc.reg_write
                failed = []
                def fail_once(r, v, reg=reg, failed=failed, original=original):
                    if r == reg and not failed:
                        failed.append(True)
                        raise RuntimeError('injected write failure')
                    return original(r, v)
                with mock.patch.object(self.uc, 'reg_write', side_effect=fail_once):
                    result = self.close()
                self.assertEqual(result['reason'], 'event_close_failed_rolled_back')
                self.assertTrue(result['restoration_confirmed'])
                self.assertEqual(self.state(), before)
        original = self.uc.reg_write
        def fail_return_and_restore(r, v):
            if (r == arm.UC_ARM_REG_PC and v == 0x2004) or (r == arm.UC_ARM_REG_R0 and v == self.handle):
                raise RuntimeError('injected persistent failure')
            return original(r, v)
        with mock.patch.object(self.uc, 'reg_write', side_effect=fail_return_and_restore):
            result = self.close()
        self.assertEqual(result['reason'], 'event_close_rollback_failed')
        self.assertFalse(result['restoration_confirmed'])
        self.assertIs(self.handles.lookup(self.handle), self.ref)
        self.assertEqual(self.backing.guest_refs, 1)
        self.assertEqual(self.registry.as_record()['current'], 1)
        self.assertNotEqual(self.uc.reg_read(arm.UC_ARM_REG_R0), self.handle)

    def test_real_close_then_exception_restores_everything(self):
        before = self.state()
        original = self.handles.close
        def close_then_fail(handle):
            original(handle)
            self.assertTrue(self.backing.destroyed)
            raise RuntimeError('injected after actual close')
        with mock.patch.object(self.k.handles, 'close', side_effect=close_then_fail):
            result = self.close()
        self.assertEqual(result['reason'], 'event_close_failed_rolled_back')
        self.assertTrue(result['restoration_confirmed'])
        self.assertEqual(self.state(), before)
        self.assertIs(self.handles.lookup(self.handle), self.ref)
        self.assertIs(self.ref.backing, self.backing)

    def test_request_terminal_on_unconfirmed_restore_and_non_event_not_intercepted(self):
        from types import SimpleNamespace

        arbiter = self.handles.allocate('AddressArbiter', 0, 0)
        self.assertFalse(event_boot.is_event_handle(self.k, arbiter.handle))
        self.assertTrue(event_boot.is_event_handle(self.k, self.handle))
        stop = mock.Mock()
        runner = SimpleNamespace(kernel=self.k, stop=stop)
        original = self.uc.reg_write
        def fail_return_and_restore(reg, value):
            if (reg == arm.UC_ARM_REG_PC and value == 0x2004) or (reg == arm.UC_ARM_REG_R0 and value == self.handle):
                raise RuntimeError('injected persistent failure')
            return original(reg, value)
        with mock.patch.object(self.uc, 'reg_write', side_effect=fail_return_and_restore):
            event_boot.request_close(runner, self.uc, 0x2000, b'\x23\x00\x00\xef', 'arm', 4)
        self.assertEqual(stop.call_args.args[0], 'event_close_rollback_failed')
        self.assertFalse(stop.call_args.args[1]['restoration_confirmed'])
        self.assertIs(self.handles.lookup(self.handle), self.ref)

    def test_invalid_foreign_closed_do_not_mutate(self):
        self.uc.reg_write(arm.UC_ARM_REG_R0, 0x123456)
        before = self.state()
        self.assertEqual(self.close()['reason'], 'invalid_event_ref')
        self.assertEqual(self.state(), before)
        self.uc.reg_write(arm.UC_ARM_REG_R0, self.handle)
        foreign = event_3ds.ApplicationEventRegistry(resource_3ds.ResourceLimit(0, 0x1000, 'foreign'))
        self.backing.registry = foreign
        before = self.state()
        self.assertEqual(self.close()['reason'], 'foreign_or_invalid_event_backing')
        self.assertEqual(self.state(), before)
        self.backing.registry = self.registry
        self.assertTrue(self.close()['ok'])
        self.uc.reg_write(arm.UC_ARM_REG_PC, 0x2000)
        self.uc.reg_write(arm.UC_ARM_REG_R0, self.handle)
        before = self.state()
        self.assertEqual(self.close()['reason'], 'invalid_event_ref')
        self.assertEqual(self.state(), before)


class EventCloseRunnerTests(unittest.TestCase):
    def test_synthetic_real_hook_create_then_close(self):
        import code_boot
        import cro
        import kernel_3ds
        import system_3ds
        from test_code_boot import (
            REAL_EXHEADER_KERNEL_CAPS,
            make_crs,
            make_exheader,
            synth_code,
        )

        code = synth_code(bytes.fromhex('0010a0e3170000ef0100a0e1230000ef7f0000ef'))
        exh = bytearray(make_exheader(text=(0x100000, 1, 20), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
        exh[0x20e] = 0x30
        exh = bytes(exh)
        ps = kernel_3ds.ProcessState.from_exheader(exh)
        crs = make_crs([(0x100000, 20, 0), (0x101000, 0x40, 1), (0x102000, 0x160, 2)], bss_size=0x60)
        layout = code_boot.build_layout(code, code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None, ps)
        k = kernel_3ds.Kernel3DS('minimal-srv-connect', thread_context='kernel-tls', process_state=ps,
                                  sync_events='event-create-oneshot',
                                  resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
                                  resource_limits='application-commit',
                                  system_state=system_3ds.select_profile(exh, 'old3ds-exheader'))
        k.allocate_main_thread([])
        with mock.patch.object(event_boot, 'close', wraps=event_boot.close) as actual:
            result = code_boot.Runner(layout, code, 200, 64, 64, k).run()
        self.assertEqual(actual.call_count, 1)
        self.assertEqual(result['stop_category'], 'svc_unhandled')
        self.assertEqual(result['pc_at_stop'], 0x100010)
        self.assertEqual(result['sync_events']['registry_at_end']['current'], 0)
        self.assertEqual(result['handled_svcs'][-1]['closed_kind'], 'ApplicationEventRef')
        self.assertTrue(result['handled_svcs'][-1]['ok'])


if __name__ == '__main__':
    unittest.main()
