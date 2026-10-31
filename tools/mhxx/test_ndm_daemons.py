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
        self.assertEqual(decision['request_bytes'], 8)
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


if __name__ == '__main__':
    unittest.main()
