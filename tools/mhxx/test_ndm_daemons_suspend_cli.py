"""Whole-CLI runs for the explicit counter-zero NDM policy.

The guest is the accepted ``test_ndm_daemons_cli`` harness (real generated
guest, real ``Kernel3DS``/``ThreadManager``/Unicorn runner and
``code_boot.main``) with TWO relocated copies of the pinned ndm:u wrapper:

    command 0x14 (header 0x00140040, param 0xF)
      -> the guest itself loads reply word 1 (Result 0) and derives a marker
    command 0x06 (header 0x00060040, param 0x6)
      -> the guest itself loads reply word 1 (Result 0) and derives a marker
    -> an independent Thumb ``svc #0x7F`` platform stop

The two wrappers are byte-identical to the pinned image (the 0x06 entry is
``pc 0x12CA94..0x12CAC4`` with trap ``0x12CAB0`` and continuation ``0x12CAB4``;
the 0x14 entry is ``0x12CAD0..0x12CAFC``); only the relocated session-handle
pointer literal and the generated guest bytes are test-side.  No original MHXX
``.code`` is read or run.
"""
from __future__ import annotations

import contextlib
import copy
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import code_boot
import ndm_daemons_3ds
import ndm_daemons_boot
import test_apt_primary_cycle_cli_positive as base
import test_code_boot_reporting as reporting
import test_ndm_service_cli_positive as ndm_cli
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER

TEXT, RODATA, DATA = base.TEXT, base.RODATA, base.DATA
NDM_OUT = DATA + 0x118          # the real helper's out slot (holds the ndm handle)
RESULT = (DATA + 0x120, DATA + 0x128)
MARKER = (DATA + 0x124, DATA + 0x12C)
OVERRIDE_AT = TEXT + 0x700      # relocated REAL 0x14 wrapper
SUSPEND_AT = TEXT + 0x740       # relocated REAL 0x06 wrapper
THUMB = TEXT + 0x790            # Thumb caller stage (two calls + two markers)
STRIDE = 0x40
SUPERSET = 'apt-a-and-ndm-u'
#: The REAL observer/expectation entry points, captured BEFORE any test patches
#: them, so a filtered fault injection can still run the genuine implementation.
REAL_OBSERVE = ndm_daemons_boot._observe_continuation
COUNTER_ZERO = ndm_daemons_3ds.POLICY_AZAHAR_COUNTER_ZERO_STATE
OLD = ndm_daemons_3ds.POLICY_AZAHAR_OVERRIDE_ALL_STATE
#: (wrapper header literal, guest parameter) pairs, in call order.
DEFAULT_CALLS = ((ndm_daemons_3ds.OVERRIDE_HEADER, 0xF),
                 (ndm_daemons_3ds.SUSPEND_HEADER, 0x6))

#: The REAL wrapper instruction words (pinned image, 0x12CA94/0x12CAD0 prologue,
#: trap, and the 0x12CAB4/0x12CAF0 continuation -- the same 12 words for BOTH
#: commands; only the header literal differs).
WRAPPER_WORDS = (
    0xE92D4010,   # push {r4, lr}
    0xEE1D4F70,   # mrc p15,0,r4,c13,c0,3
    0xE59F1020,   # ldr r1,[pc,#0x20] = header literal
    0xE5A41080,   # str r1,[r4,#0x80]!  (header; r4 becomes TLS+0x80)
    0xE5840004,   # str r0,[r4,#4]     (parameter at TLS+0x84)
    0xE59F0018,   # ldr r0,[pc,#0x18] = session-handle pointer literal
    0xE5900000,   # ldr r0,[r0]        (the real ndm:u session handle)
    0xEF000032,   # svc #0x32          (deferred host-state-only transaction)
    0xE2001102,   # and r1, r0, #0x80000000
    0xE3510000,   # cmp r1, #0
    0xA5940004,   # ldrge r0, [r4, #4] (reply word 1 = service Result)
    0xE8BD8010,   # pop {r4, pc}
)


def _movs(imm8: int) -> int:
    return 0x2000 | (imm8 & 0xFF)


