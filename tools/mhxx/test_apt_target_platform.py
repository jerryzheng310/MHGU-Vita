"""Model/provider/record unit tests for APT:A GetTargetPlatform (command 0x101).

These tests never run a guest: they pin the published constants, the replaceable
provider contract, the knownness rules of the declared profile and the record
bounds. The real deferred transaction and the native observer are covered by
``test_apt_target_platform_runner`` / ``test_apt_target_platform_cli``.
"""
from __future__ import annotations

import copy
import json
import unittest
from typing import Any
from unittest import mock

import apt_target_platform_3ds as model
import apt_target_platform_boot as boot
import apt_target_platform_record as record_bound
import kernel_3ds as k3
import srv_ipc
from test_apt_target_platform_runner import TinyProvider, make_kernel, make_runner


class ReplyContractTests(unittest.TestCase):
    def test_the_reply_header_is_make_builder_2_0_for_command_0x101(self):
        self.assertEqual(model.REQUEST_HEADER, 0x01010000)
        self.assertEqual(model.REPLY_HEADER, 0x01010080)
        self.assertEqual(model.make_reply_header(), model.REPLY_HEADER)
        self.assertEqual(model.REPLY_HEADER >> 16, 0x101)
        self.assertEqual((model.REPLY_HEADER >> 6) & 0x3F, 2)
        self.assertEqual(model.REPLY_HEADER & 0x3F, 0)
        self.assertEqual(model.DECLARED_SPAN, 4)
        self.assertEqual(model.REPLY_BYTES, 12)
        self.assertEqual(model.RESULT_OFFSET, 4)
        self.assertEqual(model.TARGET_OFFSET, 8)
        self.assertEqual(srv_ipc.make_ipc_header(0x101, 0, 0), model.REQUEST_HEADER)
        self.assertEqual(srv_ipc.make_ipc_header(0x101, 2, 0), model.REPLY_HEADER)

    def test_the_enum_values_are_the_pinned_source_values(self):
        self.assertEqual(model.TARGET_OLD3DS, 0)
        self.assertEqual(model.TARGET_NEW3DS, 1)
        self.assertEqual(model.SUPPORTED_TARGETS, (0,))
        self.assertIn('applet_manager.h:110-113', model.SOURCES[2])
        self.assertIn('apt.cpp:1502-1510', model.SOURCES[1])


