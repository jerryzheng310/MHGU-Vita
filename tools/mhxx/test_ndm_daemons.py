"""Unit tests for the replaceable host-state-only NDM daemon controller.

These tests do NOT execute a guest: they pin (a) the replaceable
``DaemonController`` seam, (b) the exact pinned-source assignment of command
``0x14`` with mask ``0xF`` and the knownness conservation of every other field,
and (c) the fail-closed request validation (type/shape/header/mask).  The real
whole-CLI transaction is covered by ``test_ndm_daemons_cli``.
"""
from __future__ import annotations

import copy
import inspect
import unittest
from pathlib import Path
from unittest import mock

import kernel_3ds
import ndm_daemons_3ds as daemons
import ndm_service_3ds
import srv_ipc

EXHEADER = Path(__file__).resolve().parents[2] / 'references/repacks/3ds_pack/decrypted/exheader.bin'


def snapshot(header: int = daemons.OVERRIDE_HEADER, words=(daemons.OVERRIDE_ALL_MASK,),
             word_known: bool = True, translate: int = 0) -> srv_ipc.RequestSnapshot:
    base = 0x1FF82080
    return srv_ipc.RequestSnapshot(
        base, 256, srv_ipc.IpcWord('header', 0, base, True, header),
        tuple(srv_ipc.IpcWord('normal', i, base + 4 + 4 * i, word_known,
                              None if not word_known else value)
              for i, value in enumerate(words)),
        tuple(srv_ipc.IpcWord('translate', i, base + 4 + 4 * len(words) + 4 * i, True, 0)
              for i in range(translate)))


class ControllerForTests(unittest.TestCase):
    def test_default_policy_is_the_fail_closed_backend(self):
        controller = daemons.controller_for(daemons.POLICY_NONE)
        self.assertIsInstance(controller, daemons.FailClosedBackend)
        self.assertIsNone(controller.state)
        self.assertEqual(controller.prepare(snapshot()), {
            'ok': False, 'reason': 'ndm_command_unimplemented',
            'detail': ('ndm:u business RPC is not modeled: registration + session '
                       'lifecycle only; no reply, Result code, daemon state or '
                       'completion is fabricated'),
            'command_id': 0x14, 'implemented_commands': [],
            'ndm_daemons_policy': 'none'})
        self.assertEqual(controller.record(), dict(ndm_service_3ds.DAEMON_STATE))
        self.assertEqual(controller.business_rpc_record(), dict(ndm_service_3ds.BUSINESS_RPC))
        with self.assertRaises(RuntimeError):
            controller.apply({'ok': True})

    def test_unknown_policy_is_a_hard_error(self):
        with self.assertRaises(ValueError):
            daemons.controller_for('daemon-process')
        with self.assertRaises(ValueError):
            daemons.controller_for('')

    def test_azahar_policy_only_supports_the_one_command(self):
        controller = daemons.controller_for(daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE)
        self.assertIsInstance(controller, daemons.AzaharStateOnlyBackend)
        self.assertEqual(controller.policy, 'azahar-override-all-state')
        self.assertEqual(controller.implemented_commands, (0x14,))
        self.assertTrue(controller.host_state_only)
        record = controller.record()
        self.assertEqual(record['policy'], 'azahar-override-all-state')
        self.assertFalse(record['initialized'])
        self.assertTrue(record['host_state_only'])
        self.assertFalse(record['real_daemon_process'])
        self.assertFalse(record['network_io'])
        self.assertIsNone(record['fields']['default_daemon_mask'])
        self.assertIsNone(record['fields']['daemon_mask'])
        self.assertEqual(record['fields']['daemon_status'], [None] * 4)
        self.assertEqual(record['fields']['suspend_counters'], [None] * 4)
        for field in ('exclusive', 'lock', 'scan_interval', 'retry_interval'):
            self.assertIsNone(record['fields'][field])
        self.assertEqual(record['known_fields'], [])
        self.assertEqual(sorted(record['unknown_fields']), sorted(daemons.FIELDS))
        self.assertEqual(record['commands_applied'], 0)
        self.assertIn('ndm_u.cpp:182-196', record['source'])


