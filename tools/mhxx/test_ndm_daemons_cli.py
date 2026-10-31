"""Whole-CLI runs for the ONE host-state-only NDM daemon command.

The guest harness is the accepted primary-cycle body (real ThreadManager /
Unicorn runner / ``code_boot.main``) with the REAL relocated
``OverrideDefaultDaemons`` wrapper (pinned bytes 0x12CAD0..0x12CAFC) appended
after the real ``srv: GetServiceHandle("ndm:u")`` helper.  The guest itself
loads reply word 1 (the service Result), stores it, derives a marker from it,
sends a SECOND identical command (proving the partial state is retained without
touching the unknown fields), then stops at an independent Thumb ``svc #0x7F``.

Only the fixture is test-side: the relocated session-handle pointer literal and
the generated guest bytes.  No original MHXX ``.code`` is read or run.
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
NDM_OUT = DATA + 0x118        # the real helper's out pointer (guest handle store)
RESULT_A = DATA + 0x120       # first Result the guest loads and stores
RESULT_B = DATA + 0x124       # second Result the guest loads and stores
MARKER = DATA + 0x128         # Result-derived marker stored by the guest
STAGE2 = TEXT + 0x700         # relocated REAL OverrideDefaultDaemons wrapper
THUMB = TEXT + 0x740          # Thumb caller stage (two calls + marker)
SUPERSET = 'apt-a-and-ndm-u'
AZAHAR = ndm_daemons_3ds.POLICY_AZAHAR_OVERRIDE_ALL_STATE
ORIGINAL_ASSIGN = ndm_daemons_3ds._assign_override

#: The REAL wrapper instruction words (pinned image, pc 0x12CAD0..0x12CAFC).
OVERRIDE_WORDS = (
    0xE92D4010,   # push {r4, lr}
    0xEE1D4F70,   # mrc p15,0,r4,c13,c0,3
    0xE59F1020,   # ldr r1,[pc,#0x20] = header literal
    0xE5A41080,   # str r1,[r4,#0x80]!  (header; r4 becomes TLS+0x80)
    0xE5840004,   # str r0,[r4,#4]     (mask parameter at TLS+0x84)
    0xE59F0018,   # ldr r0,[pc,#0x18] = session-handle pointer literal
    0xE5900000,   # ldr r0,[r0]        (the real ndm:u session handle)
    0xEF000032,   # svc #0x32          (deferred host-state-only transaction)
    0xE2001102,   # and r1, r0, #0x80000000
    0xE3510000,   # cmp r1, #0
    0xA5940004,   # ldrge r0, [r4, #4] (reply word 1 = service Result)
    0xE8BD8010,   # pop {r4, pc}
)
THUMB_WORDS = (
    0x200F,       # movs r0,#0xF
    0x4D06,       # ldr r5,[pc,#24] -> STAGE2
    0x47A8,       # blx r5
    0x4906,       # ldr r1,[pc,#24] -> RESULT_A
    0x6008,       # str r0,[r1]
    0x200F,       # movs r0,#0xF          (second identical request)
    0x4D03,       # ldr r5,[pc,#12] -> STAGE2
    0x47A8,       # blx r5
    0x4904,       # ldr r1,[pc,#16] -> RESULT_B
    0x6008,       # str r0,[r1]
    0x3001,       # adds r0,#1            (marker derived from the Result)
    0x4904,       # ldr r1,[pc,#16] -> MARKER
    0x6008,       # str r0,[r1]
    0xDF7F,       # svc #0x7F             independent marker stop
)


def generated_body(*, header: int = ndm_daemons_3ds.OVERRIDE_HEADER, mask: int = 0xF,
                   param_store: bool = True) -> bytes:
    """The accepted body + the REAL relocated OverrideDefaultDaemons wrapper."""
    body = bytearray(ndm_cli.generated_body(business=False))
    # The independent Thumb marker becomes the trampoline into our stage.
    struct.pack_into('<H', body, 0x35C, 0x4D06)
    struct.pack_into('<H', body, 0x35E, 0x47A8)
    struct.pack_into('<I', body, 0x378, THUMB | 1)
    words: list[int] = list(OVERRIDE_WORDS)
    if not param_store:
        words[4] = 0xE1A00000      # the param store is REMOVED (never written)
    for index, word in enumerate(words):
        struct.pack_into('<I', body, STAGE2 - TEXT + index * 4, word)
    # Only ONE literal is fixture data: the wrapper's firmware-global pointer
    # (relocated to the slot where the REAL helper stored the new handle).  The
    # header literal is the pinned 0x00140040 (or a deliberate wrong one).
    struct.pack_into('<II', body, STAGE2 - TEXT + 0x30, header, NDM_OUT)
    thumb: list[int] = list(THUMB_WORDS)
    thumb[0] = 0x2000 | (mask & 0xFF)
    thumb[5] = 0x2000 | (mask & 0xFF)
    for index, word in enumerate(thumb):
        struct.pack_into('<H', body, THUMB - TEXT + index * 2, word)
    struct.pack_into('<IIII', body, THUMB - TEXT + 0x1C, STAGE2, RESULT_A, RESULT_B,
                     MARKER)
    return bytes(body)


class TinyDaemonState:
    """A DIFFERENT internal state object (a nested dict, not NdmDaemonState)."""

    def __init__(self):
        self.model = {'epoch': 0, 'slots': {'daemon': 'unknown'}, 'trace': []}


class TinyController(ndm_daemons_3ds.DaemonController):
    """Non-Azahar backend that implements ONLY the standard controller contract.

    It is selected through the SAME wired RPC/policy (command 0x14/mask 0xF,
    ``azahar-override-all-state``) but keeps its own state shape and its own
    literal ``expected_after``.  Test-only: it is NOT a daemon implementation.
    """

    policy = AZAHAR
    implemented_commands = (0x14,)
    host_state_only = True

    def __init__(self):
        self.state = TinyDaemonState()

    def prepare(self, snapshot):
        if snapshot is None:
            return {'ok': False, 'reason': 'tiny_request_unreadable',
                    'detail': 'no snapshot'}
        header = snapshot.header
        words = snapshot.normal_words
        if (not header.known or header.value != ndm_daemons_3ds.OVERRIDE_HEADER
                or len(snapshot.translate_words) or len(words) != 1
                or not words[0].known or words[0].value != 0xF):
            return {'ok': False, 'reason': 'tiny_request_not_supported',
                    'detail': 'tiny backend only serves 0x14/0xF'}
        return {'ok': True, 'kind': ndm_daemons_3ds.KIND_OVERRIDE,
                'command_id': 0x14, 'mask': 0xF, 'param': 0xF,
                'header': ndm_daemons_3ds.OVERRIDE_HEADER, 'normal_words': 1,
                'translate_words': 0, 'request_byte_count': 8,
                'request_bytes': bytes.fromhex('400014000f000000'),
                'reply_words': (ndm_daemons_3ds.OVERRIDE_HEADER, 0),
                'command_label': 'tiny backend command 0x14',
                'host_state_only': True, 'real_daemon_process': False,
                'network_io': False}

    def apply(self, decision):
        self.state.model['epoch'] += 1
        self.state.model['slots']['daemon'] = 'ready'
        self.state.model['trace'].append({'tiny': True,
                                          'counter_after': self.state.model['epoch']})
        record = self.record()
        return {'record': record, 'counter': record['commands_applied'],
                'changed_fields': ['tiny_epoch', 'tiny_mode'], 'host_state_only': True}

    def expected_after(self, decision, before_record):
        # LITERAL, independent of apply(); only the tiny backend's own delta.
        expected = copy.deepcopy(before_record)
        counter = before_record['commands_applied']
        expected['fields']['tiny_epoch'] = before_record['fields']['tiny_epoch'] + 1
        expected['fields']['tiny_mode'] = 'ready'
        expected['knownness']['tiny_epoch'] = 'tiny backend state'
        expected['knownness']['tiny_mode'] = 'tiny backend state'
        expected['known_fields'] = ['tiny_epoch', 'tiny_mode']
        expected['unknown_fields'] = []
        expected['commands_applied'] = counter + 1
        expected['last_application'] = {'tiny': True, 'counter_after': counter + 1}
        return expected

    def record(self):
        return {'policy': self.policy,
                'host_state_only': True,
                'initialized': False,
                'real_daemon_process': False,
                'network_io': False,
                'fields': {'tiny_epoch': self.state.model['epoch'],
                           'tiny_mode': self.state.model['slots']['daemon']},
                'knownness': {'tiny_epoch': 'tiny backend state',
                              'tiny_mode': 'tiny backend state'},
                'known_fields': ['tiny_epoch', 'tiny_mode'],
                'unknown_fields': [],
                'commands_applied': self.state.model['epoch'],
                'last_application': (self.state.model['trace'][-1]
                                     if self.state.model['trace'] else None),
                'implemented_commands': [0x14],
                'command_label': 'tiny backend command 0x14',
                'source': 'test-only tiny daemon controller (NOT a daemon)',
                'note': 'host-state-only test double behind the standard contract'}

    def business_rpc_record(self):
        return {'implemented_command_ids': [0x14], 'host_state_only': True,
                'tiny_backend': True}

    def snapshot(self):
        return copy.deepcopy(self.state.model)

    def restore(self, snapshot):
        self.state.model.clear()
        self.state.model.update(copy.deepcopy(snapshot))


def _install_tiny(kernel) -> None:
    """Replace the wired controller with the tiny backend (same policy/RPC)."""
    backend = kernel.ndm_backend
    tiny = TinyController()
    backend.daemon_controller = tiny
    backend.daemon_state = tiny.state
    backend.commands_implemented = tuple(tiny.implemented_commands)
    backend.known_command_labels = {'20': 'tiny backend command 0x14'}


def run_cli(root: Path, *, daemons: str = AZAHAR, service_handles: str = SUPERSET,
            header: int = ndm_daemons_3ds.OVERRIDE_HEADER, mask: int = 0xF,
            param_store: bool = True, checkpoint=None, checkpoint_stage=None,
            observe=None, seed=None, mutator=None, corrupt_expected=None,
            tiny: bool = False) -> dict:
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                  data=(DATA, 1, 0x1000), bss=0x60,
                                  kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    (root / 'code').write_bytes(generated_body(header=header, mask=mask,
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

    class Capturing(ndm_cli.NdmPreseedRunner):
        def setup(self):
            super().setup()
            captured['runner'] = self
            if tiny:
                _install_tiny(self.kernel)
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
        patchers.append(mock.patch.object(ndm_daemons_3ds, '_assign_override',
                                          side_effect=mutator))
    if corrupt_expected is not None:
        patchers.append(mock.patch.object(ndm_daemons_3ds.AzaharStateOnlyBackend,
                                          'expected_after',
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
        for name, address in (('A', RESULT_A), ('B', RESULT_B), ('M', MARKER)):
            slots[name] = int.from_bytes(bytes(uc.mem_read(address, 4)), 'little')
        assert runner is not None and runner.kernel is not None
        thread_state = runner.kernel.thread_state
        assert thread_state is not None
        slots['tls'] = bytes(uc.mem_read(thread_state.slot_base + 0x80, 8))
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': report, 'trace': trace, 'slots': slots,
            'report_path': report_path, 'trace_path': trace_path}


def execution(report: dict) -> dict:
    return report['execution']


class PositiveHostStateOnlyCliTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp())
        self.result = run_cli(self.root)
        self.report = self.result['report']
        assert self.report is not None

    def test_exit_zero_with_the_independent_marker_stop(self):
        self.assertEqual(self.result['exit'], 0, self.result['stderr'])
        self.assertEqual(self.result['stderr'], '')
        self.assertEqual(execution(self.report)['stop_category'], 'svc_unhandled')
        self.assertTrue(execution(self.report)['stop_is_expected_platform_stop'])

    def test_two_real_transactions_commit_with_the_exact_source_assignment(self):
        transactions = self.report['ndm_daemons']['transactions']
        self.assertEqual(len(transactions), 2)
        first, second = transactions
        for txn in transactions:
            self.assertTrue(txn['committed'])
            self.assertTrue(txn['host_state_only'])
            self.assertFalse(txn['real_daemon_process'])
            self.assertFalse(txn['network_io'])
            self.assertTrue(txn['boundary']['exact_expected_post'])
            self.assertTrue(txn['boundary']['daemon_exact'])
            self.assertTrue(txn['boundary']['checks']['cpu_exact'])
            self.assertEqual(txn['command']['id'], '0x14')
            self.assertEqual(txn['command']['header'], '0x140040')
            self.assertEqual(txn['command']['param_mask'], '0xf')
            self.assertEqual(txn['command']['label'],
                             'host-state-only OverrideDefaultDaemons')
            self.assertTrue(txn['command']['unsupported_commands_are_refused'])
            self.assertEqual(txn['reply']['wire_words'], ['0x140040', '0x0'])
            self.assertEqual(txn['reply']['payload_hex'], '4000140000000000')
            self.assertEqual(txn['transport']['r0_after'], 0)
            self.assertEqual(txn['counters']['completion_charged_once'], True)
            self.assertEqual(txn['counters']['requests_seen'][0],
                             txn['counters']['requests_seen'][1])
        self.assertEqual(first['state']['default_daemon_mask'], [None, 0xF])
        self.assertEqual(first['state']['daemon_mask'], [None, 0xF])
        self.assertEqual(first['state']['daemon_status'], [[None] * 4, [1, 1, 1, 1]])
        self.assertEqual(first['state']['status_idle_value'], 1)
        self.assertEqual(first['state']['applied_counter'], [0, 1])
        self.assertEqual(second['state']['default_daemon_mask'], [0xF, 0xF])
        self.assertEqual(second['state']['daemon_status'], [[1] * 4, [1] * 4])
        self.assertEqual(second['state']['applied_counter'], [1, 2])
        self.assertEqual(second['state']['unknown_fields_after'],
                         list(ndm_daemons_3ds.UNKNOWN_AFTER_OVERRIDE))
        still_none = second['state']['unknown_fields_still_none']
        self.assertEqual(still_none[0], [None, None, None, None])
        self.assertEqual(still_none[1:], [None] * (len(still_none) - 1))
        self.assertFalse(first['state']['initialized'])
        self.assertFalse(first['state']['hardware_observed'])
        self.assertIsNone(first['state']['daemon_process'])
        self.assertIsNone(first['state']['network'])

    def test_the_guest_itself_loads_the_reply_and_derives_the_marker(self):
        # The guest stores the two Result words it loaded itself and the marker
        # it derived (Result + 1); the host never wrote these slots.
        self.assertEqual(self.result['slots']['A'], 0)
        self.assertEqual(self.result['slots']['B'], 0)
        self.assertEqual(self.result['slots']['M'], 1)
        for txn in self.report['ndm_daemons']['transactions']:
            observer = txn['observers'][0]
            self.assertEqual([item['role'] for item in observer['instructions']],
                             ['transport_result_test', 'transport_mask_test',
                              'reply_word1_load', 'reply_word1_load_completed',
                              'caller_return'])
            self.assertEqual(observer['native_execution_witness'],
                             'real_continuation_and_reply_read_and_caller_return_confirmed')
            self.assertTrue(observer['all_code_bytes_match_pinned_continuation'])
            self.assertTrue(observer['dataloads_are_real_mem_reads'])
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
            self.assertEqual(observer['instructions'][4]['memread_hook_count'] <
                             observer['instructions'][4]['hook_count'], True)

    def test_records_are_bounded_and_the_controller_state_is_consistent(self):
        controller = self.report['ndm_daemons']['controller']
        self.assertEqual(controller['policy'], AZAHAR)
        self.assertTrue(controller['host_state_only'])
        self.assertEqual(controller['commands_applied'], 2)
        self.assertEqual(controller['fields']['daemon_mask'], 0xF)
        self.assertEqual(controller['fields']['daemon_status'], [1, 1, 1, 1])
        self.assertEqual(controller['fields']['suspend_counters'], [None] * 4)
        for txn in self.report['ndm_daemons']['transactions']:
            size = len(json.dumps(txn).encode())
            self.assertEqual(txn['serialized_bytes'], size)
            self.assertLess(size, 65536)
            self.assertLess(txn['serialized_bytes'] + 512, 65536)
        self.assertLessEqual(self.report['ndm_daemons']['count'], 8)
        self.assertEqual(self.report['ndm_daemons']['observer_bindings_open'], 0)

    def test_stdout_states_host_state_only_explicitly(self):
        self.assertIn('host-state-only OverrideDefaultDaemons', self.result['stdout'])
        self.assertIn('host_state_only=True real_daemon_process=False network_io=False',
                      self.result['stdout'])
        self.assertIn('no daemon process', self.result['stdout'])
        self.assertNotIn('daemon implementation succeeded', self.result['stdout'])

    def test_session_binding_is_explicit_and_not_fabricated(self):
        binding = self.report['ndm_daemons']['session_binding']
        self.assertEqual(binding['srv_session_pid_bound'], 16)
        self.assertIn('NOT an NDM binding', binding['srv_session_pid_bound_source'])
        self.assertEqual(binding['new_ndm_server_bound'], '0xffffffff')
        self.assertTrue(binding['new_ndm_server_bound_is_unbound'])
        self.assertEqual(binding['new_ndm_server_session_count'], 1)
        self.assertFalse(binding['new_pid_binding_created'])
        self.assertEqual(binding['deprecated_alias']['field'],
                         'ndm_service.transactions[*].pair.server_pid_bound')
        self.assertIn('NOT the ndm:u server session',
                      binding['deprecated_alias']['meaning'])
        self.assertIn('new_pid_binding_created=False', self.result['stdout'])
        self.assertIn('srv_session_pid_bound=16', self.result['stdout'])

    def test_the_published_platform_stop_set_is_untouched(self):
        self.assertEqual(code_boot.PLATFORM_STOPS,
                         frozenset(reporting.PINNED_PLATFORM_STOPS))
        self.assertEqual(len(code_boot.PLATFORM_STOPS), 34)


class RefusalCliTest(unittest.TestCase):
    def _run(self, **kwargs):
        root = Path(tempfile.mkdtemp())
        result = run_cli(root, **kwargs)
        return result, result['report'] or {}

    def test_default_policy_refuses_every_business_command(self):
        result, report = self._run(daemons='none')
        self.assertEqual(result['exit'], 0, result['stderr'])
        self.assertEqual(execution(report)['stop_category'], 'srv_ipc_failclosed')
        detail = execution(report)['stop_detail']
        self.assertEqual(detail['reason'], 'ndm_command_unimplemented')
        self.assertFalse(detail['reply_sent'])
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        controller = report['ndm_daemons']['controller']
        self.assertFalse(controller['initialized'])
        self.assertIsNone(controller['fields'])
        self.assertIn('no daemon mask/status', controller['policy'])
        # The TLS request bytes are exactly what the guest wrote: no reply.
        self.assertEqual(result['slots']['tls'],
                         struct.pack('<II', 0x00140040, 0xF))

    def test_any_non_f_mask_is_refused_before_state(self):
        for mask in (0xE, 0x1F, 0x0):
            result, report = self._run(mask=mask)
            self.assertEqual(result['exit'], 0, result['stderr'])
            detail = execution(report)['stop_detail']
            self.assertEqual(detail['reason'], 'ndm_override_mask_not_supported',
                             f'mask {mask:#x}')
            self.assertEqual(report['ndm_daemons']['transactions'], [])
            self.assertIsNone(report['ndm_daemons']['controller']['fields']
                              ['daemon_mask'])
            self.assertEqual(result['slots']['tls'],
                             struct.pack('<II', 0x00140040, mask))

    def test_another_command_id_is_refused(self):
        result, report = self._run(header=0x00150040)
        self.assertEqual(result['exit'], 0, result['stderr'])
        detail = execution(report)['stop_detail']
        self.assertEqual(detail['reason'], 'ndm_command_not_host_state_supported')
        self.assertEqual(detail['header']['command_id'], 0x15)
        self.assertEqual(report['ndm_daemons']['transactions'], [])

    def test_a_wrong_request_shape_is_refused(self):
        result, report = self._run(header=0x00140080)   # 2 normal words declared
        self.assertEqual(result['exit'], 0, result['stderr'])
        self.assertEqual(execution(report)['stop_detail']['reason'],
                         'ndm_command_not_host_state_supported')
        self.assertEqual(report['ndm_daemons']['transactions'], [])

    def test_a_missing_dependency_is_a_tool_error_with_no_report(self):
        root = Path(tempfile.mkdtemp())
        result = run_cli(root, service_handles='apt-a')
        self.assertEqual(result['exit'], 2)
        self.assertFalse(result['report_path'].exists())
        self.assertFalse(result['trace_path'].exists())
        self.assertIn('tool error: --ndm-daemons azahar-override-all-state requires',
                      result['stderr'])
        self.assertNotIn('implicitly enabled', result['stdout'])


class InternalFailureCliTest(unittest.TestCase):
    def _run(self, **kwargs):
        root = Path(tempfile.mkdtemp())
        result = run_cli(root, **kwargs)
        return result, result['report'] or {}

    def test_a_counter_tamper_after_the_write_rolls_back_completely(self):
        def tamper(runner):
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
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['commands_applied'], 0)
        self.assertIsNone(controller['fields']['daemon_mask'])
        # The reply bytes are the guest's own request again; nothing was kept.
        self.assertEqual(result['slots']['tls'],
                         struct.pack('<II', 0x00140040, 0xF))

    def test_a_commit_refusal_rolls_back_before_any_second_write(self):
        def refuse(runner):
            runner._pending_ndm_daemons_forced = True

        with mock.patch.object(ndm_daemons_boot, '_commit_override',
                               return_value={'ok': False, 'reason': 'forced'}):
            result, report = self._run(checkpoint=refuse,
                                       checkpoint_stage='model_snapshot')
        self.assertEqual(result['exit'], 2)
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rolled_back')
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        self.assertIsNone(report['ndm_daemons']['controller']['fields']['daemon_mask'])

    def test_a_replaced_peer_root_is_never_attested_as_restored(self):
        def foreign(runner):
            manager = runner.kernel.thread_manager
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
        self.assertEqual(report['ndm_daemons']['transactions'], [])

    def test_a_post_commit_observer_failure_stops_without_rolling_back(self):
        def forced(runner, uc, pc, size, binding, observer):
            raise ndm_daemons_boot._ObserverIdentityError('forced_observer_identity')

        result, report = self._run(observe=forced)
        self.assertEqual(result['exit'], 2)
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_postcommit_observation_failed')
        detail = execution(report)['stop_detail']
        self.assertTrue(detail['transaction_committed'])
        self.assertTrue(detail['guest_resumed'])
        self.assertEqual(detail['reason'], 'forced_observer_identity')
        # The commit is REAL and is NOT rolled back: the state stays applied and
        # the bounded record stays published, marked as an incomplete witness.
        transactions = report['ndm_daemons']['transactions']
        self.assertEqual(len(transactions), 1)
        self.assertIn('incomplete_reason', transactions[0]['observers'][0])
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['commands_applied'], 1)
        self.assertEqual(controller['fields']['daemon_mask'], 0xF)


class IndependentRejectionCliTest(unittest.TestCase):
    """A defective LIVE mutator must be caught by the INDEPENDENT expectation."""

    def _run(self, **kwargs):
        root = Path(tempfile.mkdtemp())
        result = run_cli(root, **kwargs)
        return result, result['report'] or {}

    def _assert_rejected(self, result, report, *, suspended_seed=False):
        self.assertEqual(result['exit'], 2, result['stderr'])
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rolled_back')
        detail = execution(report)['stop_detail']
        self.assertFalse(detail['transaction_committed'])
        self.assertTrue(detail['restoration_confirmed'])
        self.assertIn('daemon', detail.get('original_error') or '')
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['commands_applied'], 0)
        self.assertIsNone(controller['fields']['daemon_mask'])
        self.assertEqual(controller['fields']['daemon_status'], [None] * 4)
        if suspended_seed:
            self.assertEqual(controller['fields']['suspend_counters'],
                             [None, 2, None, None])
        else:
            self.assertEqual(controller['fields']['suspend_counters'],
                             [None, None, None, None])

    def test_wrong_idle_value_is_caught_by_the_independent_expectation(self):
        def wrong_idle(fields, knownness, counter, mask):
            new_counter, last = ORIGINAL_ASSIGN(fields, knownness, counter, mask)
            fields['daemon_status'][0] = 0        # Idle must be 1
            return new_counter, last

        result, report = self._run(mutator=wrong_idle)
        self._assert_rejected(result, report)

    def test_a_dropped_mask_bit_is_caught_by_the_independent_expectation(self):
        def dropped_bit(fields, knownness, counter, mask):
            new_counter, last = ORIGINAL_ASSIGN(fields, knownness, counter, mask)
            fields['daemon_mask'] = 0x7
            return new_counter, last

        result, report = self._run(mutator=dropped_bit)
        self._assert_rejected(result, report)

    def test_an_overwritten_known_counter_is_caught_and_restored(self):
        def seed(kernel):
            state = kernel.ndm_backend.daemon_controller.state
            state.fields['suspend_counters'][1] = 2
            state.knownness['suspend_counters'][1] = 'seeded known counter 2'

        def overwrite(fields, knownness, counter, mask):
            new_counter, last = ORIGINAL_ASSIGN(fields, knownness, counter, mask)
            fields['suspend_counters'][1] = 0     # must be retained as 2
            return new_counter, last

        result, report = self._run(seed=seed, mutator=overwrite)
        self._assert_rejected(result, report, suspended_seed=True)

    def test_a_corrupted_expectation_still_checks_the_actual_state(self):
        def corrupt(decision, before_record):
            expected = copy.deepcopy(before_record)
            expected['fields']['daemon_mask'] = 0x7      # wrong expectation
            expected['commands_applied'] = before_record['commands_applied'] + 1
            expected['last_application'] = {'corrupted': True}
            return expected

        result, report = self._run(corrupt_expected=corrupt)
        # The actual state was still compared: the mismatch rolls the transaction
        # back instead of accepting the (correct) live state.
        self._assert_rejected(result, report)


class ReplaceableBackendCliTest(unittest.TestCase):
    """A non-Azahar backend with a DIFFERENT state object works through the seam."""

    def _run(self, **kwargs):
        root = Path(tempfile.mkdtemp())
        result = run_cli(root, tiny=True, **kwargs)
        return result, result['report'] or {}

    def test_tiny_backend_commits_through_the_standard_contract(self):
        result, report = self._run()
        self.assertEqual(result['exit'], 0, result['stderr'])
        transactions = report['ndm_daemons']['transactions']
        self.assertEqual(len(transactions), 2)
        for txn in transactions:
            self.assertTrue(txn['committed'])
            self.assertTrue(txn['boundary']['exact_expected_post'])
            self.assertTrue(txn['boundary']['daemon_exact'])
            self.assertEqual(txn['observer_roles'] if 'observer_roles' in txn else
                             [item['role'] for item in
                              (txn['observers'][0]['instructions'])],
                             ['transport_result_test', 'transport_mask_test',
                              'reply_word1_load', 'reply_word1_load_completed',
                              'caller_return'])
        first, second = transactions
        self.assertEqual(first['state']['fields_after'],
                         {'tiny_epoch': 1, 'tiny_mode': 'ready'})
        self.assertEqual(second['state']['fields_after'],
                         {'tiny_epoch': 2, 'tiny_mode': 'ready'})
        self.assertEqual(first['state']['applied_counter'], [0, 1])
        self.assertEqual(first['state']['changed_fields'], ['tiny_epoch', 'tiny_mode'])
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['fields'], {'tiny_epoch': 2, 'tiny_mode': 'ready'})
        self.assertEqual(controller['commands_applied'], 2)
        self.assertTrue(controller['host_state_only'])
        self.assertEqual(controller['policy'], AZAHAR)
        # The wired RPC/policy is the same; only the injected backend differs.
        self.assertIn('applied=2', result['stdout'])

    def test_tiny_backend_undo_restores_its_own_state_object(self):
        def tamper(runner):
            runner.kernel.ndm_backend.daemon_controller.state.model['epoch'] += 5

        result, report = self._run(checkpoint=tamper, checkpoint_stage='model')
        self.assertEqual(result['exit'], 2, result['stderr'])
        self.assertEqual(execution(report)['stop_category'],
                         'ndm_daemons_transaction_rolled_back')
        detail = execution(report)['stop_detail']
        self.assertTrue(detail['restoration_confirmed'])
        self.assertEqual(report['ndm_daemons']['transactions'], [])
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['fields'], {'tiny_epoch': 0,
                                                'tiny_mode': 'unknown'})
        self.assertEqual(controller['commands_applied'], 0)


if __name__ == '__main__':
    unittest.main()