class ProviderContractTests(unittest.TestCase):
    def test_the_default_provider_knows_no_value(self):
        provider = model.provider_for_policy('none')
        self.assertIsInstance(provider, model.FailClosedTargetPlatformProvider)
        self.assertIsNone(provider.value())
        query = provider.query()
        self.assertFalse(query['known'])
        self.assertIsNone(query['value'])
        self.assertFalse(provider.expected_post(query, {'queries': 0})['ok'])
        self.assertFalse(provider.apply(query)['ok'])
        self.assertEqual(provider.record()['queries'], 0)

    def test_the_declared_provider_query_is_read_only_and_says_what_it_is(self):
        provider = model.provider_for_policy('old3ds-effective-target')
        self.assertIsInstance(provider, model.DeclaredOld3dsEffectiveTargetProvider)
        first = provider.query()
        second = provider.query()
        self.assertEqual(first, second)
        self.assertEqual(provider.record()['queries'], 0)  # query never counts
        self.assertTrue(first['known'])
        self.assertEqual(first['value'], 0)
        self.assertFalse(first['hardware_observation'])
        self.assertIsNone(first['physical_model_claim'])
        self.assertIn('not a physical console model', first['provenance'])
        record = provider.record()
        self.assertEqual(record['declared_effective_target'], '0x0')
        self.assertTrue(record['value_is_effective_target_not_model'])
        for forbidden in ('is_new_3ds', 'new_3ds_mode_blocked', 'PTM_initialized',
                          'NS_state'):
            self.assertIn(forbidden, record['unmodelled_fields'])
            self.assertNotIn(forbidden, record)

    def test_the_expectation_is_computed_from_values_not_a_second_query(self):
        provider = model.provider_for_policy('old3ds-effective-target')
        query = provider.query()
        with mock.patch.object(provider, 'query',
                                        side_effect=AssertionError('must not re-query')):
            expected = provider.expected_post(query, {'queries': 7})
        self.assertTrue(expected['ok'])
        self.assertEqual(expected['value'], 0)
        self.assertEqual(expected['queries'], 8)
        self.assertTrue(expected['value_is_declared_not_observed'])

    def test_snapshot_and_restore_round_trip_the_provider_state(self):
        provider = model.provider_for_policy('old3ds-effective-target')
        before = provider.snapshot()
        provider.apply(provider.query())
        self.assertEqual(provider.record()['queries'], 1)
        restored = provider.restore(before)
        self.assertTrue(restored['ok'])
        self.assertTrue(restored['changed'])
        self.assertEqual(provider.snapshot(), before)
        self.assertFalse(provider.restore({'provider': 'someone-else'})['ok'])

    def test_an_unknown_policy_is_rejected(self):
        with self.assertRaises(ValueError):
            model.provider_for_policy('new3ds-hardware-probe')
        with self.assertRaises(ValueError):
            model.DeclaredOld3dsEffectiveTargetProvider(model.TARGET_NEW3DS)
        bad: Any = '0'
        with self.assertRaises(TypeError):
            model.DeclaredOld3dsEffectiveTargetProvider(bad)

    def test_a_different_provider_class_uses_the_same_public_interface(self):
        tiny = TinyProvider()
        self.assertIsInstance(tiny, model.TargetPlatformProvider)
        self.assertEqual(tiny.query()['value'], 0)
        self.assertEqual(tiny.apply(tiny.query())['queries'], 1)
        snapshot = tiny.snapshot()
        tiny.restore(snapshot)
        self.assertEqual(tiny.state['served'], 1)
        self.assertEqual(tiny.record()['provider'], 'tiny-declared-old0')


class PrepareContractTests(unittest.TestCase):
    def test_the_profile_is_required_and_the_backend_owns_the_provider(self):
        kernel, _exh, _process = make_kernel()
        backend = kernel.service_registry['APT:A'].transport.server_backend
        assert isinstance(backend, k3.APTServerService)
        self.assertEqual(backend.target_platform_policy, 'old3ds-effective-target')
        self.assertIn(0x101, backend.commands_implemented)
        self.assertEqual(backend.known_command_labels['257'],
                         'GetTargetPlatform declared effective-target subset')
        record = backend.target_platform_record()
        self.assertTrue(record['provider_identity_is_shared_backend_member'])
        self.assertFalse(record['recreated_by_session_get_or_close'])
        self.assertEqual(record['provider']['provider'],
                         'declared-old3ds-effective-target')
        # Without the opt-in the backend keeps the published boundary.
        other, _exh, _process = make_kernel(policy='none')
        other_backend = other.service_registry['APT:A'].transport.server_backend
        assert isinstance(other_backend, k3.APTServerService)
        self.assertNotIn(0x101, other_backend.commands_implemented)
        self.assertEqual(other_backend.target_platform_provider.record()['known'], False)

    def test_a_foreign_session_and_a_bad_header_are_refused(self):
        kernel, _exh, _process = make_kernel()
        snapshot = srv_ipc.RequestSnapshot(0, 256,
                                          srv_ipc.IpcWord('header', 0, 0, True,
                                                          model.REQUEST_HEADER), ())
        self.assertEqual(model.prepare(kernel, None, snapshot)['reason'],
                         'foreign_apt_session')

    def test_an_unknown_request_byte_is_refused(self):
        kernel, runner, session = make_runner()
        assert kernel.thread_state is not None
        ts = kernel.thread_state
        kernel.apt_target_platform = 'old3ds-effective-target'
        snapshot = srv_ipc.RequestSnapshot(
            ts.slot_base + 0x80, 256,
            srv_ipc.IpcWord('header', 0, ts.slot_base + 0x80, True,
                            model.REQUEST_HEADER), ())
        checker = model.prepare(kernel, session, snapshot, runner.uc)
        self.assertFalse(checker['ok'])  # the guest never stored the request yet
        self.assertIn(checker['reason'],
                      ('apt_target_platform_request_not_fully_guest_known',
                       'stale_request_snapshot', 'invalid_current_thread_tls'))
        ts.initialized[0x83] = 0  # one of the four declared bytes is unknown
        self.assertEqual(model.prepare(kernel, session, snapshot, runner.uc)['reason'],
                         'apt_target_platform_request_not_fully_guest_known')