class PrepareValidationTests(unittest.TestCase):
    def setUp(self):
        self.controller = daemons.AzaharStateOnlyBackend()

    def test_the_exact_pinned_request_is_accepted(self):
        decision = self.controller.prepare(snapshot())
        self.assertTrue(decision['ok'])
        self.assertEqual(decision['command_id'], 0x14)
        self.assertEqual(decision['header'], 0x00140040)
        self.assertEqual(decision['normal_words'], 1)
        self.assertEqual(decision['translate_words'], 0)
        self.assertEqual(decision['request_byte_count'], 8)
        self.assertEqual(decision['request_bytes'],
                         bytes.fromhex('400014000f000000'))
        self.assertEqual(decision['reply_bytes'],
                         bytes.fromhex('4000140000000000'))
        self.assertEqual(decision['mask'], 0xF)
        self.assertTrue(decision['host_state_only'])
        self.assertFalse(decision['real_daemon_process'])
        self.assertFalse(decision['network_io'])
        self.assertEqual(decision['command_label'], 'host-state-only OverrideDefaultDaemons')

    def test_every_other_mask_is_refused_without_masking_high_bits(self):
        for mask in (0x0, 0x1, 0x7, 0x8, 0xE, 0x1F, 0x10, 0xFFFFFFFF):
            decision = self.controller.prepare(snapshot(words=(mask,)))
            self.assertFalse(decision['ok'], f'mask {mask:#x} must be refused')
            self.assertEqual(decision['reason'], 'ndm_override_mask_not_supported')
            self.assertEqual(decision['param_mask'], mask)
        self.assertEqual(self.controller.record()['commands_applied'], 0)

    def test_other_command_ids_and_headers_are_refused(self):
        for command in (0x0, 0x1, 0x13, 0x15, 0x17, 0xFF):
            header = (command << 16) | 0x40
            decision = self.controller.prepare(snapshot(header=header))
            self.assertFalse(decision['ok'])
            self.assertEqual(decision['reason'], 'ndm_command_not_host_state_supported')
            self.assertEqual(decision['command_id'], command)
        # A translate parameter, a two-word normal list or a zero-word header is
        # a DIFFERENT shape and is refused by shape, not silently coerced.
        self.assertEqual(self.controller.prepare(snapshot(header=0x00140080))['reason'],
                         'ndm_command_not_host_state_supported')
        self.assertEqual(self.controller.prepare(snapshot(translate=1))['reason'],
                         'ndm_translate_params_not_supported')
        self.assertEqual(self.controller.prepare(snapshot(words=(0xF, 0xF)))['reason'],
                         'ndm_override_param_shape')
        self.assertEqual(self.controller.prepare(snapshot(header=0x00140000, words=()))['reason'],
                         'ndm_command_not_host_state_supported')

    def test_unknown_words_are_never_treated_as_zero_or_a_mask(self):
        decision = self.controller.prepare(snapshot(word_known=False))
        self.assertFalse(decision['ok'])
        self.assertEqual(decision['reason'], 'ndm_override_param_unknown')
        # A bool is an int in Python but never a u32 word.
        decision = self.controller.prepare(snapshot(words=(True,)))
        self.assertFalse(decision['ok'])
        self.assertEqual(decision['reason'], 'ndm_override_param_unknown')
        self.assertFalse(self.controller.prepare(None)['ok'])
        self.assertEqual(self.controller.prepare(None)['reason'],
                         'ndm_request_unreadable')

    def test_non_u32_python_values_are_refused(self):
        for value in (-1, 0x1_0000_0000, 'F', 15.0, None):
            decision = self.controller.prepare(snapshot(words=(value,)))
            self.assertFalse(decision['ok'])
            self.assertIn(decision['reason'],
                          ('ndm_override_param_unknown', 'ndm_override_param_out_of_range'))


class StateAssignmentTests(unittest.TestCase):
    def setUp(self):
        self.controller = daemons.AzaharStateOnlyBackend()
        self.controller.prepare(snapshot())
        self.decision = self.controller.prepare(snapshot())

    def _apply(self):
        # The STANDARD result contract: {'record': ..., 'counter': ...}.
        result = self.controller.apply(self.decision)
        self.assertEqual(result['counter'], result['record']['commands_applied'])
        self.assertTrue(result['host_state_only'])
        return result['record']

    def test_the_source_assignment_is_exact_and_idle_is_one(self):
        record = self._apply()
        fields = record['fields']
        self.assertEqual(fields['default_daemon_mask'], 0xF)
        self.assertEqual(fields['daemon_mask'], 0xF)
        self.assertEqual(fields['daemon_status'], [1, 1, 1, 1])
        self.assertEqual(daemons.DAEMON_STATUS_IDLE, 1)
        self.assertEqual(record['known_fields'],
                         ['default_daemon_mask', 'daemon_mask', 'daemon_status'])
        self.assertEqual(sorted(record['unknown_fields']),
                         sorted(daemons.UNKNOWN_AFTER_OVERRIDE))
        self.assertEqual(record['commands_applied'], 1)
        self.assertFalse(record['initialized'])
        self.assertEqual(record['last_application']['param_mask'], 0xF)
        self.assertEqual(record['last_application']['counter_before'], 0)
        self.assertEqual(record['last_application']['counter_after'], 1)
        self.assertEqual(record['last_application']['status_indices_set_idle'],
                         [0, 1, 2, 3])

    def test_unknown_fields_stay_none_and_are_never_zeroed(self):
        record = self._apply()
        fields = record['fields']
        self.assertEqual(fields['suspend_counters'], [None, None, None, None])
        for field in ('exclusive', 'lock', 'scan_interval', 'retry_interval'):
            self.assertIsNone(fields[field])
            self.assertEqual(record['knownness'][field], 'unknown')
        # The Azahar constructor defaults (9 / 10 / 30 / counters 0) are NOT
        # copied as observations.
        self.assertNotEqual(fields['default_daemon_mask'], 9)
        for field in ('scan_interval', 'retry_interval'):
            self.assertIsNone(fields[field])

    def test_a_second_application_keeps_known_and_unknown_values_exactly(self):
        first = self._apply()
        second = self._apply()
        self.assertEqual(second['fields'], first['fields'])
        self.assertEqual(second['knownness'], first['knownness'])
        self.assertEqual((first['commands_applied'], second['commands_applied']), (1, 2))
        self.assertEqual(second['last_application']['counter_before'], 1)
        self.assertEqual(second['last_application']['counter_after'], 2)

    def test_a_known_counter_is_conserved_and_an_unknown_one_stays_none(self):
        state = self.controller.state
        state.fields['suspend_counters'][1] = 2
        state.knownness['suspend_counters'][1] = 'test-seeded known counter 2'
        self.assertEqual(state.knownness['suspend_counters'][0], 'unknown')
        record = self._apply()
        self.assertEqual(record['fields']['suspend_counters'], [None, 2, None, None])
        self.assertIsNone(record['fields']['suspend_counters'][0])
        # The seeded value must ALSO be the value the pure expectation derives,
        # so the deferred transaction can verify it without a special case.
        expected = daemons.expected_record_after(
            {**record, 'commands_applied': 0,
             'last_application': None,
             'fields': {**record['fields'],
                        'default_daemon_mask': None, 'daemon_mask': None,
                        'daemon_status': [None] * 4},
             'knownness': {**record['knownness'],
                           'default_daemon_mask': 'unknown', 'daemon_mask': 'unknown',
                           'daemon_status': ['unknown'] * 4,
                           'suspend_counters': ['unknown',
                                                'test-seeded known counter 2',
                                                'unknown', 'unknown']}})
        self.assertEqual(expected['fields']['suspend_counters'], [None, 2, None, None])

    def test_expected_record_after_matches_the_live_record_exactly(self):
        before = self.controller.record()
        expected = daemons.expected_record_after(before)
        self.assertEqual(expected, self._apply())
        # And from a partially known record the expectation still matches.
        self.assertEqual(daemons.expected_record_after(expected), self._apply())

    def test_apply_refuses_an_unaccepted_or_foreign_mask(self):
        with self.assertRaises(ValueError):
            self.controller.apply({'ok': False})
        with self.assertRaises(ValueError):
            self.controller.apply({'ok': True, 'mask': 0xE})
        self.assertEqual(self.controller.record()['commands_applied'], 0)

    def test_snapshot_restore_is_a_complete_undo(self):
        before = self.controller.record()
        undo = self.controller.snapshot()
        self._apply()
        self.controller.restore(undo)
        self.assertEqual(self.controller.record(), before)


