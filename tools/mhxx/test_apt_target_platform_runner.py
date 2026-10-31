"""Real-Unicorn deferred APT:A command 0x101 transaction (GetTargetPlatform).

The synthetic guest (test bytes, NOT original MHXX code) reproduces the REAL
caller data flow decoded from the pinned image (see
:data:`apt_target_platform_boot.CALLER_DECODE`):

    ARM entry -> BLX to the Thumb caller -> BLX to the ARM helper
    ARM helper -> MRC TLS base, stores the 4B request word 0x01010000 at TLS+0x80,
                  saves the command-buffer pointer in the caller frame, loads the
                  session handle, SVC 0x32, BX LR
    Thumb caller -> cmp r0,#0 / blt / ldr r0,[sp,#4] / ldrb r0,[r0,#8] (reply
                  word 2 = effective target) / strb r0,[r4] (the caller's OWN out
                  store) / ldr r0,[sp,#4] / ldr r0,[r0,#4] (reply word 1 = Result)
                  / pop {r2,r3,r4,pc}

The run performs the query TWICE (the second one re-stores the header through the
same helper), so the provider really is shared and its query counter advances
0 -> 1 -> 2 while nothing else changes. Nothing about the run is mocked: real
Kernel3DS / ThreadManager / Unicorn Runner / engine read+write hooks, and the
transaction itself is deferred (the SVC hook only validates and stops the
engine).
"""
from __future__ import annotations

import copy
import json
import struct
import unittest
from unittest import mock

import apt_target_platform_3ds as model
import apt_target_platform_boot as boot
import apt_target_platform_record as record_bound
import code_boot
import cro
import kernel_3ds as k3
import resource_3ds
from test_apt_lock import apt_session
from test_apt_screen_capture_runner import (
    BODY_SIZE,
    DATA,
    HELPER,
    TEXT,
    THUMB,
    build_crs,
    build_exheader,
)

LITERALS_ENTRY = 0x100050
LITERALS_HELPER = 0x100180
OUT1 = DATA + 0x100
OUT2 = DATA + 0x104
SENTINEL_ADDR = DATA + 0x108
SENTINEL_VALUE = 0x5A
SVC32_PC = HELPER + 0x1C          # the ARM `svc #0x32`
RETURN_PC = SVC32_PC + 4          # the ARM `bx lr`
CALLER_PC = THUMB + 0x6           # the frozen-LR target: `cmp r0,#0`
STOP_PC = TEXT + 0x28             # the final `svc #0x7F`


def ldr(rd: int, at: int, target: int) -> int:
    return 0xE59F0000 | (rd << 12) | (target - (at + 8))


#: The 11 real caller halfwords (see the module docstring).
THUMB_NORMAL = [0xB51C, 0x4604, 0x47A8, 0x2800, 0xDB04, 0x9801, 0x7A00,
                0x7020, 0x9801, 0x6840, 0xBD1C]


