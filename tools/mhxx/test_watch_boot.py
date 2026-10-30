"""Negative evidence: same address/value at another PC is NOT the wrapper."""
import struct
import unittest
from types import SimpleNamespace
from unittest import mock

from unicorn import UC_ARCH_ARM, UC_MODE_ARM
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_R7
from unicorn.unicorn import Uc

import code_boot
import test_code_boot as fixtures
import watch_boot


class ScopeTests(unittest.TestCase):
    def test_wrong_pc_same_value_never_confirms_and_samples_bounded(self):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x1000)
        uc.mem_write(0x100000, fixtures.ARM(0xE5861000))
        uc.mem_write(0x100100, fixtures.ARM(0xE5861000))
        scope = watch_boot.Scope()
        watch = {'address': 0x102000, 'expected_value': 123, 'captures': []}
        scope.bind(watch, 0, (0x100000, fixtures.ARM(0xE5861000)))
        runner = SimpleNamespace(watch_scope=scope, _query_by_watch={})
        uc.reg_write(UC_ARM_REG_PC, 0x100100)
        for _ in range(10000):
            watch_boot.capture_stores(runner, uc, 0x102000, 4, 123, 'data')
        self.assertEqual(watch['captures'], [])
        self.assertEqual(watch['rejected_pc_accesses'], 10000)
        scope.step(0x100100, 513)
        self.assertTrue(watch['closed'])
        self.assertEqual(watch['closed_reason'], 'instruction_lifetime_expired')

    def test_completed_read_and_store_retire_and_repeated_call_is_independent(self):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x1000)
        raw = fixtures.ARM(0xE5861000)
        uc.mem_write(0x100000, raw)
        scope = watch_boot.Scope()
        first = {'address': 0x102000, 'expected_value': 1, 'captures': []}
        scope.bind(first, 0, (0x100000, raw), key='same scratch')
        self.assertTrue(scope.eligible(first, uc, 0x100000, 4))
        scope.record(first, {'value': 1, 'matches_expected': True})
        for _ in range(1000):
            self.assertFalse(scope.eligible(first, uc, 0x100000, 4))
        second = {'address': 0x102000, 'expected_value': 2, 'captures': []}
        scope.bind(second, 5, (0x100000, raw), kind='read', key='same scratch')
        self.assertTrue(scope.eligible(second, uc, 0x100000, 4))
        scope.record(second, {'value': 2, 'matches_expected': True})
        self.assertEqual(first['captures'][0]['value'], 1)
        self.assertEqual(second['captures'][0]['value'], 2)
        self.assertTrue(second['closed'])
        scope.finish()
        self.assertEqual(scope.as_record()['retired'], 2)
        self.assertLessEqual(scope.as_record()['max_samples_per_watch'], watch_boot.CAPTURE_LIMIT)

    def test_commit_read_wrong_pc_is_not_the_original_getter(self):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x1000)
        suffix = bytes.fromhex('08009de5230000ef00009de514d08de204f09de4')
        uc.mem_write(0x100004, suffix)
        scope = watch_boot.Scope()
        watch = {'base': 0x102010, 'size': 4, 'captures': [], 'expected_value': 123}
        watch_boot.prepare_resource_read(SimpleNamespace(watch_scope=scope, count=0), uc, 0x100000, watch)
        scope.step(0x100004, 1)
        for _ in range(10000):
            self.assertFalse(scope.eligible(watch, uc, 0x100004, 4))
        self.assertEqual(watch['captures'], [])
        scope.step(0x100018, 2)
        self.assertEqual(watch['closed_reason'], 'left_verified_wrapper_scope')

    def test_late_first_config_read_is_not_lost_to_a_wrapper_deadline(self):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x1000)
        scope = watch_boot.Scope()
        watch = {'base': 0x1FF80040, 'size': 4, 'captures': []}
        scope.bind(watch, 0, kind='read', key=('config', 0x1FF80040))
        scope.step(0x100000, 2000000)
        self.assertTrue(scope.eligible(watch, uc, 0x100000, 4))
        scope.record(watch, {'value': 0x5000000})
        self.assertTrue(watch['closed'])
        self.assertFalse(watch['captures'][0]['writer_verified'])
        self.assertEqual(len(watch['captures']), 1)

    def test_unknown_writer_is_generic_not_verified(self):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        uc.mem_map(0x100000, 0x1000)
        scope = watch_boot.Scope()
        watch = {'address': 0x102000, 'expected_value': 123, 'captures': []}
        scope.bind(watch, 0)
        runner = SimpleNamespace(watch_scope=scope, _query_by_watch={})
        uc.reg_write(UC_ARM_REG_PC, 0x100000)
        watch_boot.capture_stores(runner, uc, 0x102000, 4, 123, 'data')
        self.assertFalse(watch['captures'][0]['matches_expected'])
        self.assertFalse(watch['captures'][0]['writer_verified'])
        self.assertTrue(watch['closed'])


class NativeEvidenceTests(unittest.TestCase):
    def test_skipped_verified_wrapper_then_unrelated_native_same_value_store(self):
        fixture = fixtures.QueryMemoryWrapperAbiTests()
        body = bytearray(fixture._payload(0x200000))
        body.extend(bytes(0xC0 - len(body)))
        # A real alternate guest path reloads the outptr and stores R1's
        # correct answer, but NEVER executes the original wrapper stores.
        body.extend(fixtures.ARM(0xE59D6000) + fixtures.ARM(0xE5861000) + fixtures.ARM(0xEAFFFFFD))
        original = code_boot.Runner._execute_memory_query

        def diverted(runner, uc, *args, **kwargs):
            original(runner, uc, *args, **kwargs)
            uc.reg_write(UC_ARM_REG_PC, 0x1000C0)

        with (mock.patch.object(fixture, '_payload', return_value=bytes(body)),
              mock.patch.object(code_boot.Runner, '_execute_memory_query', new=diverted)):
            runner, result = fixture._run(0x200000, max_instructions=10000)
        query = result['memory_queries'][0]
        expected = query['meminfo']['base_address']
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(fixture.MEMINFO, 4)))[0], expected)
        self.assertFalse(query['wrapper_stores_all_observed'])
        self.assertTrue(all(not s['store_observed'] for s in query['wrapper_stores']))
        self.assertTrue(all(len(w['captures']) == 0 for w in query['wrapper_store_watches']))
        self.assertTrue(all(w['closed'] for w in query['wrapper_store_watches']))

    def test_two_native_queries_same_scratch_keep_each_call_proof(self):
        fixture = fixtures.QueryMemoryWrapperAbiTests()
        body = bytearray(fixture._payload(0x200000))
        struct.pack_into('<III', body, 0x10, 0xE2577001, 0x1AFFFFF9, 0xEF00007F)
        setup = code_boot.Runner.setup

        def initial(runner):
            setup(runner)
            runner.uc.reg_write(UC_ARM_REG_R7, 2)

        with (mock.patch.object(fixture, '_payload', return_value=bytes(body)),
              mock.patch.object(code_boot.Runner, 'setup', new=initial)):
            _, result = fixture._run(0x200000)
        self.assertEqual(len(result['memory_queries']), 2)
        for call in result['memory_queries']:
            self.assertTrue(call['wrapper_stores_all_observed'])
            self.assertEqual([len(w['captures']) for w in call['wrapper_store_watches']], [1] * 5)
            self.assertTrue(all(w['closed'] for w in call['wrapper_store_watches']))
        self.assertEqual(result['watch_observation_policy']['active'], 0)


if __name__ == '__main__':
    unittest.main()
