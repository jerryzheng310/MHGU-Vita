"""Raw SVC28 ABI, host-clock arithmetic and ORIGINAL constructor execution."""
import struct
import unittest

import clock_3ds
import clock_boot
import code_boot
import cro
import kernel_3ds
from test_code_boot import ARM, synth_triple


def clock(*samples):
    return clock_3ds.MonotonicClock(iter(samples).__next__)


def run(payload, state=None, policy='host-monotonic'):
    code, exh, crs = synth_triple(payload)
    layout = code_boot.build_layout(code, code_boot.parse_exheader(exh), cro.parse_cro('/fixture.crs', crs), None)
    kernel = kernel_3ds.Kernel3DS('minimal-arbiter', system_clock=policy, clock_state=state)
    runner = code_boot.Runner(layout, code, 300, 64, 64, kernel)
    return kernel, runner, runner.run()


class ClockStateTests(unittest.TestCase):
    def test_exact_rate_integer_fraction_and_equal_sample(self):
        state = clock(100, 1000000101, 1000000101)
        first, second = state.sample(), state.sample()
        expected = 1000000001 * 268111856 // 1000000000
        self.assertEqual(first['ticks_u64'], expected)
        self.assertEqual(second['ticks_u64'], expected)
        self.assertEqual(first['frequency_hz'], 16756991 * 2 * 4 * 2)
        self.assertEqual(state.as_record()['epoch_ns'], 100)

    def test_high_word_carry_and_snapshot(self):
        state = clock(0, 17000000000, 18000000000)
        sample = state.sample()
        frozen = state.as_record()
        self.assertGreater(sample['ticks_u64'], 0xFFFFFFFF)
        self.assertEqual(sample['low_r0'] | sample['high_r1'] << 32, sample['ticks_u64'])
        state.sample()
        self.assertEqual(frozen['total_calls'], 1)
        self.assertEqual(len(frozen['samples']), 1)

    def test_regression_failure_and_overflow_fail_closed_without_clamping(self):
        for state in (clock(10, 9), clock(10, -1), clock(0, (1 << 64) * 1000000000), clock(0), clock(-1)):
            with self.subTest(state=state):
                before = state.last_ns
                result = state.sample()
                self.assertFalse(result['ok'])
                self.assertEqual(state.last_ns, before)
                self.assertNotIn('low_r0', result)
                self.assertNotIn('result', result)

    def test_samples_are_bounded_with_separate_total(self):
        state = clock_3ds.MonotonicClock(lambda: 123)
        for _ in range(100):
            self.assertEqual(state.sample()['ticks_u64'], 0)
        record = state.as_record()
        self.assertEqual(record['total_calls'], 100)
        self.assertEqual(len(record['samples']), clock_3ds.SAMPLE_LIMIT)
        self.assertEqual(record['last_sample']['call_index'], 100)

    def test_kernel_no_inputs_no_result_or_handle(self):
        kernel = kernel_3ds.Kernel3DS('minimal-arbiter', system_clock='host-monotonic', clock_state=clock(0, 1000000000))
        result = kernel.dispatch(0x28, 0x100000, 1, None)
        assert result is not None
        self.assertEqual(result['low_r0'], 268111856)
        self.assertEqual(result['high_r1'], 0)
        self.assertNotIn('result', result)
        self.assertNotIn('handle', result)
        assert kernel.handles is not None
        self.assertEqual(kernel.handles.as_record()['created'], 0)


class ClockRunnerTests(unittest.TestCase):
    @staticmethod
    def simple():
        return (ARM(0xE59F2014) + ARM(0xE3A03011) + ARM(0xE3A04017)
                + ARM(0xEF000028) + ARM(0xE5820000) + ARM(0xE5821004)
                + ARM(0xEF00007F) + ARM(0x102010))

    def test_raw_return_native_store_and_other_registers_unchanged(self):
        _, runner, result = run(self.simple(), clock(0, 17000000000))
        self.assertEqual(result['stop_category'], 'svc_unhandled')
        call = result['system_clock']['guest_calls'][0]
        expected = 17 * 268111856
        self.assertEqual(struct.unpack('<Q', bytes(runner.uc.mem_read(0x102010, 8)))[0], expected)
        for reg, value in call['registers_before'].items():
            if reg not in ('r0', 'r1', 'pc'):
                self.assertEqual(call['registers_after'][reg], value)
        self.assertNotIn('result', call)
        self.assertEqual(result['object_table']['created'], 0)

    def test_none_policy_keeps_svc28_stop(self):
        _, _, result = run(self.simple(), policy='none')
        self.assertEqual(result['stop_detail']['svc_immediate'], 0x28)
        self.assertIsNone(result['system_clock'])

    def test_provider_failure_keeps_guest_registers_and_memory(self):
        for state in (clock(10, 9), clock(10)):
            with self.subTest(state=state):
                _, runner, result = run(self.simple(), state)
                self.assertEqual(result['stop_category'], 'system_clock_failclosed')
                self.assertEqual(result['pc_at_stop'], 0x10000C)
                self.assertEqual(result['registers_at_stop']['r0'], 0)
                self.assertEqual(result['registers_at_stop']['r1'], 0)
                self.assertEqual(bytes(runner.uc.mem_read(0x102010, 8)), bytes(8))

    def test_original_inline_magic_arithmetic_and_timestamp_stores(self):
        body = bytearray(0x200)
        prefix = b''.join(ARM(w) for w in (0xE59F51BC, 0xE59FE1B4, 0xE92D47F0,
                                         0xE3A04000, 0xE3A00000, 0xE3A01000, 0xEF000028))
        body[:len(prefix)] = prefix
        body[len(prefix):len(prefix) + len(clock_boot.CONSTRUCTOR_POST)] = clock_boot.CONSTRUCTOR_POST
        struct.pack_into('<II', body, 0x1C0, 0x1001D0, 0x102020)
        struct.pack_into('<I', body, 0x1D0, 0xEF00007F)
        _, runner, result = run(bytes(body), clock(0, 17000000000))
        self.assertEqual(result['pc_at_stop'], 0x1001D0)
        call = result['system_clock']['guest_calls'][0]
        self.assertTrue(call['constructor_recognized_from_bytes'])
        self.assertTrue(call['all_constructor_stores_observed'])
        self.assertEqual([s['matching_store']['pc'] for s in call['native_stores']], [0x1000D8, 0x1000E0])
        for store in call['native_stores']:
            self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(store['address'], 4)))[0], store['matching_store']['value'])
        self.assertEqual(call['timestamp_unit'].split(':')[0], 'unknown')


if __name__ == '__main__':
    unittest.main()