class IndependentExpectationTests(unittest.TestCase):
    """The expectation must be a SECOND implementation, not the live mutator."""

    def setUp(self):
        self.controller = daemons.AzaharStateOnlyBackend()
        self.decision = self.controller.prepare(snapshot())
        self.before = self.controller.record()

    def test_expected_after_never_calls_the_live_mutator(self):
        with mock.patch.object(daemons, '_assign_override',
                               side_effect=AssertionError('mutator called')):
            expected = self.controller.expected_after(self.decision, self.before)
        self.assertEqual(expected['commands_applied'], 1)
        self.assertEqual(expected['fields']['daemon_mask'], 0xF)
        self.assertEqual(expected['fields']['daemon_status'], [1, 1, 1, 1])

    def test_expected_after_does_not_mutate_the_before_record(self):
        before = copy.deepcopy(self.before)
        self.controller.expected_after(self.decision, self.before)
        self.assertEqual(self.before, before)

    def test_a_seeded_known_counter_is_retained_and_unknown_stays_none(self):
        state = self.controller.state
        state.fields['suspend_counters'][1] = 2
        state.knownness['suspend_counters'][1] = 'seeded known counter 2'
        before = self.controller.record()
        expected = self.controller.expected_after(self.decision, before)
        self.assertEqual(expected['fields']['suspend_counters'], [None, 2, None, None])
        self.assertIsNone(expected['fields']['exclusive'])
        # And the LIVE mutator agrees with the independent expectation here.
        self.assertEqual(expected, self.controller.apply(self.decision)['record'])

    def test_a_defective_live_mutator_cannot_hide_behind_the_expectation(self):
        original = daemons._assign_override

        def wrong_idle(fields, knownness, counter, mask):
            new_counter, last = original(fields, knownness, counter, mask)
            fields['daemon_status'][0] = 0          # Idle must be 1
            return new_counter, last

        expected = self.controller.expected_after(self.decision, self.before)
        with mock.patch.object(daemons, '_assign_override', side_effect=wrong_idle):
            actual = self.controller.apply(self.decision)['record']
        self.assertNotEqual(expected, actual)
        self.assertEqual(actual['fields']['daemon_status'][0], 0)
        self.assertEqual(expected['fields']['daemon_status'][0], 1)

    def test_a_dropped_mask_bit_and_an_overwritten_counter_are_detected(self):
        original = daemons._assign_override

        def dropped_bit(fields, knownness, counter, mask):
            new_counter, last = original(fields, knownness, counter, mask)
            fields['daemon_mask'] = 0x7
            return new_counter, last

        def overwritten_counter(fields, knownness, counter, mask):
            new_counter, last = original(fields, knownness, counter, mask)
            fields['suspend_counters'][1] = 0
            return new_counter, last

        expected = self.controller.expected_after(self.decision, self.before)
        with mock.patch.object(daemons, '_assign_override', side_effect=dropped_bit):
            actual = self.controller.apply(self.decision)['record']
        self.assertNotEqual(expected, actual)
        with mock.patch.object(daemons, '_assign_override',
                               side_effect=overwritten_counter):
            actual = self.controller.apply(self.decision)['record']
        self.assertNotEqual(expected, actual)

    def test_the_standard_record_contract_is_declared(self):
        abstract = daemons.DaemonController
        # The contract is an EXPLICIT ABC: seven abstract methods, no stub that
        # silently returns a value.
        for key in ('prepare', 'apply', 'expected_after', 'record',
                    'business_rpc_record', 'snapshot', 'restore'):
            self.assertIn(key, abstract.__abstractmethods__)
        self.assertEqual(len(abstract.__abstractmethods__), 7)
        self.assertTrue(inspect.isabstract(abstract))
        # Runtime proof of the abstract contract: CPython's own allocation path
        # refuses to create the instance because __abstractmethods__ is non-empty
        # (the static checker would reject a literal DaemonController() call, so
        # the runtime allocation is exercised through object.__new__ instead).
        with self.assertRaises(TypeError):
            object.__new__(daemons.DaemonController)
        record = self.controller.record()
        for key in daemons.RECORD_CONTRACT:
            self.assertIn(key, record)