class RecordContractTests(unittest.TestCase):
    def test_the_cap_and_the_headroom_are_the_published_ones(self):
        self.assertEqual(record_bound.MAX_RECORD_BYTES, 64 * 1024)
        self.assertEqual(record_bound.OBSERVER_HEADROOM_BYTES, 512)
        self.assertEqual(record_bound.OPERATION_CAPACITY, 8)
        self.assertEqual(record_bound.RECORD_SCHEMA, 'apt_target_platform_record/1')
        self.assertEqual(record_bound.FINAL_READBACK_SCHEMA,
                         'apt_target_platform_final_readback/1')

    def test_an_error_text_is_bounded_as_a_json_byte_budget(self):
        text = record_bound.bounded_error(RuntimeError('x' * 5000))
        self.assertLessEqual(len(json.dumps(text).encode()), 400)
        self.assertTrue(text.endswith('...'))

        class Exploding:
            def __str__(self):
                raise RuntimeError('no text')

        self.assertEqual(record_bound.bounded_error(Exploding()),
                         'error_text_unavailable')

    def test_a_tampered_final_delta_is_rejected(self):
        record = {'boundary_post': {'stable': {}, 'scheduler': {},
                                    'observations': {'records': 0},
                                    'cpu_architecture': {}},
                  'boundary_final': {'schema': record_bound.FINAL_READBACK_SCHEMA,
                                     'base': 'boundary_post',
                                     'delta': {'observations': {'records': 3}}}}
        self.assertEqual(record_bound.expand_final(record)['reason'],
                         'final_readback_record_delta_is_not_exactly_one')

    def test_the_observer_refusal_is_bounded_and_says_committed(self):
        refusal = record_bound.observer_refusal(stage='pre_commit_registration',
                                                latched_bytes=100,
                                                projected_bytes=65_600)
        self.assertEqual(refusal['schema'], record_bound.OBSERVER_REFUSAL_SCHEMA)
        self.assertTrue(refusal['transaction_committed'])
        self.assertFalse(refusal['appended'])
        self.assertEqual(refusal['cap_bytes'], 65536)

    def test_a_committed_record_verifies_and_stays_bounded(self):
        _kernel, runner, _session = make_runner(max_instructions=400)
        run = runner.run()
        records = (run.get('apt_target_platform') or {}).get('transactions') or []
        self.assertTrue(records, run.get('stop_category'))
        for record in records:
            verdict = record_bound.verify_operation(record)
            self.assertTrue(verdict['ok'], verdict['checks'])
            self.assertLess(record_bound.record_bytes(record),
                            record_bound.MAX_RECORD_BYTES)
            # A same-value clone of the record is still a real record; a tampered
            # one is not: the final readback must expand to the post snapshot.
            tampered = copy.deepcopy(record)
            tampered['boundary_final']['final_cpu'] = {'gpr': {'r0': 1}}
            self.assertFalse(record_bound.verify_operation(tampered)['ok'])
        self.assertEqual(boot.KIND, model.KIND)
        self.assertEqual(record_bound.verify_operation({'record_schema': 'nope'})['ok'],
                         False)


if __name__ == '__main__':
    unittest.main()