def build_body(session_handle: int, *, variant: str = 'normal',
               header: int = model.REQUEST_HEADER,
               parameter: int | None = None) -> bytes:
    body = bytearray(BODY_SIZE)

    def w(addr: int, word: int) -> None:
        struct.pack_into('<I', body, addr - TEXT, word)

    w(TEXT + 0x00, ldr(5, TEXT + 0x00, LITERALS_ENTRY + 0x00))
    w(TEXT + 0x04, ldr(0, TEXT + 0x04, LITERALS_ENTRY + 0x04))
    w(TEXT + 0x08, ldr(3, TEXT + 0x08, LITERALS_ENTRY + 0x08))
    w(TEXT + 0x0C, 0xE12FFF33)                      # blx r3 (first query)
    w(TEXT + 0x10, ldr(0, TEXT + 0x10, LITERALS_ENTRY + 0x0C))
    w(TEXT + 0x14, ldr(3, TEXT + 0x14, LITERALS_ENTRY + 0x08))
    w(TEXT + 0x18, 0xE12FFF33)                      # blx r3 (second query)
    w(TEXT + 0x1C, ldr(2, TEXT + 0x1C, LITERALS_ENTRY + 0x10))
    w(TEXT + 0x20, 0xE3A0305A)                      # mov r3,#0x5A
    w(TEXT + 0x24, 0xE5823000)                      # str r3,[r2]
    w(TEXT + 0x28, 0xEF00007F)                      # svc #0x7F (sentinel stop)
    w(LITERALS_ENTRY + 0x00, HELPER)
    w(LITERALS_ENTRY + 0x04, OUT1)
    w(LITERALS_ENTRY + 0x08, THUMB | 1)
    w(LITERALS_ENTRY + 0x0C, OUT2)
    w(LITERALS_ENTRY + 0x10, SENTINEL_ADDR)
    # ARM helper
    w(HELPER + 0x00, 0xEE1D6F70)                    # mrc p15,0,r6,c13,c0,3
    w(HELPER + 0x04, 0xE2866080)                    # add r6,r6,#0x80
    w(HELPER + 0x08, ldr(1, HELPER + 0x08, LITERALS_HELPER))
    w(HELPER + 0x0C, 0xE5861000)                    # str r1,[r6]  (4B request)
    w(HELPER + 0x10, 0xE58D6004)                    # str r6,[sp,#4]
    w(HELPER + 0x14, ldr(0, HELPER + 0x14, LITERALS_HELPER + 4))
    w(HELPER + 0x18, 0xE5900000)                    # ldr r0,[r0]
    w(HELPER + 0x1C, 0xEF000032)                    # svc #0x32
    w(HELPER + 0x20, 0xE12FFF1E)                    # bx lr
    if parameter is not None:
        w(HELPER + 0x0C, 0xE5861000)
        w(LITERALS_HELPER + 0x0C, parameter)
        w(HELPER + 0x10, 0xE5861004)                # str r1,[r6,#4] (normal word)
        w(HELPER + 0x14, 0xE58D6004)
        w(HELPER + 0x18, ldr(0, HELPER + 0x18, LITERALS_HELPER + 4))
        w(HELPER + 0x1C, 0xE5900000)
        w(HELPER + 0x20, 0xEF000032)
        w(HELPER + 0x24, 0xE12FFF1E)
    if variant == 'preset_target_byte':
        # The guest itself writes TLS+0x88 (a byte the reply will overwrite): a
        # reply write that stops after 8 bytes then leaves the wrong value.
        w(HELPER + 0x00, 0xEE1D6F70)
        w(HELPER + 0x04, 0xE2866080)
        w(HELPER + 0x08, 0xE3A020FF)                # mov r2,#0xFF
        w(HELPER + 0x0C, 0xE5C62008)                # strb r2,[r6,#8]
        w(HELPER + 0x10, ldr(1, HELPER + 0x10, LITERALS_HELPER))
        w(HELPER + 0x14, 0xE5861000)
        w(HELPER + 0x18, 0xE58D6004)
        w(HELPER + 0x1C, ldr(0, HELPER + 0x1C, LITERALS_HELPER + 4))
        w(HELPER + 0x20, 0xE5900000)
        w(HELPER + 0x24, 0xEF000032)
        w(HELPER + 0x28, 0xE12FFF1E)
    if variant == 'wrong_continuation':
        # `mov pc,lr` instead of the pinned `bx lr`: the hook must refuse it.
        w(HELPER + 0x20, 0xE1A0F00E)
    w(LITERALS_HELPER + 0x00, header)
    w(LITERALS_HELPER + 0x04, LITERALS_HELPER + 8)
    w(LITERALS_HELPER + 0x08, session_handle)
    thumb = list(THUMB_NORMAL)
    if variant == 'wrong_cmp':
        thumb[3] = 0x4600                           # mov r0,r0 (not the real cmp)
    if variant == 'no_target_read':
        thumb[6] = 0x2000                           # movs r0,#0 (no reply read)
    if variant == 'word1_as_word2':
        thumb[6] = 0x7900                           # ldrb r0,[r0,#4] (reply word 1)
    for index, half in enumerate(thumb):
        struct.pack_into('<H', body, THUMB - TEXT + index * 2, half)
    return bytes(body)


class TinyProvider(model.TargetPlatformProvider):
    """A DIFFERENT provider implementation behind the SAME interface.

    Its ``snapshot()`` is deliberately **opaque**: the returned dict has NO
    top-level ``provider``/``value``/``queries`` key (the boot must never read a
    field out of it -- it only hands it back to ``expected_post``/``restore`` and
    compares it whole), while ``record()`` still exposes the standard public fields
    (``provider``, ``declared_effective_target``, ``queries``) the boundary and the
    transaction are allowed to read.
    """

    name = 'tiny-declared-old0'

    def __init__(self, value=model.TARGET_OLD3DS, fail_restore=False):
        self.state = {'platform_hint': ['old', value], 'served': 0}
        self.fail_restore = fail_restore
        self.restore_invocations = 0

    def availability(self):
        return {'ok': True, 'reason': None}

    def query(self):
        return {'ok': True, 'known': True, 'value': self.state['platform_hint'][1],
                'provenance': 'tiny test provider: a declared value, not a probe',
                'source': 'test'}

    @staticmethod
    def _served(snapshot):
        """The provider's OWN reading of its own opaque snapshot."""
        inner = snapshot.get('tiny_state') if isinstance(snapshot, dict) else None
        served = inner.get('served') if isinstance(inner, dict) else None
        return served if type(served) is int else None

    def expected_post(self, query, before):
        served = self._served(before)
        if served is None:
            return {'ok': False, 'reason': 'opaque_snapshot_not_understood'}
        return {'ok': True, 'value': query['value'], 'queries': served + 1,
                'expected_from': 'tiny opaque snapshot count + 1'}

    def apply(self, query):
        self.state['served'] += 1
        return {'ok': True, 'queries': self.state['served']}

    def snapshot(self):
        # Opaque to the boot: no top-level provider/value/queries keys at all.
        return {'tiny_state': {'served': self.state['served'],
                               'hint': list(self.state['platform_hint'])}}

    def restore(self, snapshot):
        self.restore_invocations += 1
        if self.fail_restore:
            return {'ok': False, 'changed': False}
        inner = snapshot.get('tiny_state') if isinstance(snapshot, dict) else None
        served = inner.get('served') if isinstance(inner, dict) else None
        if type(served) is not int or served < 0:
            return {'ok': False, 'changed': False}
        changed = self.state['served'] != served
        self.state['served'] = served
        hint = inner.get('hint') if isinstance(inner, dict) else None
        if isinstance(hint, list) and hint:
            self.state['platform_hint'] = list(hint)
        return {'ok': True, 'changed': changed}

    def record(self):
        return {'provider': self.name, 'declared_effective_target':
                hex(self.state['platform_hint'][1]), 'known': True,
                'queries': self.state['served'],
                'provenance': 'tiny test provider (declared value)'}

    def value(self):
        return self.state['platform_hint'][1]