class BackendInterfaceTests(unittest.TestCase):
    def test_default_backend_keeps_the_accepted_fail_closed_record(self):
        backend = kernel_3ds.NdmUserBackend()
        self.assertEqual(backend.daemon_policy, 'none')
        self.assertIsInstance(backend.daemon_controller, daemons.FailClosedBackend)
        self.assertIsNone(backend.daemon_state)
        self.assertEqual(backend.commands_implemented, ())
        self.assertEqual(backend.known_command_labels, {})
        record = backend.as_record()
        self.assertEqual(record['commands_implemented'], [])
        self.assertEqual(record['business_rpc'], dict(ndm_service_3ds.BUSINESS_RPC))
        self.assertEqual(record['daemon_state'], dict(ndm_service_3ds.DAEMON_STATE))
        self.assertTrue(record['host_state_only'])

    def test_state_backend_exposes_the_one_command_and_the_shared_state(self):
        backend = kernel_3ds.NdmUserBackend(daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE)
        self.assertIsInstance(backend.daemon_controller, daemons.AzaharStateOnlyBackend)
        self.assertIs(backend.daemon_state, backend.daemon_controller.state)
        self.assertEqual(backend.commands_implemented, (0x14,))
        self.assertEqual(backend.known_command_labels,
                         {'20': 'host-state-only OverrideDefaultDaemons'})
        record = backend.as_record()
        self.assertEqual(record['daemon_policy'], 'azahar-override-all-state')
        self.assertEqual(record['daemon_state']['commands_applied'], 0)
        self.assertEqual(record['business_rpc']['implemented_command_ids'], [0x14])
        self.assertTrue(record['business_rpc']['host_state_only'])
        self.assertFalse(record['business_rpc']['real_daemon_process'])

    def test_the_controller_is_replaceable_through_the_interface(self):
        class RecordingController(daemons.DaemonController):
            policy = daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE
            implemented_commands = (0x14,)

            def __init__(self):
                self.calls: list[str] = []
                self.state = None

            def prepare(self, snapshot):
                self.calls.append('prepare')
                return {'ok': False, 'reason': 'future-daemon-not-yet-connected',
                        'detail': 'placeholder backend'}

            def apply(self, decision):
                self.calls.append('apply')
                return {'record': self.record(), 'counter': 1, 'changed_fields': []}

            def expected_after(self, decision, before_record):
                self.calls.append('expected_after')
                return dict(before_record, replaced=True)

            def record(self):
                return {'policy': self.policy, 'replaced_controller': True}

            def business_rpc_record(self):
                return {'replaced_controller': True}

            def snapshot(self):
                return {'calls': list(self.calls)}

            def restore(self, snapshot):
                self.calls = list(snapshot['calls'])

        controller = RecordingController()
        backend = kernel_3ds.NdmUserBackend(daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE,
                                            daemon_controller=controller)
        self.assertIs(backend.daemon_controller, controller)
        self.assertEqual(backend.commands_implemented, (0x14,))
        self.assertEqual(backend.as_record()['daemon_state'],
                         {'policy': 'azahar-override-all-state', 'replaced_controller': True})
        self.assertEqual(backend.as_record()['business_rpc'], {'replaced_controller': True})
        self.assertFalse(controller.prepare(None)['ok'])
        self.assertEqual(controller.calls, ['prepare'])
        with self.assertRaises(ValueError):
            kernel_3ds.NdmUserBackend(daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE,
                                      daemon_controller=RecordingController()
                                      if False else daemons.FailClosedBackend())


class KernelPolicyTests(unittest.TestCase):
    def test_unknown_and_under_specified_policies_are_rejected_up_front(self):
        with self.assertRaises(ValueError):
            kernel_3ds.Kernel3DS('minimal-srv-connect', ndm_daemons='daemon-process')
        process_state = kernel_3ds.ProcessState.from_exheader(EXHEADER.read_bytes())
        with self.assertRaises(ValueError) as raised:
            kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=process_state,
                                 thread_context='kernel-tls',
                                 srv_protocol='app-notifications',
                                 service_handles='apt-a-and-ndm-u',
                                 ndm_daemons=daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE)
        self.assertIn('azahar-override-all-state requires', str(raised.exception))
        with self.assertRaises(ValueError):
            # The superset is required: apt-a alone cannot carry ndm:u.
            kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=process_state,
                                 thread_context='kernel-tls',
                                 srv_protocol='app-notifications',
                                 service_handles='apt-a',
                                 ndm_daemons=daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE)

    def test_default_kernel_policy_is_none(self):
        k = kernel_3ds.Kernel3DS('minimal-srv-connect',
                                 process_state=kernel_3ds.ProcessState.from_exheader(
                                     EXHEADER.read_bytes()),
                                 thread_context='kernel-tls',
                                 srv_protocol='app-notifications',
                                 service_handles='apt-a-and-ndm-u')
        self.assertEqual(k.ndm_daemons, 'none')
        assert k.ndm_backend is not None
        self.assertIsNone(k.ndm_backend.daemon_state)
        self.assertEqual(k.ndm_backend.commands_implemented, ())
        self.assertEqual(copy.deepcopy(k.ndm_backend.daemon_controller.record()),
                         dict(ndm_service_3ds.DAEMON_STATE))


