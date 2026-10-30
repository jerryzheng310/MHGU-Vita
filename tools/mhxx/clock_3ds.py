"""SVC28 raw u64 ticks: explicit host-monotonic compatibility policy.

Not Azahar virtual cycles, not 3DS absolute power-on time. Guest epoch zero
is the successful provider sample at this kernel clock's construction. Sleep,
suspend, per-core and physical-hardware clock behaviour remain unknown.
"""
from __future__ import annotations

import time
from collections.abc import Callable

FREQUENCY_HZ = 268111856
SOURCE = {
    'frequency': 'libctru include/3ds/os.h:8-16 SYSCLOCK_SOC(16756991)*2*4*2; SYSCLOCK_ARM11 is also svcGetSystemTick rate',
    'frequency_source_sha256': '4c73326e94120e21a6376991f4a5ac4ea7cd547f09c1002586e8828da4b50244',
    'source_revision_directory': 'libctru-1f8d386e375ce734e11a3199eb51b8c98cc7e93a',
    'abi': 'libctru svc.s:288-291, svc.h:1149 u64 svcGetSystemTick(void); no inputs/Result/outptr, low R0 high R1',
    'abi_source_sha256': 'b4f114397f68ed101156725dd8701d8d17730cd8c02eb952de63cd7675a11e05',
    'corroboration': 'Azahar core_timing.h:34-38 BASE_CLOCK_RATE_ARM11=268111856; virtual-cycle policy NOT adopted',
}
SAMPLE_LIMIT = 16


class ClockError(Exception):
    """Invalid provider sample; never clamp, invent progress or wrap ticks."""


class MonotonicClock:
    def __init__(self, provider: Callable[[], int] | None = None):
        self.provider = provider if provider is not None else time.monotonic_ns
        self.provider_name = 'time.monotonic_ns' if provider is None else 'injected ns provider (tests)'
        self.epoch_ns: int | None = None
        self.last_ns: int | None = None
        self.error: str | None = None
        self.total_calls = 0
        self.successful_calls = 0
        self.samples: list[dict] = []
        self.last_sample: dict | None = None
        try:
            self.epoch_ns = self._read()
            self.last_ns = self.epoch_ns
        except ClockError as e:
            self.error = str(e)

    def _read(self) -> int:
        try:
            ns = self.provider()
        except Exception as e:
            raise ClockError(f'provider failed: {type(e).__name__}: {e}') from e
        if type(ns) is not int or ns < 0:
            raise ClockError('provider must return a nonnegative integer nanosecond sample')
        return ns

    def sample(self) -> dict:
        self.total_calls += 1
        before = self.last_ns
        try:
            if self.error is not None or self.epoch_ns is None or before is None:
                raise ClockError(self.error or 'clock epoch unavailable')
            ns = self._read()
            if ns < before:
                raise ClockError('monotonic provider moved backwards')
            elapsed = ns - self.epoch_ns
            ticks = elapsed * FREQUENCY_HZ // 1_000_000_000
            if ticks > 0xFFFFFFFFFFFFFFFF:
                raise ClockError('converted ticks overflow u64')
            record = {'ok': True, 'call_index': self.total_calls, 'sample_ns': ns,
                      'previous_ns': before, 'epoch_ns': self.epoch_ns, 'elapsed_ns': elapsed,
                      'ticks_u64': ticks, 'low_r0': ticks & 0xFFFFFFFF, 'high_r1': ticks >> 32,
                      'frequency_hz': FREQUENCY_HZ, 'conversion': 'elapsed_ns * frequency_hz // 1000000000'}
            self.last_ns = ns
            self.successful_calls += 1
        except ClockError as e:
            self.error = str(e)  # terminal: a future call cannot hide the failure
            record = {'ok': False, 'call_index': self.total_calls,
                      'reason': 'clock_provider_failclosed', 'detail': self.error,
                      'previous_ns': before, 'epoch_ns': self.epoch_ns}
        if len(self.samples) < SAMPLE_LIMIT:
            self.samples.append(dict(record))
        self.last_sample = dict(record)
        return record

    def as_record(self) -> dict:
        return {'policy': 'host-monotonic', 'provider': self.provider_name,
                'frequency_hz': FREQUENCY_HZ, 'source': dict(SOURCE),
                'epoch_ns': self.epoch_ns, 'guest_epoch_ticks': 0,
                'epoch_policy': 'guest zero at kernel-clock construction host sample; NOT 3DS power-on origin',
                'total_calls': self.total_calls, 'successful_calls': self.successful_calls,
                'sample_limit': SAMPLE_LIMIT, 'samples': [dict(s) for s in self.samples],
                'last_sample': dict(self.last_sample) if self.last_sample is not None else None,
                'terminal_error': self.error,
                'limits': 'host elapsed monotonic time, not cycle accurate; suspend/sleep/per-core hardware semantics unknown'}