class RewrittenTargetProvider(model.DeclaredOld3dsEffectiveTargetProvider):
    """A wrong-target/expected provider used for the refusal tests."""

    def __init__(self, value=model.TARGET_NEW3DS, expected=None):
        super().__init__()
        self.declared_effective_target = value
        self.pinned_expected = expected

    def expected_post(self, query, before):
        if self.pinned_expected is not None:
            return {'ok': True, 'value': self.pinned_expected, 'queries': before['queries'] + 1}
        return super().expected_post(query, before)


def make_kernel(policy='old3ds-effective-target', provider=None, apt_init='application-first'):
    exh = build_exheader()
    process = k3.ProcessState.from_exheader(exh)
    kernel = k3.Kernel3DS('minimal-srv-connect', process_state=process,
                          thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
                          threading='create-preempt-core0',
                          srv_protocol='app-notifications', service_handles='apt-a',
                          apt_lock='get-lock-attr0', mutex_waits='apt-unlocked',
                          apt_init=apt_init, sync_objects='mutex-create-unlocked',
                          apt_target_platform=policy,
                          resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'))
    kernel.allocate_main_thread([])
    if provider is not None:
        backend_of(kernel).target_platform_provider = provider
    return kernel, exh, process


def backend_of(kernel) -> k3.APTServerService:
    value = kernel.service_registry['APT:A'].transport.server_backend
    assert isinstance(value, k3.APTServerService)
    return value


def make_runner(*, policy='old3ds-effective-target', provider=None, variant='normal',
                header=None, parameter=None, second_session=False, session=None,
                max_instructions=4000, apt_init='application-first'):
    kernel, exh, process = make_kernel(policy, provider, apt_init)
    if session is None:
        session = apt_session(kernel)
        if second_session:
            session = apt_session(kernel)
    body = build_body(session.handle, variant=variant,
                      header=model.REQUEST_HEADER if header is None else header,
                      parameter=parameter)
    layout = code_boot.build_layout(bytes(BODY_SIZE), code_boot.parse_exheader(exh),
                                    cro.parse_cro('/fixture.crs', build_crs()), None, process)
    runner = code_boot.Runner(layout, body, max_instructions, 128, 128, kernel)
    return kernel, runner, session


def counters_of(kernel, session) -> tuple:
    service = backend_of(kernel)
    return (session.requests_seen, service.requests_received, service.replies_sent,
            session.replies_sent, session.server_session.requests_serviced,
            kernel.sync_requests_answered)


def refusal_delta(before, after) -> tuple:
    """A refused APT request charges the SVC entry + the published refusal only."""
    return (after[0] - before[0], after[1] - before[1],
            tuple(after[2:]), tuple(before[2:]))


def records_of(run) -> list:
    section = run['apt_target_platform']
    assert section is not None
    return section['transactions']


def staged_pending(runner):
    """Run to the real SVC 0x32 and stop before the deferred engine transaction."""
    held = {}

    def capture(inner_runner, uc):
        held['runner'] = inner_runner
        return {'ok': False, 'reason': 'injected_deferred_pause',
                'terminal': True, 'guest_resumed': False,
                'transaction_committed': False, 'reply_sent': False}

    with mock.patch.object(boot, 'apply_transition', side_effect=capture):
        run = runner.run()
    pending = getattr(held['runner'], '_pending_apt_target_platform', None)
    assert pending is not None, run.get('stop_detail')
    return run, pending


class DeferredTransactionTests(unittest.TestCase):
    def test_svc_hook_is_read_only_and_the_transaction_commits_outside_the_engine(self):
        kernel, runner, session = make_runner()
        assert kernel.thread_state is not None and kernel.handles is not None
        ts = kernel.thread_state
        before = (counters_of(kernel, session), bytes(ts.kernel_written),
                  copy.deepcopy(ts.kernel_writes),
                  backend_of(kernel).target_platform_provider.snapshot())
        run, pending = staged_pending(runner)
        self.assertEqual(run['stop_category'], 'injected_deferred_pause')
        self.assertEqual(pending['kind'], model.KIND)
        self.assertIs(pending['plan'].committed, False)
        after_pause = (counters_of(kernel, session), bytes(ts.kernel_written),
                       copy.deepcopy(ts.kernel_writes),
                       backend_of(kernel).target_platform_provider.snapshot())
        self.assertEqual((after_pause[0][1:], *after_pause[1:]),
                         (before[0][1:], *before[1:]))
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 12)),
                         bytes.fromhex('00000101') + bytes(8))
        self.assertEqual(getattr(runner, 'apt_target_platform_calls', []), [])
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertTrue(outcome['ok'], outcome)
        self.assertIs(outcome['transaction_committed'], True)
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 12)),
                         bytes.fromhex('800001010000000000000000'))
        self.assertEqual(backend_of(kernel).target_platform_provider.record()['queries'], 1)

    def test_real_12b_wire_result_target_and_the_guests_own_out_store(self):
        kernel, runner, session = make_runner()
        assert kernel.thread_state is not None
        ts = kernel.thread_state
        before = counters_of(kernel, session)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'svc_unhandled')
        self.assertEqual(run['pc_at_stop'], STOP_PC)
        first, second = records_of(run)
        reply = first['reply']
        self.assertEqual(reply['wire_words'],
                         [hex(model.REPLY_HEADER), '0x0', '0x0'])
        self.assertEqual(model.REPLY_HEADER, 0x01010080)
        self.assertEqual(reply['byte_length'], 12)
        self.assertEqual(reply['readback_hex'], '800001010000000000000000')
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 12)),
                         bytes.fromhex('800001010000000000000000'))
        self.assertTrue(reply['request_span_overwritten_by_the_reply'])
        self.assertTrue(reply['reply_header_command_matches_request'])
        self.assertEqual(reply['normal_params_words'], 2)
        self.assertEqual(reply['translate_params_words'], 0)
        self.assertEqual(first['transport_result'], 0)
        self.assertEqual(first['service_result'], 0)
        self.assertEqual(first['effective_target'], 0)
        masks = first['masks']['post']
        self.assertEqual(masks['reply_guest_mask'], [1, 1, 1, 1] + [0] * 8)
        self.assertEqual(masks['reply_kernel_mask'], [1] * 12)
        self.assertEqual(list(ts.kernel_written[0x80:0x8C]), [1] * 12)
        self.assertEqual(list(ts.initialized[0x80:0x8C]), [1, 1, 1, 1] + [0] * 8)
        cpu = first['boundary_checks']['cpu_exact_two_register_delta']
        self.assertTrue(cpu)
        self.assertTrue(all(value is True for key, value in
                            first['boundary_checks'].items()
                            if key != 'stable_components'))
        self.assertTrue(all(first['boundary_checks']['stable_components'].values()))
        native = first['native_consumption']
        kinds = [entry['kind'] for entry in native['instructions']]
        self.assertEqual(kinds, ['svc_return', 'cmp', 'blt', 'stack_load',
                                 'target_read', 'guest_out_store',
                                 'stack_load_2', 'result_read', 'return'])
        self.assertEqual(native['instructions'][0]['bytes'], '1eff2fe1')
        self.assertEqual(native['instructions'][1]['pc'], CALLER_PC)
        self.assertEqual(native['instructions'][2]['condition'], 'LT')
        self.assertFalse(native['instructions'][2]['condition_true'])
        reads = {capture['kind']: capture for capture in native['reads']}
        self.assertEqual(set(reads), {'result_word', 'target_word'})
        self.assertEqual(reads['result_word']['address'], hex(ts.slot_base + 0x84))
        self.assertEqual(reads['result_word']['size'], 4)
        self.assertEqual(reads['result_word']['instruction_bytes'], '4068')
        self.assertEqual(reads['result_word']['state'], 'completed')
        self.assertEqual(reads['target_word']['address'], hex(ts.slot_base + 0x88))
        self.assertEqual(reads['target_word']['size'], 1)
        self.assertEqual(reads['target_word']['instruction_bytes'], '007a')
        self.assertEqual(reads['target_word']['state'], 'completed')
        self.assertTrue(native['word1_and_word2_reads_are_distinct'])
        store, = native['stores']
        self.assertEqual(store['address'], hex(OUT1))
        self.assertEqual(store['size'], 1)
        self.assertEqual(store['value'], 0)
        self.assertEqual(store['state'], 'completed')
        self.assertEqual(store['readback_hex'], '00')
        self.assertTrue(store['guest_store_confirmed'])
        self.assertTrue(native['proves_word2_reached_guest_memory'])
        self.assertEqual(bytes(runner.uc.mem_read(OUT1, 1)), bytes([0]))
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([SENTINEL_VALUE]))
        after = counters_of(kernel, session)
        for index in range(1, 5):
            self.assertEqual(after[index], before[index] + 2, (index, after, before))
        self.assertEqual(after[5], before[5] + 2)   # completion counter, one per query
        self.assertEqual(after[0], before[0] + 2)  # the SVC entry charged both requests
        self.assertEqual(session.server_session.bound_pid, 0xFFFFFFFF)
        self.assertEqual(record_bound.verify_operation(first)['ok'], True,
                         record_bound.verify_operation(first)['checks'])
        self.assertLess(record_bound.record_bytes(first), record_bound.MAX_RECORD_BYTES)
        self.assertEqual(second['provider']['applied']['queries'], 2)
        self.assertEqual(second['reply']['readback_hex'], '800001010000000000000000')
        self.assertEqual(bytes(runner.uc.mem_read(OUT2, 1)), bytes([0]))

    def test_provider_is_shared_by_a_second_apt_session_and_survives_a_close(self):
        kernel, exh, process = make_kernel()
        first_session = apt_session(kernel)
        second_session = apt_session(kernel)
        provider = backend_of(kernel).target_platform_provider
        self.assertIsInstance(provider, model.DeclaredOld3dsEffectiveTargetProvider)
        self.assertIsNot(first_session, second_session)
        # SM GetServiceHandle for a second APT:A session does not re-create the
        # provider: it is a shared member of the ONE backend object.
        self.assertIs(backend_of(kernel).target_platform_provider, provider)
        assert kernel.handles is not None
        kernel.handles.close(first_session.handle)
        self.assertIs(backend_of(kernel).target_platform_provider, provider)
        body = build_body(second_session.handle)
        layout = code_boot.build_layout(bytes(BODY_SIZE), code_boot.parse_exheader(exh),
                                        cro.parse_cro('/fixture.crs', build_crs()), None,
                                        process)
        runner = code_boot.Runner(layout, body, 4000, 128, 128, kernel)
        run = runner.run()
        records = records_of(run)
        self.assertEqual([entry['provider']['applied']['queries'] for entry in records], [1, 2])
        self.assertIs(backend_of(kernel).target_platform_provider, provider)
        self.assertEqual(provider.record()['queries'], 2)
        self.assertEqual(run['apt_target_platform']['provider']['queries'], 2)
        self.assertEqual(backend_of(kernel).target_platform_provider.record()['known'], True)