class CounterZeroPolicyTests(unittest.TestCase):
    """The explicit default-off birth policy of 'azahar-counter-zero-state'."""

    def setUp(self):
        self.controller = daemons.controller_for(daemons.POLICY_AZAHAR_COUNTER_ZERO_STATE)

    def test_the_policy_registry_exposes_the_three_policies(self):
        self.assertEqual(daemons.POLICIES, ('none', 'azahar-override-all-state',
                                            'azahar-counter-zero-state'))
        self.assertEqual(daemons.HOST_STATE_POLICIES,
                         ('azahar-override-all-state', 'azahar-counter-zero-state'))
        self.assertIsInstance(self.controller, daemons.AzaharCounterZeroStateBackend)
        self.assertEqual(self.controller.implemented_commands, (0x14, 0x06))
        self.assertEqual(self.controller.command_labels,
                         ((0x14, 'host-state-only OverrideDefaultDaemons'),
                          (0x06, 'host-state-only SuspendDaemons')))

    def test_the_four_counters_are_known_zero_at_birth_with_provenance(self):
        record = self.controller.record()
        self.assertEqual(record['fields']['suspend_counters'], [0, 0, 0, 0])
        self.assertEqual(record['known_fields'], ['suspend_counters'])
        for index in range(4):
            self.assertIn('ndm_u.h:270', record['knownness']['suspend_counters'][index])
            self.assertNotIn('ndm_u.cpp:270',
                             record['knownness']['suspend_counters'][index])
            self.assertIn('birth', record['knownness']['suspend_counters'][index])
        self.assertEqual(record['birth_policy'], daemons.COUNTER_ZERO_BIRTH_POLICY)
        self.assertIn('ndm_u.h:270', record['birth_policy_source'])
        self.assertNotIn('ndm_u.cpp:270', record['birth_policy_source'])
        self.assertIn('operator-approved emulator startup policy',
                      record['birth_policy_source'])
        self.assertIn('not a hardware observation',
                      record['knownness']['suspend_counters'][0])
        self.assertIn('NOT reset by any command', record['birth_policy_note'])
        self.assertEqual(record['commands_applied'], 0)
        self.assertIsNone(record['last_application'])

    def test_every_other_field_stays_unknown_at_birth(self):
        record = self.controller.record()
        self.assertIsNone(record['fields']['default_daemon_mask'])
        self.assertIsNone(record['fields']['daemon_mask'])
        self.assertEqual(record['fields']['daemon_status'], [None] * 4)
        for field in ('exclusive', 'lock', 'scan_interval', 'retry_interval'):
            self.assertIsNone(record['fields'][field])
        # The Azahar constructor defaults are NOT adopted.
        self.assertNotIn(record['fields']['default_daemon_mask'], (9,))
        self.assertIsNone(record['fields']['scan_interval'])
        self.assertIsNone(record['fields']['retry_interval'])
        self.assertEqual(record['unknown_fields'],
                         ['default_daemon_mask', 'daemon_mask', 'daemon_status',
                          'exclusive', 'lock', 'scan_interval', 'retry_interval'])
        self.assertFalse(record['initialized'])
        self.assertFalse(record['real_daemon_process'])
        self.assertFalse(record['network_io'])

    def test_birth_provenance_literally_cites_ndm_u_h_270_not_the_cpp_file(self):
        # Independent literal check (not a constant compared with itself): the
        # declaration of daemon_suspend_counter lives in ndm_u.h:270, so every
        # published string must say so and must not repeat the old
        # header/source mix-up ``ndm_u.cpp:270``. The real SuspendDaemons body
        # range stays in ndm_u.cpp:61-75 and is checked alongside.
        record = self.controller.record()
        slot_prefix = ('known 0 at backend birth: azahar ndm_u.h:270 '
                       'zero-initialised daemon_suspend_counter[')
        for index in range(4):
            slot = record['knownness']['suspend_counters'][index]
            self.assertIn(slot_prefix, slot)
            self.assertIn(f'daemon_suspend_counter[{index}]', slot)
            self.assertNotIn('ndm_u.cpp:270', slot)
        self.assertIn('src/core/hle/service/ndm/ndm_u.h:270 '
                      'std::array<u32, 4> daemon_suspend_counter{}',
                      record['birth_policy_source'])
        self.assertNotIn('ndm_u.cpp:270', record['birth_policy_source'])
        for published in (daemons.SUSPEND_SOURCE, daemons.SOURCE_COUNTER_ZERO):
            self.assertIn('ndm_u.cpp:61-75', published)
            self.assertIn('ndm_u.h:270', published)
            self.assertNotIn('ndm_u.cpp:270', published)

    def test_the_old_policy_keeps_unknown_counters_and_no_birth_policy(self):
        old = daemons.controller_for(daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE)
        record = old.record()
        self.assertEqual(record['fields']['suspend_counters'], [None] * 4)
        self.assertNotIn('birth_policy', record)
        self.assertNotIn('birth_policy_source', record)
        self.assertEqual(record['known_fields'], [])
        # The birth policy is never shared between policy objects.
        self.assertIsNot(old.state, self.controller.state)
        self.assertEqual(self.controller.record()['fields']['suspend_counters'],
                         [0, 0, 0, 0])

    def test_command_14_keeps_the_known_birth_counters(self):
        decision = self.controller.prepare(snapshot())
        self.assertTrue(decision['ok'])
        record = self.controller.apply(decision)['record']
        self.assertEqual(record['fields']['default_daemon_mask'], 0xF)
        self.assertEqual(record['fields']['daemon_mask'], 0xF)
        self.assertEqual(record['fields']['daemon_status'], [1, 1, 1, 1])
        self.assertEqual(record['fields']['suspend_counters'], [0, 0, 0, 0])
        self.assertEqual(record['known_fields'],
                         ['default_daemon_mask', 'daemon_mask', 'daemon_status',
                          'suspend_counters'])
        self.assertEqual(record['birth_policy'], daemons.COUNTER_ZERO_BIRTH_POLICY)
        # The independent 0x14 expectation still matches the live record exactly.
        self.assertEqual(daemons.expected_record_after(
            {**record, 'commands_applied': 0, 'last_application': None,
             'fields': {**record['fields'], 'default_daemon_mask': None,
                        'daemon_mask': None, 'daemon_status': [None] * 4},
             'knownness': {**record['knownness'], 'default_daemon_mask': 'unknown',
                           'daemon_mask': 'unknown',
                           'daemon_status': ['unknown'] * 4}}), record)

    def test_a_seeded_known_counter_is_not_reset_by_command_14(self):
        state = self.controller.state
        state.fields['suspend_counters'][2] = 5
        state.knownness['suspend_counters'][2] = 'test-seeded known counter 5'
        record = self.controller.apply(self.controller.prepare(snapshot()))['record']
        self.assertEqual(record['fields']['suspend_counters'], [0, 0, 5, 0])

    def test_the_birth_policy_cannot_be_reapplied_and_is_not_lazy(self):
        state = daemons.NdmDaemonState(suspend_counters_zero=True)
        with self.assertRaises(RuntimeError):
            state._birth_counter_zero()
        plain = daemons.NdmDaemonState()
        self.assertIsNone(plain.birth_policy)
        self.assertEqual(plain.fields['suspend_counters'], [None] * 4)
        # There is no lazy zeroing hook: asking for a record never fills a counter.
        self.assertEqual(plain.record()['fields']['suspend_counters'], [None] * 4)

    def test_sm_get_and_session_close_never_reset_the_shared_state(self):
        """The backend/controller/state is ONE object for the process lifetime.

        ``NamedPort.connect`` is this kernel's ``GetServiceHandle`` analog: it
        creates the real ``ClientSession``/``ServerSession`` pair and hands it to
        the bound backend (``client_port.cpp:35-39``).  Neither that handoff nor
        the client-side close may re-create, re-zero or restore the shared daemon
        state -- in particular the birth counters must stay at their live values
        and the applied commands must not be replayed or undone.
        """
        backend = kernel_3ds.NdmUserBackend(daemons.POLICY_AZAHAR_COUNTER_ZERO_STATE)
        controller = backend.daemon_controller
        state = backend.daemon_state
        self.assertTrue(controller.prepare(snapshot())['ok'])
        controller.apply(controller.prepare(snapshot()))
        suspend = controller.prepare(snapshot(header=daemons.SUSPEND_HEADER,
                                              words=(daemons.SUSPEND_BIT_MASK,)))
        self.assertTrue(suspend['ok'])
        controller.apply(suspend)
        before = controller.record()
        self.assertEqual(before['fields']['daemon_mask'], 0x9)
        self.assertEqual(before['fields']['suspend_counters'], [0, 1, 1, 0])
        self.assertEqual(before['commands_applied'], 2)
        port = kernel_3ds.NamedPort(ndm_service_3ds.SERVICE_NAME,
                                    ndm_service_3ds.MAX_SESSIONS,
                                    ndm_service_3ds.MAX_SESSIONS_SOURCE, backend)
        conn = port.connect({'pid': 16}, None, None, owner_pid=16)
        self.assertTrue(conn['ok'])
        # A second GetServiceHandle hands a NEW session to the SAME state object.
        self.assertIs(backend.daemon_state, state)
        self.assertIs(backend.daemon_controller, controller)
        self.assertEqual(controller.record(), before)
        second = port.connect({'pid': 16}, None, None, owner_pid=16)
        self.assertTrue(second['ok'])
        self.assertIs(backend.daemon_state, state)
        for connection in (conn, second):
            connection['client'].close()
        self.assertEqual(backend.disconnect_count, 2)
        self.assertEqual(backend.server_sessions, {})
        # Closing every session leaves the shared state exactly as it was.
        self.assertIs(backend.daemon_state, state)
        self.assertIs(backend.daemon_controller, controller)
        self.assertEqual(controller.record(), before)
        self.assertEqual(backend.as_record()['daemon_state'], before)
        self.assertEqual(backend.as_record()['daemon_state']['fields'][
            'suspend_counters'], [0, 1, 1, 0])