def _ldr(rt: int, instr_offset: int, pool_offset: int) -> int:
    base_pc = (instr_offset + 4) & ~3
    delta = pool_offset - base_pc
    assert 0 <= delta <= 1020 and delta % 4 == 0, (instr_offset, pool_offset)
    return 0x4800 | (rt << 8) | (delta // 4)


def _thumb_words(calls, wrappers) -> tuple[list[int], list[int]]:
    """The Thumb caller: two calls, two guest-stored Results and two markers."""
    per_call = 8                      # halfwords per call
    count = per_call * len(calls) + 1  # + the final unsupported svc
    pool_offset = (count * 2 + 3) & ~3
    words: list[int] = []
    literals: list[int] = []
    for index, call in enumerate(calls):
        first = index * per_call * 2
        literal = len(literals)
        words.append(_movs(call[1]))
        words.append(_ldr(5, first + 2, pool_offset + literal * 4))
        words.append(0x47A8)                                   # blx r5
        words.append(_ldr(1, first + 6, pool_offset + (literal + 1) * 4))
        words.append(0x6008)                                   # str r0,[r1]
        words.append(0x3001)                                   # adds r0,#1
        words.append(_ldr(1, first + 12, pool_offset + (literal + 2) * 4))
        words.append(0x6008)
        literals += [wrappers[index], RESULT[index], MARKER[index]]
    words.append(0xDF7F)                                       # svc #0x7F stop
    return words, literals


def generated_body(calls=DEFAULT_CALLS, *, wrapper_headers=None,
                   param_store=None) -> bytes:
    """The accepted body + the relocated wrapper(s) and the Thumb caller."""
    body = bytearray(ndm_cli.generated_body(business=False))
    # The independent Thumb marker of the accepted body becomes our trampoline.
    struct.pack_into('<H', body, 0x35C, 0x4D06)
    struct.pack_into('<H', body, 0x35E, 0x47A8)
    struct.pack_into('<I', body, 0x378, THUMB | 1)
    wrappers = [OVERRIDE_AT + index * STRIDE for index in range(len(calls))]
    headers = wrapper_headers or [call[0] for call in calls]
    stores = param_store if param_store is not None else [True] * len(calls)
    for index, address in enumerate(wrappers):
        words: list[int] = list(WRAPPER_WORDS)
        if not stores[index]:
            words[4] = 0xE1A00000      # the param store is REMOVED (never written)
        for position, word in enumerate(words):
            struct.pack_into('<I', body, address - TEXT + position * 4, word)
        # The only fixture data: the header literal and the relocated pointer.
        struct.pack_into('<II', body, address - TEXT + 0x30, headers[index], NDM_OUT)
    words, literals = _thumb_words(calls, wrappers)
    for index, word in enumerate(words):
        struct.pack_into('<H', body, THUMB - TEXT + index * 2, word)
    pool = ((len(words) * 2 + 3) & ~3)
    for index, literal in enumerate(literals):
        struct.pack_into('<I', body, THUMB - TEXT + pool + index * 4, literal)
    return bytes(body)


class Caller(ndm_cli.NdmPreseedRunner):
    """Disclosed fixture: the accepted pre-seed (one real bound srv: session)."""


def run_cli(root: Path, *, daemons: str = COUNTER_ZERO, calls=DEFAULT_CALLS,
            wrapper_headers=None, param_store=None, service_handles: str = SUPERSET,
            checkpoint=None, checkpoint_stage=None, observe=None, seed=None,
            mutator=None, corrupt_expected=None) -> dict:
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                  data=(DATA, 1, 0x1000), bss=0x60,
                                  kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    (root / 'code').write_bytes(generated_body(calls, wrapper_headers=wrapper_headers,
                                               param_store=param_store))
    (root / 'exheader').write_bytes(bytes(exh))
    (root / 'crs').write_bytes(make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1),
                                        (DATA, 0x1060, 2)], bss_size=0x60))
    flags = list(base.BASE_FLAGS)
    flags[flags.index('--service-handles') + 1] = service_handles
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
    args += ['--ndm-daemons', daemons]
    out, err = io.StringIO(), io.StringIO()
    captured: dict = {}

    class Capturing(Caller):
        def setup(self):
            super().setup()
            captured['runner'] = self
            assert self.kernel is not None and self.kernel.ndm_backend is not None
            controller = self.kernel.ndm_backend.daemon_controller
            captured['birth'] = copy.deepcopy(controller.record())
            if seed is not None:
                seed(self.kernel)

    def injected(name: str) -> None:
        if checkpoint is not None and checkpoint_stage == name:
            checkpoint(captured.get('runner'))

    patchers = [mock.patch.object(code_boot, 'Runner', Capturing),
                mock.patch.object(ndm_daemons_boot, '_checkpoint', side_effect=injected)]
    if observe is not None:
        patchers.append(mock.patch.object(ndm_daemons_boot, '_observe_continuation',
                                          side_effect=observe))
    if mutator is not None:
        patchers.append(mock.patch.object(ndm_daemons_3ds, '_assign_suspend',
                                          side_effect=mutator))
    if corrupt_expected is not None:
        patchers.append(mock.patch.object(
            ndm_daemons_3ds.AzaharCounterZeroStateBackend, 'expected_after',
            side_effect=corrupt_expected))
    with contextlib.ExitStack() as stack:
        for patcher in patchers:
            stack.enter_context(patcher)
        stack.enter_context(contextlib.redirect_stdout(out))
        stack.enter_context(contextlib.redirect_stderr(err))
        code = code_boot.main(args)
    report_path, trace_path = root / 'out/report.json', root / 'out/trace.json'
    report = json.loads(report_path.read_text()) if report_path.exists() else None
    trace = json.loads(trace_path.read_text()) if trace_path.exists() else None
    runner = captured.get('runner')
    uc = runner.uc if runner is not None else None
    slots = {}
    if uc is not None:
        for index, address in enumerate(RESULT):
            slots[f'result{index}'] = int.from_bytes(bytes(uc.mem_read(address, 4)),
                                                     'little')
        for index, address in enumerate(MARKER):
            slots[f'marker{index}'] = int.from_bytes(bytes(uc.mem_read(address, 4)),
                                                     'little')
        assert runner is not None and runner.kernel is not None
        thread_state = runner.kernel.thread_state
        assert thread_state is not None
        slots['tls'] = bytes(uc.mem_read(thread_state.slot_base + 0x80, 8))
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': report, 'trace': trace, 'slots': slots, 'birth': captured.get('birth'),
            'report_path': report_path, 'trace_path': trace_path}