class TinyProviderTests(unittest.TestCase):
    def test_a_non_declared_provider_with_its_own_state_drives_the_real_transaction(self):
        tiny = TinyProvider()
        _kernel, runner, _session = make_runner(provider=tiny)
        run = runner.run()
        first = records_of(run)[0]
        self.assertEqual(first['provider']['name'], 'tiny-declared-old0')
        self.assertEqual(first['provider']['applied'], {'ok': True, 'queries': 1})
        self.assertEqual(first['effective_target'], 0)
        self.assertEqual(first['reply']['readback_hex'], '800001010000000000000000')
        self.assertEqual(tiny.state['served'], 2)
        self.assertTrue(all(first['boundary_checks']['stable_components'].values()))

    def test_tiny_provider_state_is_rolled_back_when_the_transaction_fails(self):
        tiny = TinyProvider()
        kernel, runner, session = make_runner(provider=tiny)
        before = counters_of(kernel, session)

        def boom(stage):
            if stage == 'mask_mark':
                raise RuntimeError('injected failure after the reply write')

        with mock.patch.object(boot, '_checkpoint', side_effect=boom):
            run = runner.run()
        self.assertEqual(run['stop_category'], 'apt_target_platform_transaction_rolled_back')
        self.assertIs(run['stop_detail']['transaction_committed'], False)
        self.assertTrue(run['stop_detail']['restoration_confirmed'])
        self.assertEqual(tiny.state['served'], 0)
        self.assertEqual(getattr(runner, 'apt_target_platform_calls', []), [])
        assert kernel.thread_state is not None
        self.assertEqual(bytes(runner.uc.mem_read(kernel.thread_state.slot_base + 0x80, 12)),
                         bytes.fromhex('00000101') + bytes(8))
        # requests_seen is charged by the accepted SVC entry, never by the
        # transaction; every completion counter must be back to its pre value.
        self.assertEqual(counters_of(kernel, session)[1:], before[1:])