class SuspendPrepareTests(unittest.TestCase):
    """Command 0x06 is answered ONLY for the exact first-suspend shape."""

    def setUp(self):
        self.controller = daemons.controller_for(daemons.POLICY_AZAHAR_COUNTER_ZERO_STATE)
        self.controller.apply(self.controller.prepare(snapshot()))

    def suspend(self, words=(daemons.SUSPEND_BIT_MASK,), header=daemons.SUSPEND_HEADER,
                known=True, translate=0):
        return snapshot(header=header, words=words, word_known=known,
                        translate=translate)

    def test_the_exact_first_suspend_is_accepted_with_the_real_wire_words(self):
        decision = self.controller.prepare(self.suspend())
        self.assertTrue(decision['ok'])
        self.assertEqual(decision['command_id'], 0x06)
        self.assertEqual(decision['kind'], daemons.KIND_SUSPEND)
        self.assertEqual(decision['header'], 0x00060040)
        self.assertEqual(decision['param'], 0x6)
        self.assertEqual(decision['request_bytes'], bytes.fromhex('4000060006000000'))
        self.assertEqual(decision['reply_bytes'], bytes.fromhex('4000060000000000'))
        self.assertEqual(decision['reply_words'], (0x00060040, 0))
        self.assertEqual(decision['command_label'], 'host-state-only SuspendDaemons')
        self.assertTrue(decision['first_suspend_only'])
        self.assertIn('default_daemon_bit_mask & ~bit_mask', decision['source_mask_rule'])

    def test_every_other_bit_mask_is_refused_without_masking_high_bits(self):
        for mask in (0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x7, 0x8, 0xE, 0xF, 0x10, 0x1F,
                     0xFFFFFFFF):
            decision = self.controller.prepare(self.suspend(words=(mask,)))
            self.assertFalse(decision['ok'], f'mask {mask:#x} must be refused')
            self.assertEqual(decision['reason'], 'ndm_suspend_mask_not_supported')
            self.assertEqual(decision['param_mask'], mask)
            self.assertEqual(decision['implemented_commands'], [0x14, 0x06])
        self.assertEqual(self.controller.record()['commands_applied'], 1)

    def test_other_headers_shapes_and_types_are_refused(self):
        self.assertEqual(self.controller.prepare(
            self.suspend(header=0x00060080))['reason'],
            'ndm_command_not_host_state_supported')
        self.assertEqual(self.controller.prepare(
            self.suspend(header=0x00050040))['reason'],
            'ndm_command_not_host_state_supported')
        self.assertEqual(self.controller.prepare(
            self.suspend(header=0x00150040))['reason'],
            'ndm_command_not_host_state_supported')
        self.assertEqual(self.controller.prepare(self.suspend(words=(0x6, 0x6)))['reason'],
                         'ndm_suspend_param_shape')
        self.assertEqual(self.controller.prepare(self.suspend(translate=1))['reason'],
                         'ndm_translate_params_not_supported')
        self.assertEqual(self.controller.prepare(self.suspend(known=False))['reason'],
                         'ndm_suspend_param_unknown')
        self.assertEqual(self.controller.prepare(self.suspend(words=(True,)))['reason'],
                         'ndm_suspend_param_unknown')
        for value in (-1, 0x1_0000_0000, '6', 6.0, None):
            decision = self.controller.prepare(self.suspend(words=(value,)))
            self.assertFalse(decision['ok'])
            self.assertIn(decision['reason'],
                          ('ndm_suspend_param_unknown', 'ndm_suspend_param_out_of_range'))
        # The OLD policy refuses command 0x06 outright: never an implicit widening.
        old = daemons.controller_for(daemons.POLICY_AZAHAR_OVERRIDE_ALL_STATE)
        old_decision = old.prepare(self.suspend())
        self.assertFalse(old_decision['ok'])
        self.assertEqual(old_decision['reason'], 'ndm_command_not_host_state_supported')
        self.assertEqual(old_decision['implemented_commands'], [0x14])

    def test_a_fresh_state_without_the_0x14_prestate_is_refused(self):
        fresh = daemons.controller_for(daemons.POLICY_AZAHAR_COUNTER_ZERO_STATE)
        decision = fresh.prepare(self.suspend())
        self.assertFalse(decision['ok'])
        self.assertEqual(decision['reason'], 'ndm_suspend_default_mask_unknown')
        fresh.apply(fresh.prepare(snapshot()))
        self.assertTrue(fresh.prepare(self.suspend())['ok'])

    def test_counter_and_status_preconditions_are_explicit_refusals(self):
        state = self.controller.state

        def reason_for(seed_field, value, provenance, *, list_field='suspend_counters',
                       index=1):
            state.fields['suspend_counters'] = [0, 0, 0, 0]
            state.knownness['suspend_counters'] = [
                'seeded known 0', 'seeded known 0', 'seeded known 0', 'seeded known 0']
            state.fields['daemon_status'] = [1, 1, 1, 1]
            state.knownness['daemon_status'] = ['Idle 1'] * 4
            state.fields[list_field][index] = value
            state.knownness[list_field][index] = provenance
            return self.controller.prepare(self.suspend())

        self.assertEqual(reason_for(None, None, 'unknown')['reason'],
                         'ndm_suspend_counter_unknown')
        self.assertEqual(reason_for(None, 3, 'seeded known 3')['reason'],
                         'ndm_suspend_counter_not_first_suspend')
        self.assertEqual(reason_for(None, 0xFFFFFFFF, 'seeded known max')['reason'],
                         'ndm_suspend_counter_overflow')
        self.assertEqual(reason_for(None, 1, 'seeded known 1')['reason'],
                         'ndm_suspend_counter_not_first_suspend')
        decision = reason_for(None, None, 'unknown', list_field='daemon_status')
        self.assertEqual(decision['reason'], 'ndm_suspend_status_unknown')
        decision = reason_for(None, 2, 'Suspending 2', list_field='daemon_status')
        self.assertEqual(decision['reason'], 'ndm_suspend_status_not_idle')
        state.fields['default_daemon_mask'] = 0x3
        self.assertEqual(self.controller.prepare(self.suspend())['reason'],
                         'ndm_suspend_default_mask_not_modeled')
        state.fields['default_daemon_mask'] = 0xF
        state.fields['daemon_mask'] = 0x7
        self.assertEqual(self.controller.prepare(self.suspend())['reason'],
                         'ndm_suspend_daemon_mask_not_modeled')

    def test_a_repeated_suspend_is_refused(self):
        self.controller.apply(self.controller.prepare(self.suspend()))
        decision = self.controller.prepare(self.suspend())
        self.assertFalse(decision['ok'])
        # daemon_bit_mask is now 0x9 (not the post-0x14 0xF) and the counters are 1.
        self.assertEqual(decision['reason'], 'ndm_suspend_daemon_mask_not_modeled')
        self.assertEqual(self.controller.record()['commands_applied'], 2)