def execution(report: dict) -> dict:
    return report['execution']


class PositiveCounterZeroCliTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(tempfile.mkdtemp())
        cls.result = run_cli(cls.root)
        cls.report = cls.result['report']

    def test_exit_zero_with_the_independent_marker_stop(self):
        self.assertIsNotNone(self.report)
        self.assertEqual(self.result['exit'], 0, self.result['stderr'])
        self.assertEqual(self.result['stderr'], '')
        self.assertEqual(execution(self.report)['stop_category'], 'svc_unhandled')
        self.assertTrue(execution(self.report)['stop_is_expected_platform_stop'])

    def test_the_controller_is_born_with_known_zero_counters(self):
        birth = self.result['birth']
        self.assertEqual(birth['policy'], COUNTER_ZERO)
        self.assertEqual(birth['fields']['suspend_counters'], [0, 0, 0, 0])
        self.assertEqual(birth['known_fields'], ['suspend_counters'])
        self.assertEqual(birth['commands_applied'], 0)
        self.assertEqual(birth['birth_policy'], ndm_daemons_3ds.COUNTER_ZERO_BIRTH_POLICY)
        self.assertIsNone(birth['fields']['default_daemon_mask'])
        self.assertIsNone(birth['fields']['daemon_status'][0])
        self.assertEqual(self.result['slots']['tls'],
                         bytes.fromhex('4000060000000000'))

    def test_two_real_transactions_with_the_exact_source_assignment(self):
        transactions = self.report['ndm_daemons']['transactions']
        self.assertEqual(len(transactions), 2)
        override, suspend = transactions
        self.assertEqual(override['kind'], 'ndm_override_default_daemons')
        self.assertEqual(suspend['kind'], 'ndm_suspend_daemons')
        for txn in transactions:
            self.assertTrue(txn['committed'])
            self.assertTrue(txn['host_state_only'])
            self.assertFalse(txn['real_daemon_process'])
            self.assertFalse(txn['network_io'])
            self.assertTrue(txn['boundary']['exact_expected_post'])
            self.assertTrue(txn['boundary']['daemon_exact'])
            self.assertTrue(txn['boundary']['checks']['cpu_exact'])
            self.assertTrue(txn['command']['unsupported_commands_are_refused'])
            self.assertEqual(txn['reply']['written_and_readback_verified'], True)
            self.assertEqual(txn['transport']['r0_after'], 0)
            self.assertEqual(txn['counters']['completion_charged_once'], True)
            self.assertEqual(txn['counters']['requests_seen'][0],
                             txn['counters']['requests_seen'][1])
        self.assertEqual(override['command']['id'], '0x14')
        self.assertEqual(override['command']['header'], '0x140040')
        self.assertEqual(override['command']['param_mask'], '0xf')
        self.assertEqual(override['reply']['wire_words'], ['0x140040', '0x0'])
        self.assertEqual(override['reply']['payload_hex'], '4000140000000000')
        self.assertEqual(suspend['command']['id'], '0x6')
        self.assertEqual(suspend['command']['header'], '0x60040')
        self.assertEqual(suspend['command']['param_mask'], '0x6')
        self.assertEqual(suspend['command']['label'], 'host-state-only SuspendDaemons')
        self.assertEqual(suspend['reply']['wire_words'], ['0x60040', '0x0'])
        self.assertEqual(suspend['reply']['payload_hex'], '4000060000000000')
        self.assertEqual(suspend['command']['request_hex'], '4000060006000000')

    def test_the_state_transition_is_exact_and_untouched_values_are_conserved(self):
        override, suspend = self.report['ndm_daemons']['transactions']
        self.assertEqual(override['state']['default_daemon_mask'], [None, 0xF])
        self.assertEqual(override['state']['daemon_mask'], [None, 0xF])
        self.assertEqual(override['state']['daemon_status'], [[None] * 4, [1, 1, 1, 1]])
        self.assertEqual(override['state']['suspend_counters'],
                         [[0, 0, 0, 0], [0, 0, 0, 0]])
        self.assertEqual(suspend['state']['default_daemon_mask'], [0xF, 0xF])
        self.assertEqual(suspend['state']['daemon_mask'], [0xF, 0x9])
        self.assertEqual(suspend['state']['daemon_status'], [[1, 1, 1, 1], [1, 3, 3, 1]])
        self.assertEqual(suspend['state']['suspend_counters'],
                         [[0, 0, 0, 0], [0, 1, 1, 0]])
        self.assertEqual(suspend['state']['status_idle_value'], 1)
        self.assertEqual(suspend['state']['birth_policy'],
                         ndm_daemons_3ds.COUNTER_ZERO_BIRTH_POLICY)
        self.assertEqual(override['state']['applied_counter'], [0, 1])
        self.assertEqual(suspend['state']['applied_counter'], [1, 2])
        self.assertEqual(suspend['state']['changed_fields'],
                         ['daemon_mask', 'daemon_status', 'suspend_counters'])
        for txn in (override, suspend):
            self.assertEqual(txn['state']['unknown_fields_after'],
                             list(ndm_daemons_3ds.UNKNOWN_AFTER_COUNTER_ZERO))
            self.assertFalse(txn['state']['initialized'])
            self.assertFalse(txn['state']['hardware_observed'])
            self.assertIsNone(txn['state']['daemon_process'])
            self.assertIsNone(txn['state']['network'])
        last = suspend['state']['last_application']
        self.assertEqual(last['command_id'], 0x06)
        self.assertEqual(last['param_mask'], 0x6)
        self.assertEqual(last['applied_mask'], 0x9)
        self.assertEqual(last['default_daemon_mask_used'], 0xF)
        self.assertEqual(last['status_indices_set_suspended'], [1, 2])
        self.assertEqual(last['suspend_counter_values_after'], [1, 1])
        self.assertTrue(last['first_suspend_only'])
        self.assertFalse(last['resumed'])

    def test_the_guest_itself_loads_both_replies_and_derives_the_markers(self):
        self.assertEqual(self.result['slots']['result0'], 0)
        self.assertEqual(self.result['slots']['result1'], 0)
        self.assertEqual(self.result['slots']['marker0'], 1)
        self.assertEqual(self.result['slots']['marker1'], 1)
        for txn in self.report['ndm_daemons']['transactions']:
            observer = txn['observers'][0]
            self.assertEqual([item['role'] for item in observer['instructions']],
                             ['transport_result_test', 'transport_mask_test',
                              'reply_word1_load', 'reply_word1_load_completed',
                              'caller_return'])
            self.assertEqual(observer['native_execution_witness'],
                             'real_continuation_and_reply_read_and_caller_return_confirmed')
            capture = observer['dataloads'][0]['captures'][0]
            self.assertEqual(capture['writer_verified'], True)
            self.assertEqual(capture['value'], 0)
            self.assertEqual(capture['word_index_in_reply'], 1)
            self.assertEqual(capture['destination_register'], 'r0')
            self.assertTrue(capture['destination_holds_the_read_value'])
            self.assertEqual(capture['instruction_bytes'], '040094a5')
            first = observer['instructions'][0]
            self.assertEqual(first['r0_transport_result'], 0)
            self.assertEqual(first['architecture_sha256'],
                             first['committed_final_cpu_sha256'])

    def test_records_are_bounded_and_the_controller_state_is_final(self):
        controller = self.report['ndm_daemons']['controller']
        self.assertEqual(controller['policy'], COUNTER_ZERO)
        self.assertEqual(controller['commands_applied'], 2)
        self.assertEqual(controller['fields']['default_daemon_mask'], 0xF)
        self.assertEqual(controller['fields']['daemon_mask'], 0x9)
        self.assertEqual(controller['fields']['daemon_status'], [1, 3, 3, 1])
        self.assertEqual(controller['fields']['suspend_counters'], [0, 1, 1, 0])
        self.assertEqual(controller['birth_policy'],
                         ndm_daemons_3ds.COUNTER_ZERO_BIRTH_POLICY)
        for txn in self.report['ndm_daemons']['transactions']:
            size = len(json.dumps(txn).encode())
            self.assertEqual(txn['serialized_bytes'], size)
            self.assertLess(size, 65536)
            self.assertLess(txn['serialized_bytes'] + 512, 65536)
        self.assertLessEqual(self.report['ndm_daemons']['count'], 8)
        self.assertEqual(self.report['ndm_daemons']['observer_bindings_open'], 0)

    def test_stdout_states_the_host_state_only_scope(self):
        self.assertIn('host-state-only OverrideDefaultDaemons', self.result['stdout'])
        self.assertIn('host-state-only SuspendDaemons', self.result['stdout'])
        self.assertIn('host_state_only=True real_daemon_process=False network_io=False',
                      self.result['stdout'])
        self.assertIn('birth_policy=azahar-counter-zero-startup-state',
                      self.result['stdout'])
        self.assertIn('no daemon process', self.result['stdout'])
        self.assertNotIn('daemon implementation succeeded', self.result['stdout'])

    def test_session_binding_is_still_explicit(self):
        binding = self.report['ndm_daemons']['session_binding']
        self.assertEqual(binding['srv_session_pid_bound'], 16)
        self.assertEqual(binding['new_ndm_server_bound'], '0xffffffff')
        self.assertFalse(binding['new_pid_binding_created'])

    def test_the_published_platform_stop_set_is_untouched(self):
        self.assertEqual(code_boot.PLATFORM_STOPS,
                         frozenset(reporting.PINNED_PLATFORM_STOPS))
        self.assertEqual(len(code_boot.PLATFORM_STOPS), 34)