class FailClosedTests(unittest.TestCase):
    def test_old_profile_without_the_flag_keeps_command_unimplemented(self):
        kernel, runner, session = make_runner(policy='none')
        before = counters_of(kernel, session)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['stop_detail']['reason'], 'apt_command_unimplemented')
        self.assertIsNone(run['apt_target_platform'])
        assert kernel.thread_state is not None
        self.assertEqual(bytes(runner.uc.mem_read(kernel.thread_state.slot_base + 0x80, 12)),
                         bytes.fromhex('00000101') + bytes(8))
        after = counters_of(kernel, session)
        self.assertEqual((after[0] - before[0], after[1] - before[1]), (1, 1))
        self.assertEqual(after[2:], before[2:])

    def test_the_default_fail_closed_provider_refuses_every_query(self):
        provider = model.FailClosedTargetPlatformProvider()
        kernel, runner, _session = make_runner(provider=provider)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['stop_detail']['reason'], 'apt_target_platform_unknown')
        self.assertFalse(run['stop_detail']['reply_sent'])
        assert kernel.thread_state is not None
        self.assertEqual(bytes(runner.uc.mem_read(kernel.thread_state.slot_base + 0x80, 12)),
                         bytes.fromhex('00000101') + bytes(8))
        self.assertEqual(provider.record()['queries'], 0)
        self.assertEqual(records_of(run), [])

    def test_another_apt_command_stays_unimplemented(self):
        kernel, runner, session = make_runner(header=0x01020000)
        before = counters_of(kernel, session)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['stop_detail']['reason'], 'apt_command_unimplemented')
        self.assertEqual(records_of(run), [])
        after = counters_of(kernel, session)
        self.assertEqual((after[0] - before[0], after[1] - before[1]), (1, 1))
        self.assertEqual(after[2:], before[2:])

    def test_a_normal_parameter_word_is_refused(self):
        kernel, runner, session = make_runner(header=0x01010040, parameter=0)
        before = counters_of(kernel, session)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['stop_detail']['reason'],
                         'apt_target_platform_request_shape_invalid')
        self.assertEqual(records_of(run), [])
        after = counters_of(kernel, session)
        self.assertEqual((after[0] - before[0], after[1] - before[1]), (1, 1))
        self.assertEqual(after[2:], before[2:])

    def test_a_non_old3ds_effective_target_is_refused(self):
        _kernel, runner, _session = make_runner(provider=RewrittenTargetProvider())
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['stop_detail']['reason'],
                         'apt_target_platform_target_not_supported')
        self.assertEqual(records_of(run), [])