class SuspendAssignmentTests(unittest.TestCase):
    def setUp(self):
        self.controller = daemons.controller_for(daemons.POLICY_AZAHAR_COUNTER_ZERO_STATE)
        self.controller.apply(self.controller.prepare(snapshot()))
        self.decision = self.controller.prepare(
            snapshot(header=daemons.SUSPEND_HEADER, words=(daemons.SUSPEND_BIT_MASK,)))

    def _apply(self):
        result = self.controller.apply(self.decision)
        self.assertEqual(result['counter'], result['record']['commands_applied'])
        self.assertEqual(result['changed_fields'],
                         ['daemon_mask', 'daemon_status', 'suspend_counters'])
        return result['record']

    def test_the_suspend_assignment_is_exact(self):
        record = self._apply()
        fields = record['fields']
        self.assertEqual(fields['default_daemon_mask'], 0xF)
        self.assertEqual(fields['daemon_mask'], 0x9)
        self.assertEqual(fields['daemon_status'], [1, 3, 3, 1])
        self.assertEqual(fields['suspend_counters'], [0, 1, 1, 0])
        self.assertEqual(fields['exclusive'], None)
        self.assertEqual(fields['lock'], None)
        self.assertEqual(fields['scan_interval'], None)
        self.assertEqual(fields['retry_interval'], None)
        self.assertEqual(record['commands_applied'], 2)
        self.assertEqual(record['known_fields'],
                         ['default_daemon_mask', 'daemon_mask', 'daemon_status',
                          'suspend_counters'])
        last = record['last_application']
        self.assertEqual(last['command_id'], 0x06)
        self.assertEqual(last['param_mask'], 0x6)
        self.assertEqual(last['applied_mask'], 0x9)
        self.assertEqual(last['default_daemon_mask_used'], 0xF)
        self.assertEqual(last['status_indices_set_suspended'], [1, 2])
        self.assertEqual(last['suspend_counter_values_after'], [1, 1])
        self.assertEqual((last['counter_before'], last['counter_after']), (1, 2))
        self.assertTrue(last['first_suspend_only'])
        self.assertFalse(last['resumed'])
        self.assertIn('default_daemon_bit_mask & ~bit_mask', last['source_line'])
        self.assertIn('Suspended(3)', last['source_line'])

    def test_the_independent_suspend_expectation_matches_exactly(self):
        before = self.controller.record()
        expected = daemons.expected_record_after_suspend(before)
        self.assertEqual(expected, self._apply())
        # And the interface dispatches to it for command 0x06 only.
        self.assertEqual(self.controller.expected_after(self.decision, before),
                         expected)

    def test_command_14_after_a_suspend_restores_idle_and_keeps_counters(self):
        self._apply()
        record = self.controller.apply(self.controller.prepare(snapshot()))['record']
        self.assertEqual(record['fields']['default_daemon_mask'], 0xF)
        self.assertEqual(record['fields']['daemon_mask'], 0xF)
        self.assertEqual(record['fields']['daemon_status'], [1, 1, 1, 1])
        self.assertEqual(record['fields']['suspend_counters'], [0, 1, 1, 0])
        self.assertEqual(record['commands_applied'], 3)

    def test_snapshot_restore_undoes_a_suspend_completely(self):
        before = self.controller.record()
        undo = self.controller.snapshot()
        self._apply()
        self.controller.restore(undo)
        self.assertEqual(self.controller.record(), before)
        self.assertEqual(self.controller.record()['fields']['daemon_status'],
                         [1, 1, 1, 1])
        self.assertEqual(self.controller.record()['fields']['daemon_mask'], 0xF)

    def test_apply_refuses_unaccepted_or_unsupported_decisions(self):
        with self.assertRaises(ValueError):
            self.controller.apply({'ok': False})
        with self.assertRaises(ValueError):
            self.controller.apply({**self.decision, 'bit_mask': 0x7})
        with self.assertRaises(ValueError):
            self.controller.apply({**self.decision, 'command_id': 0x15})
        self.assertEqual(self.controller.record()['commands_applied'], 1)