class RefusalCliTest(unittest.TestCase):
    def _run(self, **kwargs):
        root = Path(tempfile.mkdtemp())
        result = run_cli(root, **kwargs)
        return result, result['report'] or {}

    def _refused(self, result, report, reason):
        self.assertEqual(result['exit'], 0, result['stderr'])
        self.assertEqual(execution(report)['stop_category'], 'srv_ipc_failclosed')
        detail = execution(report)['stop_detail']
        self.assertEqual(detail['reason'], reason)
        self.assertFalse(detail['reply_sent'])
        return detail

    def test_the_default_policy_still_refuses_every_business_command(self):
        result, report = self._run(daemons='none')
        detail = self._refused(result, report, 'ndm_command_unimplemented')
        self.assertEqual(detail['implemented_commands'], [])
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        self.assertIsNone(report['ndm_daemons']['controller']['fields'])
        self.assertEqual(result['slots']['tls'], bytes.fromhex('400014000f000000'))

    def test_the_old_policy_refuses_command_6_and_never_widens(self):
        result, report = self._run(daemons=OLD, calls=(DEFAULT_CALLS[1],))
        self._refused(result, report, 'ndm_command_not_host_state_supported')
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        self.assertEqual(report['ndm_daemons']['controller']['fields']
                         ['suspend_counters'], [None, None, None, None])
        # After a real 0x14 the OLD policy still refuses 0x06 (no implicit widening)
        # and the first transaction stays committed.
        result, report = self._run(daemons=OLD)
        detail = self._refused(result, report, 'ndm_command_not_host_state_supported')
        self.assertEqual(detail['header']['command_id'], 0x6)
        self.assertEqual(len(report['ndm_daemons']['transactions']), 1)
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['fields']['daemon_mask'], 0xF)
        self.assertEqual(controller['fields']['suspend_counters'],
                         [None, None, None, None])
        self.assertEqual(result['slots']['marker0'], 1)
        self.assertEqual(result['slots']['result1'], 0)   # the guest never loaded it

    def test_a_suspend_without_the_0x14_prestate_is_refused(self):
        result, report = self._run(calls=(DEFAULT_CALLS[1],))
        self._refused(result, report, 'ndm_suspend_default_mask_unknown')
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        self.assertEqual(report['ndm_daemons']['controller']['fields']
                         ['suspend_counters'], [0, 0, 0, 0])

    def test_another_suspend_mask_is_refused_before_state(self):
        for mask in (0xF, 0x7, 0x0, 0xE, 0x1F):
            calls = ((ndm_daemons_3ds.SUSPEND_HEADER, mask),)
            result, report = self._run(calls=calls)
            self._refused(result, report, 'ndm_suspend_mask_not_supported')
            self.assertEqual(report['ndm_daemons']['transactions'], [])

    def test_an_unwritten_suspend_parameter_is_never_treated_as_a_mask(self):
        # The wrapper's param store is REMOVED: the TLS parameter word is whatever
        # the previous guest store left there (here the ndm:u name bytes), so it is
        # NOT the source bit mask and must never be coerced into one.
        calls = ((ndm_daemons_3ds.SUSPEND_HEADER, 0x6),)
        result, report = self._run(calls=calls, param_store=(False,))
        detail = self._refused(result, report, 'ndm_suspend_mask_not_supported')
        self.assertNotEqual(detail.get('param_mask'), 0x6)
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        # Command 0x14 with no written parameter word is refused the same way.
        result, report = self._run(calls=(DEFAULT_CALLS[0],), param_store=(False,))
        self._refused(result, report, 'ndm_override_mask_not_supported')
        self.assertEqual(result['slots']['tls'][:4], bytes.fromhex('40001400'))
        self.assertNotEqual(result['slots']['tls'][4:], bytes.fromhex('0f000000'))

    def test_another_command_id_is_refused(self):
        calls = ((0x00150040, 0xF,),)
        result, report = self._run(calls=calls)
        detail = self._refused(result, report, 'ndm_command_not_host_state_supported')
        self.assertEqual(detail['header']['command_id'], 0x15)
        self.assertEqual(detail['implemented_commands'], [0x14, 0x6])
        self.assertEqual(report['ndm_daemons']['transactions'], [])

    def _seeded(self, index, value, provenance):
        def seed(kernel):
            assert kernel.ndm_backend is not None
            state = kernel.ndm_backend.daemon_controller.state
            state.fields['suspend_counters'][index] = value
            state.knownness['suspend_counters'][index] = provenance
        return seed

    def test_unknown_nonzero_and_overflowing_selected_counters_are_refused(self):
        cases = ((None, 'unknown', 'ndm_suspend_counter_unknown'),
                 (3, 'seeded known 3', 'ndm_suspend_counter_not_first_suspend'),
                 (0xFFFFFFFF, 'seeded known max', 'ndm_suspend_counter_overflow'))
        for value, provenance, reason in cases:
            result, report = self._run(seed=self._seeded(1, value, provenance))
            self._refused(result, report, reason)
            self.assertEqual(len(report['ndm_daemons']['transactions']), 1)
            controller = report['ndm_daemons']['controller']
            self.assertEqual(controller['fields']['suspend_counters'][1], value)
            # The refused suspend left the post-0x14 state untouched.
            self.assertEqual(controller['fields']['daemon_mask'], 0xF)
            self.assertEqual(controller['fields']['daemon_status'], [1, 1, 1, 1])

    def test_a_missing_dependency_is_a_tool_error_with_no_report(self):
        root = Path(tempfile.mkdtemp())
        result = run_cli(root, service_handles='apt-a')
        self.assertEqual(result['exit'], 2)
        self.assertFalse(result['report_path'].exists())
        self.assertFalse(result['trace_path'].exists())
        self.assertIn('tool error: --ndm-daemons azahar-counter-zero-state requires',
                      result['stderr'])
        self.assertNotIn('implicitly enabled', result['stdout'])