class TransactionRefusalTests(unittest.TestCase):
    def _staged(self, **kwargs):
        kernel, runner, session = make_runner(**kwargs)
        return kernel, runner, session, staged_pending(runner)

    def test_a_same_value_provider_clone_is_a_stale_plan(self):
        kernel, runner, _session, (_run, pending) = self._staged()
        clone = copy.copy(pending['plan'].provider)
        backend_of(kernel).target_platform_provider = clone
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['reason'], 'stale_plan')
        self.assertIs(outcome['transaction_committed'], False)
        self.assertEqual(getattr(runner, 'apt_target_platform_calls', []), [])

    def test_a_same_value_container_clone_is_a_stale_plan(self):
        kernel, runner, _session, (_run, _pending) = self._staged()
        manager = kernel.thread_manager
        assert manager is not None
        manager.contexts = dict(manager.contexts)  # same values, different object
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['reason'], 'stale_plan')
        self.assertIn('containers.contexts', outcome.get('binding_failures', []))

    def test_a_replaced_handle_namespace_is_a_stale_plan(self):
        kernel, runner, _session, (_run, _pending) = self._staged()
        kernel.handles = k3.HandleTable(256)
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['reason'], 'stale_plan')

    def test_a_provider_whose_expectation_disagrees_is_refused_before_any_write(self):
        provider = RewrittenTargetProvider(value=model.TARGET_OLD3DS, expected=1)
        kernel, runner, session = make_runner(provider=provider)
        _run, pending = staged_pending(runner)
        before = (counters_of(kernel, session),
                  bytes(runner.uc.mem_read(pending['plan'].address, 12)),
                  provider.snapshot())
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['reason'], 'apt_target_platform_expected_mismatch')
        self.assertIs(outcome['transaction_committed'], False)
        self.assertEqual((counters_of(kernel, session),
                          bytes(runner.uc.mem_read(pending['plan'].address, 12)),
                          provider.snapshot()), before)


def boundary_state(kernel, runner, session) -> dict:
    """The full state a rollback must restore, read from the LIVE objects."""
    ts = kernel.thread_state
    backend = backend_of(kernel)
    assert ts is not None
    return {
        'counters': counters_of(kernel, session),
        'initialized': bytes(ts.initialized),
        'kernel_written': bytes(ts.kernel_written),
        'kernel_writes': copy.deepcopy(ts.kernel_writes),
        'provider': backend.target_platform_provider.snapshot(),
        'module': backend.screen_capture_post_permission,
        'reply_bytes': bytes(runner.uc.mem_read(ts.slot_base + 0x80, 12)),
        'records': list(getattr(runner, 'apt_target_platform_calls', [])),
        'cpu': boot.architecture_snapshot(runner.uc),
    }


class RollbackTests(unittest.TestCase):
    def _staged(self, **kwargs):
        kernel, runner, session = make_runner(**kwargs)
        _run, pending = staged_pending(runner)
        return kernel, runner, session, pending

    def _apply(self, runner, boom):
        with mock.patch.object(boot, '_checkpoint', side_effect=boom):
            return boot.apply_transition(runner, runner.uc)

    def test_a_failure_after_the_reply_write_rolls_everything_back(self):
        kernel, runner, session, _pending = self._staged()
        before = boundary_state(kernel, runner, session)

        def boom(stage):
            if stage == 'mask_mark':
                raise RuntimeError('injected failure after the reply write')

        outcome = self._apply(runner, boom)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertIs(outcome['transaction_committed'], False)
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertTrue(outcome['reply_bytes_restored'])
        self.assertTrue(outcome['provider_state_restored'])
        self.assertIs(outcome['cpu_restored'], True)
        self.assertIn(outcome['cpu_restore_verdict'],
                      ('verified_unchanged', 'verified_restored',
                       'verified_register_restore'))
        self.assertEqual(boundary_state(kernel, runner, session), before)

    def test_a_counter_tamper_is_caught_and_rolled_back(self):
        kernel, runner, session, _pending = self._staged()
        before = boundary_state(kernel, runner, session)

        def boom(stage):
            if stage == 'counter_sync_answered':
                backend_of(kernel).requests_received += 1  # an extra charge

        outcome = self._apply(runner, boom)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(boundary_state(kernel, runner, session), before)

    def test_the_neighbouring_apt_module_field_is_detected_and_restored(self):
        kernel, runner, session, _pending = self._staged()
        before = boundary_state(kernel, runner, session)

        def boom(stage):
            if stage == 'memory_write':
                backend_of(kernel).screen_capture_post_permission = 0

        outcome = self._apply(runner, boom)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        self.assertEqual(boundary_state(kernel, runner, session), before)

    def test_a_truncated_reply_write_is_caught_and_rolled_back(self):
        kernel, runner, session, _pending = self._staged(variant='preset_target_byte')
        before = boundary_state(kernel, runner, session)
        self.assertEqual(before['reply_bytes'],
                         bytes.fromhex('0000010100000000ff000000'))
        real = boot.write_reply_verified

        def short(uc, address, payload):
            return real(uc, address, payload[:8])

        with mock.patch.object(boot, 'write_reply_verified', side_effect=short):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(boundary_state(kernel, runner, session), before)

    def test_a_wrong_kernel_provenance_count_is_caught_and_rolled_back(self):
        kernel, runner, session, _pending = self._staged()
        before = boundary_state(kernel, runner, session)
        assert kernel.thread_state is not None
        real_record = kernel.thread_state.record_kernel_write

        def wrong(*args, **kwargs):
            real_record(*args, **kwargs)
            return 0  # a provenance count the source never produces

        with mock.patch.object(kernel.thread_state, 'record_kernel_write', side_effect=wrong):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(boundary_state(kernel, runner, session), before)

    def test_an_unverified_rollback_reports_unknown_not_false(self):
        _kernel, runner, _session, _pending = self._staged()

        def boom(stage):
            if stage == 'mask_mark':
                raise RuntimeError('injected failure')

        with mock.patch.object(boot, '_restore_state', return_value=(False, 'injected')):
            outcome = self._apply(runner, boom)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rollback_failed')
        self.assertIsNone(outcome['transaction_committed'])
        self.assertIsNone(outcome['reply_sent'])
        self.assertFalse(outcome['restoration_confirmed'])
        self.assertEqual(outcome['stage'], 'mask')
        self.assertTrue(outcome['exclusive_trust_revoked'])