class SuspendExpectationIndependenceTests(unittest.TestCase):
    """A defective live suspend mutator must be caught by the expectation."""

    def setUp(self):
        self.controller = daemons.controller_for(daemons.POLICY_AZAHAR_COUNTER_ZERO_STATE)
        self.controller.apply(self.controller.prepare(snapshot()))
        self.decision = self.controller.prepare(
            snapshot(header=daemons.SUSPEND_HEADER, words=(daemons.SUSPEND_BIT_MASK,)))
        self.before = self.controller.record()
        self.undo = self.controller.snapshot()
        self.original = daemons._assign_suspend

    def _expected(self):
        with mock.patch.object(daemons, '_assign_suspend',
                               side_effect=AssertionError('mutator called')):
            return self.controller.expected_after(self.decision, self.before)

    def _actual_with(self, mutator):
        # Every live-mutator variant starts from the SAME pre-suspend state.
        self.controller.restore(self.undo)
        with mock.patch.object(daemons, '_assign_suspend', side_effect=mutator):
            return self.controller.apply(self.decision)['record']

    def test_the_expectation_never_calls_the_live_mutator(self):
        expected = self._expected()
        self.assertEqual(expected['fields']['daemon_mask'], 0x9)
        self.assertEqual(expected['fields']['daemon_status'], [1, 3, 3, 1])
        self.assertEqual(expected['fields']['suspend_counters'], [0, 1, 1, 0])

    def test_the_expectation_does_not_mutate_the_before_record(self):
        before = copy.deepcopy(self.before)
        self._expected()
        self.assertEqual(self.before, before)

    def test_a_wrong_mask_status_or_counter_is_detected(self):
        original = self.original

        def wrong_mask(fields, knownness, counter, bit_mask):
            new_counter, last = original(fields, knownness, counter, bit_mask)
            fields['daemon_mask'] = 0xF          # the DEFAULT mask is wrong
            return new_counter, last

        def wrong_status(fields, knownness, counter, bit_mask):
            new_counter, last = original(fields, knownness, counter, bit_mask)
            fields['daemon_status'][0] = 3       # an UNSELECTED slot was written
            return new_counter, last

        def wrong_value(fields, knownness, counter, bit_mask):
            new_counter, last = original(fields, knownness, counter, bit_mask)
            fields['daemon_status'][1] = 2       # Suspending is not Suspended
            return new_counter, last

        def counter_reset(fields, knownness, counter, bit_mask):
            new_counter, last = original(fields, knownness, counter, bit_mask)
            fields['suspend_counters'][1] = 0    # increment was dropped
            return new_counter, last

        expected = self._expected()
        for mutator in (wrong_mask, wrong_status, wrong_value, counter_reset):
            self.assertNotEqual(expected, self._actual_with(mutator))

    def test_a_corrupted_expectation_still_compares_the_actual_state(self):
        corrupted = copy.deepcopy(self.before)
        corrupted['fields']['daemon_mask'] = 0x7
        self.assertNotEqual(corrupted, self._actual_with(self.original))

    def test_the_standard_record_contract_is_kept(self):
        for key in daemons.RECORD_CONTRACT:
            self.assertIn(key, self.before)


class KernelCounterZeroPolicyTests(unittest.TestCase):
    def test_the_backend_is_born_with_zero_counters_before_any_guest_code(self):
        backend = kernel_3ds.NdmUserBackend(daemons.POLICY_AZAHAR_COUNTER_ZERO_STATE)
        self.assertIsInstance(backend.daemon_controller,
                              daemons.AzaharCounterZeroStateBackend)
        self.assertIs(backend.daemon_state, backend.daemon_controller.state)
        self.assertEqual(backend.commands_implemented, (0x14, 0x06))
        self.assertEqual(backend.known_command_labels,
                         {'20': 'host-state-only OverrideDefaultDaemons',
                          '6': 'host-state-only SuspendDaemons'})
        record = backend.as_record()['daemon_state']
        self.assertEqual(record['fields']['suspend_counters'], [0, 0, 0, 0])
        self.assertEqual(record['birth_policy'], daemons.COUNTER_ZERO_BIRTH_POLICY)
        self.assertEqual(record['commands_applied'], 0)
        self.assertEqual(backend.as_record()['business_rpc']['implemented_command_ids'],
                         [0x14, 0x06])


if __name__ == '__main__':
    unittest.main()