class InternalFailureCliTest(unittest.TestCase):
    def _run(self, **kwargs):
        root = Path(tempfile.mkdtemp())
        result = run_cli(root, **kwargs)
        return result, result['report'] or {}

    @staticmethod
    def _after_override(runner) -> bool:
        return bool(getattr(runner, 'ndm_daemons_records', ()))

    def test_a_counter_tamper_in_the_suspend_transaction_rolls_back(self):
        def tamper(runner):
            if self._after_override(runner):
                assert runner.kernel is not None and runner.kernel.ndm_backend is not None
                backend = runner.kernel.ndm_backend
                backend.daemon_controller.state.commands_applied += 5

        result, report = self._run(checkpoint=tamper, checkpoint_stage='model')
        self.assertEqual(result['exit'], 2, result['stderr'])
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rolled_back')
        detail = execution(report)['stop_detail']
        self.assertFalse(detail['transaction_committed'])
        self.assertTrue(detail['restoration_confirmed'])
        self.assertTrue(detail['reply_bytes_restored'])
        self.assertTrue(detail['cpu_restored'])
        self.assertEqual(len(report['ndm_daemons']['transactions']), 1)
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['commands_applied'], 1)
        self.assertEqual(controller['fields']['daemon_mask'], 0xF)
        self.assertEqual(controller['fields']['daemon_status'], [1, 1, 1, 1])
        self.assertEqual(controller['fields']['suspend_counters'], [0, 0, 0, 0])

    def test_a_defective_suspend_mutator_rolls_back_the_whole_transaction(self):
        original = ndm_daemons_3ds._assign_suspend

        def wrong_mask(fields, knownness, counter, bit_mask):
            new_counter, last = original(fields, knownness, counter, bit_mask)
            fields['daemon_mask'] = 0xF
            return new_counter, last

        result, report = self._run(mutator=wrong_mask)
        self.assertEqual(result['exit'], 2, result['stderr'])
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rolled_back')
        detail = execution(report)['stop_detail']
        self.assertTrue(detail['restoration_confirmed'])
        self.assertIn('daemon', detail.get('original_error') or '')
        self.assertEqual(len(report['ndm_daemons']['transactions']), 1)
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['fields']['daemon_mask'], 0xF)
        self.assertEqual(controller['fields']['daemon_status'], [1, 1, 1, 1])
        self.assertEqual(controller['fields']['suspend_counters'], [0, 0, 0, 0])
        self.assertEqual(result['slots']['marker1'], 0)   # the guest never ran it

    def test_an_unselected_status_write_is_caught_and_rolled_back(self):
        original = ndm_daemons_3ds._assign_suspend

        def wrong_slot(fields, knownness, counter, bit_mask):
            new_counter, last = original(fields, knownness, counter, bit_mask)
            fields['daemon_status'][0] = 3
            return new_counter, last

        result, report = self._run(mutator=wrong_slot)
        self.assertEqual(result['exit'], 2)
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rolled_back')
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['fields']['daemon_status'], [1, 1, 1, 1])

    def test_a_destroyed_expectation_still_compares_the_actual_state(self):
        def corrupt(decision, before_record):
            if decision.get('kind') != ndm_daemons_3ds.KIND_SUSPEND:
                return ndm_daemons_3ds.expected_record_after(before_record)
            expected = copy.deepcopy(before_record)
            expected['fields']['daemon_mask'] = 0xF
            expected['commands_applied'] = before_record['commands_applied'] + 1
            expected['last_application'] = {'corrupted': True}
            return expected

        result, report = self._run(corrupt_expected=corrupt)
        self.assertEqual(result['exit'], 2)
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rolled_back')
        self.assertTrue(execution(report)['stop_detail']['restoration_confirmed'])
        self.assertEqual(len(report['ndm_daemons']['transactions']), 1)

    def test_a_same_valued_controller_clone_is_never_attested_as_intact(self):
        def clone(runner):
            if not self._after_override(runner):
                return
            assert runner.kernel is not None and runner.kernel.ndm_backend is not None
            backend = runner.kernel.ndm_backend
            original = backend.daemon_controller
            state = ndm_daemons_3ds.NdmDaemonState(
                policy=original.policy, source=original.state.source,
                suspend_counters_zero=True)
            state.fields = copy.deepcopy(original.state.fields)
            state.knownness = copy.deepcopy(original.state.knownness)
            state.commands_applied = original.state.commands_applied
            clone_controller = ndm_daemons_3ds.AzaharCounterZeroStateBackend()
            clone_controller.state = state
            backend.daemon_controller = clone_controller
            backend.daemon_state = state

        result, report = self._run(checkpoint=clone, checkpoint_stage='apply_entry')
        self.assertEqual(result['exit'], 2, result['stderr'])
        detail = execution(report)['stop_detail']
        # The equal-valued clone is detected by identity AFTER the recovery capture,
        # so the transaction is contained but the recovery boundary can never be
        # attested: committed/restored are unknown (None/False), never True.
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rollback_failed')
        self.assertIsNone(detail['transaction_committed'])
        self.assertFalse(detail['restoration_confirmed'])
        self.assertTrue(detail['roots_restored'])
        self.assertIn('object:controller', detail['original_error'])
        self.assertEqual(len(report['ndm_daemons']['transactions']), 1)
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['fields']['daemon_mask'], 0xF)
        self.assertEqual(controller['fields']['suspend_counters'], [0, 0, 0, 0])
        self.assertEqual(controller['fields']['daemon_status'], [1, 1, 1, 1])

    def test_a_same_valued_state_clone_is_never_attested_as_intact(self):
        def clone(runner):
            if not self._after_override(runner):
                return
            assert runner.kernel is not None and runner.kernel.ndm_backend is not None
            backend = runner.kernel.ndm_backend
            controller = backend.daemon_controller
            state = ndm_daemons_3ds.NdmDaemonState(
                policy=controller.policy, source=controller.state.source,
                suspend_counters_zero=True)
            state.fields = copy.deepcopy(controller.state.fields)
            state.knownness = copy.deepcopy(controller.state.knownness)
            state.commands_applied = controller.state.commands_applied
            state.last_application = copy.deepcopy(controller.state.last_application)
            controller.state = state
            backend.daemon_state = state

        result, report = self._run(checkpoint=clone, checkpoint_stage='apply_entry')
        self.assertEqual(result['exit'], 2)
        detail = execution(report)['stop_detail']
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rollback_failed')
        self.assertIsNone(detail['transaction_committed'])
        self.assertFalse(detail['restoration_confirmed'])
        self.assertIn('object:daemon_state', detail['original_error'])
        self.assertEqual(len(report['ndm_daemons']['transactions']), 1)

    def test_a_replaced_peer_root_is_never_attested_as_restored(self):
        def foreign(runner):
            if not self._after_override(runner):
                return
            assert runner.kernel is not None
            manager = runner.kernel.thread_manager
            assert manager is not None
            single = [tid for tid, wait in manager.waits.items()
                      if not getattr(wait, 'backings', None)]
            tid = (single or list(manager.contexts))[0]
            manager.contexts[tid] = copy.copy(manager.contexts[tid])

        result, report = self._run(checkpoint=foreign, checkpoint_stage='apply_entry')
        self.assertEqual(result['exit'], 2)
        detail = execution(report)['stop_detail']
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rollback_failed')
        self.assertIsNone(detail['transaction_committed'])
        self.assertFalse(detail['restoration_confirmed'])

    def test_a_post_commit_observer_failure_in_the_suspend_stops_honestly(self):
        def forced(runner, uc, pc, size, binding, observer):
            if binding['plan']['kind'] != ndm_daemons_3ds.KIND_SUSPEND:
                return REAL_OBSERVE(runner, uc, pc, size, binding, observer)
            raise ndm_daemons_boot._ObserverIdentityError('forced_suspend_observer')

        result, report = self._run(observe=forced)
        self.assertEqual(result['exit'], 2)
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_postcommit_observation_failed')
        detail = execution(report)['stop_detail']
        self.assertTrue(detail['transaction_committed'])
        self.assertTrue(detail['guest_resumed'])
        self.assertEqual(detail['reason'], 'forced_suspend_observer')
        transactions = report['ndm_daemons']['transactions']
        self.assertEqual(len(transactions), 2)
        self.assertIn('incomplete_reason', transactions[1]['observers'][0])
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['commands_applied'], 2)
        self.assertEqual(controller['fields']['daemon_mask'], 0x9)
        self.assertEqual(controller['fields']['daemon_status'], [1, 3, 3, 1])
        self.assertEqual(controller['fields']['suspend_counters'], [0, 1, 1, 0])


if __name__ == '__main__':
    unittest.main()