class PostCommitObserverTests(unittest.TestCase):
    def test_a_changed_caller_instruction_stops_after_the_real_commit(self):
        kernel, runner, _session = make_runner(variant='wrong_cmp')
        run = runner.run()
        self.assertEqual(run['stop_category'],
                         'apt_target_platform_postcommit_observation_failed')
        detail = run['stop_detail']
        self.assertIs(detail['transaction_committed'], True)
        self.assertIs(detail['reply_sent'], True)
        self.assertEqual(detail['error_reason'], 'apt_target_platform_native_bytes_changed')
        assert kernel.thread_state is not None
        self.assertEqual(bytes(runner.uc.mem_read(kernel.thread_state.slot_base + 0x80, 12)),
                         bytes.fromhex('800001010000000000000000'))
        self.assertEqual(len(runner.apt_target_platform_calls), 1)
        # The post-commit category must NOT be an expected platform stop.
        self.assertNotIn('apt_target_platform_postcommit_observation_failed',
                         code_boot.PLATFORM_STOPS)

    def test_a_guest_that_never_reads_the_target_word_is_not_completed(self):
        kernel, runner, _session = make_runner(variant='no_target_read')
        run = runner.run()
        # The changed instruction is refused as soon as the engine reaches it...
        self.assertEqual(run['stop_category'],
                         'apt_target_platform_postcommit_observation_failed')
        self.assertEqual(run['stop_detail']['error_reason'],
                         'apt_target_platform_native_bytes_changed')
        # ...and the committed record still claims NO target read.
        first = records_of(run)[0]
        native = first['native_consumption']
        self.assertFalse(native['target_word_read_completed'])
        self.assertFalse(native['word1_and_word2_reads_are_distinct'])
        self.assertFalse(native['proves_word2_reached_guest_memory'])
        assert kernel.thread_state is not None
        self.assertEqual(native['target_word']['address'],
                         hex(kernel.thread_state.slot_base + 0x88))
        self.assertEqual(native['reads'], [])

    def test_reading_word1_as_if_it_were_word2_proves_nothing(self):
        _kernel, runner, _session = make_runner(variant='word1_as_word2')
        run = runner.run()
        self.assertEqual(run['stop_category'],
                         'apt_target_platform_postcommit_observation_failed')
        native = records_of(run)[0]['native_consumption']
        self.assertFalse(native['target_word_read_completed'])
        self.assertFalse(native['proves_word2_reached_guest_memory'])
        self.assertEqual(native['reads'], [])

    def test_a_different_continuation_is_refused_before_any_commit(self):
        kernel, runner, _session = make_runner(variant='wrong_continuation')
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['stop_detail']['reason'],
                         'apt_target_platform_unsupported_continuation')
        self.assertEqual(records_of(run), [])
        assert kernel.thread_state is not None
        self.assertEqual(bytes(runner.uc.mem_read(kernel.thread_state.slot_base + 0x80, 12)),
                         bytes.fromhex('00000101') + bytes(8))


class ReportAndCliTests(unittest.TestCase):
    def test_the_run_report_is_bounded_and_serializable(self):
        _kernel, runner, _session = make_runner()
        run = runner.run()
        for record in records_of(run):
            size = len(json.dumps(record).encode())
            self.assertLess(size, 65536)
            self.assertLess(size + record_bound.OBSERVER_HEADROOM_BYTES,
                            record_bound.MAX_RECORD_BYTES)
        self.assertEqual(run['apt_target_platform']['policy'],
                         'old3ds-effective-target')
        self.assertEqual(run['apt_target_platform']['record_byte_cap'], 64 * 1024)

def _no_platform_stop_added() -> bool:
    for name in ('apt_target_platform_transaction_rolled_back',
                 'apt_target_platform_transaction_rollback_failed',
                 'apt_target_platform_postcommit_observation_failed'):
        if name in code_boot.PLATFORM_STOPS:
            return False
    return True


class PlatformStopPinTests(unittest.TestCase):
    def test_no_new_platform_stop_was_added(self):
        self.assertTrue(_no_platform_stop_added())
        self.assertEqual(len(code_boot.PLATFORM_STOPS), 34)

    def test_the_public_interface_is_the_documented_one(self):
        for name in ('availability', 'query', 'expected_post', 'apply', 'snapshot',
                     'restore', 'record', 'value'):
            self.assertTrue(callable(getattr(model.TargetPlatformProvider, name, None)),
                            name)
        provider = model.provider_for_policy('old3ds-effective-target')
        self.assertIsInstance(provider, model.DeclaredOld3dsEffectiveTargetProvider)
        record = provider.record()
        for forbidden in ('is_new_3ds', 'new_3ds_mode_blocked', 'PTM_initialized'):
            self.assertNotIn(forbidden, record)


