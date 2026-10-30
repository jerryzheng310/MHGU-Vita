"""Ordered helper-read observations without executing the original game."""
import unittest
from types import SimpleNamespace

import apt_init_boot
import code_boot
import watch_boot
from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_PC
from unicorn.unicorn import Uc


class AptInitReadWatchTests(unittest.TestCase):
    def fixture(self):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x1000)
        uc.mem_map(0x2e3000, 0x1000)
        uc.mem_map(0x300000, 0x1000)
        uc.mem_write(0x100444, bytes.fromhex('00280bdb'))
        uc.mem_write(0x2e3f40, bytes.fromhex('0068890040587047'))
        uc.mem_write(0x30000c, (11).to_bytes(4, 'little') + (12).to_bytes(4, 'little'))
        uc.reg_write(UC_ARM_REG_CPSR, 0x30)
        scope = watch_boot.Scope()
        scope.owner_thread_id = 7
        runner = SimpleNamespace(watch_scope=scope, count=0, reply_read_watches=[],
            ring=[{'pc': 0x100440, 'mode': 'thumb', 'bytes': 'e3f17aed', 'thread_id': 7}],
            file_off=lambda pc: pc, _decode_load_destination=lambda uc, pc: {'destination_register': 'r0'},
            _pending_reply_read=None)
        rec = {'owner_thread_id': 7, 'reply': {'address': hex(0x300000)},
               'handles': [11, 12], 'registers_before': {'r6': 0x300100, 'r7': 0x300104}}
        apt_init_boot.prepare_watches(runner, uc, 0x2e3f38, rec)
        return runner, uc, rec['native_read_watches']

    def access(self, runner, uc, address, count):
        runner.watch_scope.step(0x2e3f44, count)
        uc.reg_write(UC_ARM_REG_PC, 0x2e3f45)  # preserve Thumb mode
        code_boot.Runner._capture_reply_read(runner, uc, address, 4)
        runner.watch_scope.step(0x2e3f46, count + 1)

    def test_two_reads(self):
        runner, uc, watches = self.fixture()
        self.access(runner, uc, 0x30000c, 1)
        self.assertFalse(watches[1]['closed'])
        self.access(runner, uc, 0x300010, 3)
        for watch, address, value in zip(watches[:2], (0x30000c, 0x300010), (11, 12), strict=True):
            self.assertEqual(len(watch['captures']), 1)
            capture = watch['captures'][0]
            self.assertEqual((capture['address'], capture['value'], capture['pc'], capture['owner_thread_id']),
                             (hex(address), value, 0x2e3f44, 7))
            self.assertEqual(capture['instruction']['destination_register'], 'r0')

    def test_wrong_address_other_owner_and_missing_second(self):
        runner, uc, watches = self.fixture()
        runner.watch_scope.owner_thread_id = 8
        self.access(runner, uc, 0x30000c, 1)
        self.assertEqual(watches[0]['captures'], [])
        runner.watch_scope.owner_thread_id = 7
        self.access(runner, uc, 0x30000c, 3)
        self.assertEqual(watches[1]['captures'], [])
        runner.watch_scope.step(0x100000, 513)
        self.assertTrue(watches[1]['closed'])
        self.assertEqual(watches[1]['closed_reason'], 'instruction_lifetime_expired')

    def test_reversed_or_wrong_address_cannot_capture_second(self):
        for address in (0x300010, 0x300014):
            runner, uc, watches = self.fixture()
            self.access(runner, uc, address, 1)
            self.assertEqual([w['captures'] for w in watches[:2]], [[], []])
            runner.watch_scope.step(0x100000, 513)
            self.assertEqual(watches[1]['closed_reason'], 'instruction_lifetime_expired')


if __name__ == '__main__':
    unittest.main()
