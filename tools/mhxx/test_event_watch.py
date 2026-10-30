"""Bounded CreateEvent watches with synthetic executed wrapper and caller."""
import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn import arm_const as arm
from unicorn.unicorn import Uc

import code_boot
import cro
import event_boot
import kernel_3ds
import resource_3ds
import system_3ds
import thread_boot
import watch_boot
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader


def fixture_files():
    text_size = 0x1e4000
    body = bytearray(text_size + 0x2000)
    # ARM start: object pointer, reset=0, switch to the real-position Thumb BLX.
    struct.pack_into('<6I', body, 0, 0xe59f0008, 0xe3a01000, 0xe59f3004,
                     0xe12fff13, 0x2e5020, 0x100381)
    body[0x380:0x386] = bytes.fromhex('e3f12ced7fdf')
    body[0x2d69c:0x2d6b4] = bytes.fromhex('04002de5170000ef00209de5001082e504d08de21eff2fe1')
    body[0x1e3ddc:0x1e3e24] = bytes.fromhex(
        '38402de90040a0e10000a0e300008de5000094e5000050e328009f150600001a'
        '0d00a0e12526f9eba01fb0e10200001a00009de5000084e50000a0e3a01fb0e1'
        '1f00001b3880bde8')
    exh = bytearray(make_exheader(text=(0x100000, 0x1e4, text_size),
                                 rodata=(0x2e4000, 1, 0x40), data=(0x2e5000, 1, 0x160),
                                 kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20e] = 0x30
    crs = make_crs([(0x100000, text_size, 0), (0x2e4000, 0x40, 1), (0x2e5000, 0x1c0, 2)], bss_size=0x60)
    return bytes(body), bytes(exh), crs


class EventWatchTests(unittest.TestCase):
    def test_actual_witnessed_caller_stores_and_default_off(self):
        code, exh, crs = fixture_files()
        ps = kernel_3ds.ProcessState.from_exheader(exh)
        layout = code_boot.build_layout(code, code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None, ps)
        for policy in ('none', 'event-create-oneshot'):
            with self.subTest(policy=policy):
                k = kernel_3ds.Kernel3DS('minimal-srv-connect', thread_context='kernel-tls', process_state=ps,
                    sync_events=policy, resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'),
                    resource_limits='application-commit', system_state=system_3ds.select_profile(exh, 'old3ds-exheader'))
                k.allocate_main_thread([])
                runner = code_boot.Runner(layout, code, 200, 64, 64, k)
                runner.ring = thread_boot.OwnedEvents(runner.ring, k)
                runner.events = thread_boot.OwnedEvents(runner.events, k)
                runner.watch_scope.owner_thread_id = 1
                result = runner.run()
                if policy == 'none':
                    self.assertEqual(result['pc_at_stop'], 0x12d6a0)
                    continue
                self.assertEqual(result['stop_detail']['svc_immediate'], 0x7f)
                call = result['sync_events']['create_calls'][0]
                self.assertTrue(all(w['observation_available'] for w in call['store_watches']))
                self.assertEqual([w['captures'][0]['pc'] for w in call['store_watches']], [0x12d6a8, 0x2e3e10])
                self.assertEqual([r['pc'] for r in call['store_readbacks']], [0x12d6ac, 0x2e3e14])
                self.assertTrue(all(r['matches_expected'] and r['next_instruction_verified'] for r in call['store_readbacks']))
                self.assertEqual(call['store_watches'][1]['address'], 0x2e5020)

    def test_wrong_owner_pc_bytes_and_deadline_cannot_capture(self):
        code, _, _ = fixture_files()
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x1e4000)
        uc.mem_write(0x100000, code[:0x1e4000])
        uc.mem_map(0x400000, 0x1000)
        uc.mem_write(0x400000, struct.pack('<I', 0x400100))
        ring = [{'pc': pc, 'bytes': raw, 'mode': mode, 'thread_id': 1} for pc, raw, mode in
                ((0x100380, 'e3f12ced', 'thumb'), (0x2e3e00, '2526f9eb', 'arm'),
                 (0x12d69c, '04002de5', 'arm'))]
        scope = watch_boot.Scope()
        scope.owner_thread_id = 1
        runner = SimpleNamespace(kernel=SimpleNamespace(thread_state=SimpleNamespace(thread_id=1)),
                                 watch_scope=scope, ring=ring, count=10, _query_by_watch={})
        call = {'architecture_before': {'gpr': {'sp': 0x400000}}, 'handle': 22}
        event_boot.prepare_observation(runner, uc, 0x12d6a0, call)
        wrapper, caller = call['store_watches']
        scope.owner_thread_id = 2
        uc.reg_write(arm.UC_ARM_REG_PC, 0x12d6a8)
        watch_boot.capture_stores(runner, uc, 0x400100, 4, 22, 'stack')
        scope.owner_thread_id = 1
        uc.reg_write(arm.UC_ARM_REG_PC, 0x12d6a4)
        watch_boot.capture_stores(runner, uc, 0x400100, 4, 22, 'stack')
        uc.reg_write(arm.UC_ARM_REG_PC, 0x12d6a8)
        uc.mem_write(0x12d6a8, bytes(4))
        watch_boot.capture_stores(runner, uc, 0x400100, 4, 22, 'stack')
        self.assertEqual(wrapper['captures'], [])
        self.assertEqual(caller['captures'], [])
        scope.step(0x100000, 523)
        self.assertEqual(wrapper['closed_reason'], 'instruction_lifetime_expired')
        self.assertEqual(caller['closed_reason'], 'instruction_lifetime_expired')

    def test_repeated_inner_call_cannot_reuse_old_outer_witness(self):
        code, _, _ = fixture_files()
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x1e4000)
        uc.mem_write(0x100000, code[:0x1e4000])
        uc.mem_map(0x400000, 0x1000)
        uc.mem_write(0x400000, struct.pack('<I', 0x400100))
        outer = {'pc': 0x100380, 'bytes': 'e3f12ced', 'mode': 'thumb', 'thread_id': 1}
        inner = {'pc': 0x2e3e00, 'bytes': '2526f9eb', 'mode': 'arm', 'thread_id': 1}
        wrapper = {'pc': 0x12d69c, 'bytes': '04002de5', 'mode': 'arm', 'thread_id': 1}
        scope = watch_boot.Scope()
        scope.owner_thread_id = 1
        runner = SimpleNamespace(kernel=SimpleNamespace(thread_state=SimpleNamespace(thread_id=1)),
                                 watch_scope=scope, ring=[outer, inner, wrapper, inner, wrapper], count=10)
        call = {'architecture_before': {'gpr': {'sp': 0x400000}}, 'handle': 14}
        event_boot.prepare_observation(runner, uc, 0x12d6a0, call)
        self.assertFalse(call['store_watches'][1]['observation_available'])
        runner.ring = [outer, {'pc': 0x1234, 'thread_id': 2}, inner, wrapper]
        call = {'architecture_before': {'gpr': {'sp': 0x400000}}, 'handle': 15}
        event_boot.prepare_observation(runner, uc, 0x12d6a0, call)
        self.assertFalse(call['store_watches'][1]['observation_available'])

    def test_cli_report_and_printer_with_synthetic_event(self):
        code, exh, crs = fixture_files()
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, content in (('code', code), ('exheader', exh), ('crs', crs)):
                (root / name).write_bytes(content)
            args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out'), '--max-instructions', '200',
                    '--kernel', 'minimal-srv-connect', '--thread-context', 'kernel-tls',
                    '--process-context', 'ctr-exheader', '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit', '--sync-events', 'event-create-oneshot']
            with contextlib.redirect_stdout(io.StringIO()):
                exit_code = code_boot.main(args)
            self.assertEqual(exit_code, 0)
            report = json.loads((root / 'out/report.json').read_text())
            self.assertEqual(report['sync_events']['registry_at_end']['current'], 1)
            self.assertEqual(report['sync_events']['create_calls'][0]['name'], 'CreateEvent')


if __name__ == '__main__':
    unittest.main()