class RefusingFaultProvider(model.DeclaredOld3dsEffectiveTargetProvider):
    """Refuses with ``{'ok': False}`` AFTER (optionally) mutating real model state.

    Armed only after the read-only dispatch/hook prepare ran; the counter starts at
    zero on ``arm()`` so call 1 is the transaction's own re-validation and call 2 is
    the transaction's actual ``query`` stage under test.
    """

    def __init__(self, stage, fault):
        super().__init__()
        self.fault_stage = stage
        self.fault = fault
        self.armed = False
        self.armed_calls = 0
        self.restore_invocations = 0

    def arm(self):
        self.armed = True
        self.armed_calls = 0
        return self

    def query(self):
        result = super().query()
        if not self.armed:
            return result
        self.armed_calls += 1
        if self.fault_stage == 'query' and self.armed_calls >= 2:
            self.fault()
            return {'ok': True, 'known': False, 'value': None}
        return result

    def expected_post(self, query, before):
        result = super().expected_post(query, before)
        if self.armed and self.fault_stage == 'expected':
            self.fault()
            return {'ok': False}
        return result

    def restore(self, snapshot):
        self.restore_invocations += 1
        return super().restore(snapshot)


class RefusalScopeTests(unittest.TestCase):
    """A refusal is 'read-only' only when the WHOLE boundary is really unchanged."""

    def _run(self, stage, make_fault):
        holder = {}
        provider = RefusingFaultProvider(stage, lambda: make_fault(holder['kernel']))
        kernel, runner, session = make_runner(provider=provider)
        holder['kernel'] = kernel
        _run, _pending = staged_pending(runner)
        before = boundary_state(kernel, runner, session)
        provider.arm()
        outcome = boot.apply_transition(runner, runner.uc)
        return kernel, runner, session, before, provider, outcome

    def test_a_query_that_corrupts_the_apt_module_field_is_not_a_pure_refusal(self):
        def fault(kernel):
            backend_of(kernel).screen_capture_post_permission = 0x5A

        kernel, runner, session, before, _provider, outcome = self._run('query', fault)
        self.assertFalse(outcome.get('controlled_refusal', False))
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertIs(outcome['transaction_committed'], False)
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(outcome['provider_restore_invocations'], 1)
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        self.assertEqual(boundary_state(kernel, runner, session), before)

    def test_an_expectation_that_corrupts_the_apt_module_field_is_not_a_pure_refusal(self):
        def fault(kernel):
            backend_of(kernel).screen_capture_post_permission = 0x5A

        kernel, runner, session, before, _provider, outcome = self._run('expected', fault)
        self.assertFalse(outcome.get('controlled_refusal', False))
        self.assertEqual(outcome['stage'], 'expected')
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        self.assertEqual(boundary_state(kernel, runner, session), before)

    def test_a_query_that_rewrites_the_group_waiters_map_is_not_a_pure_refusal(self):
        def fault(kernel):
            manager = kernel.thread_manager
            assert manager is not None
            manager.backing_waiters['injected'] = {}

        kernel, runner, session, before, _provider, outcome = self._run('query', fault)
        self.assertFalse(outcome.get('controlled_refusal', False))
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        manager = kernel.thread_manager
        assert manager is not None
        self.assertNotIn('injected', manager.backing_waiters)
        self.assertEqual(boundary_state(kernel, runner, session), before)

    def test_a_refusal_that_really_changed_nothing_stays_exactly_free(self):
        kernel, runner, session, before, provider, outcome = self._run(
            'query', lambda kernel: None)
        self.assertTrue(outcome['controlled_refusal'])
        self.assertEqual(outcome['reason'], 'apt_target_platform_unknown')
        self.assertNotIn('restoration_confirmed', outcome)
        self.assertEqual(provider.restore_invocations, 0)
        self.assertEqual(outcome.get('provider_restore_invocations', 0), 0)
        self.assertEqual(boundary_state(kernel, runner, session), before)


class OpaqueSnapshotTests(unittest.TestCase):
    """The boot never reads inside ``snapshot()``; the count comes from ``record()``."""

    def test_the_tiny_snapshot_has_no_public_field_the_boot_could_peek_at(self):
        tiny = TinyProvider()
        snapshot = tiny.snapshot()
        for forbidden in ('provider', 'value', 'queries'):
            self.assertNotIn(forbidden, snapshot)
        self.assertEqual(set(snapshot), {'tiny_state'})
        self.assertEqual(tiny.record()['queries'], 0)
        self.assertEqual(tiny.record()['declared_effective_target'], '0x0')

    def test_an_opaque_snapshot_provider_commits_twice_with_standard_records(self):
        tiny = TinyProvider()
        _kernel, runner, _session = make_runner(provider=tiny)
        run = runner.run()
        records = records_of(run)
        self.assertEqual([entry['provider']['applied']['queries'] for entry in records],
                         [1, 2])
        self.assertEqual(tiny.state['served'], 2)
        self.assertEqual(tiny.restore_invocations, 0)
        self.assertEqual(run['apt_target_platform']['provider']['queries'], 2)
        self.assertEqual(records[1]['provider']['independent_expected'],
                         {'ok': True, 'value': 0, 'queries': 2,
                          'expected_from': 'tiny opaque snapshot count + 1'})

    def test_an_opaque_snapshot_undo_calls_restore_exactly_once(self):
        tiny = TinyProvider()
        kernel, runner, session = make_runner(provider=tiny)
        _run, _pending = staged_pending(runner)
        before = boundary_state(kernel, runner, session)

        def boom(stage):
            if stage == 'mask_mark':
                raise RuntimeError('injected failure after the reply write')

        with mock.patch.object(boot, '_checkpoint', side_effect=boom):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_target_platform_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertEqual(outcome['provider_restore_invocations'], 1)
        self.assertEqual(tiny.restore_invocations, 1)
        self.assertEqual(tiny.state['served'], 0)
        self.assertEqual(boundary_state(kernel, runner, session), before)


if __name__ == '__main__':
    unittest.main()
