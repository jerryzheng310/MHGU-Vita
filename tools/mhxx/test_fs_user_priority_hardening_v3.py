"""review-v3: the post-commit metadata FREEZE must be plain JSON data.

A callback can insert a ``str``/``list``/``dict`` SUBCLASS with a custom
``__deepcopy__``.  The previous helper copied frozen leaves with
``copy.deepcopy`` during both the dry run and the real in-place commit, so the
second copy could grow or raise after the real record had already been touched.
The committed record must instead be materialised as an exclusive, plain-JSON
tree BEFORE the prospective seal/commit; unknown or non-JSON values are refused
without evaluating any user copy hook and without touching the committed record.
"""
from __future__ import annotations

import importlib.util
import json
import struct
import tempfile
import unittest
from pathlib import Path

import fs_priority_boot
import fs_registration_boot as shared

RESERVE = shared.OBSERVER_HEADROOM_BYTES
CAP = shared.MAX_RECORD_BYTES
PRODUCER = (Path(__file__).resolve().parents[2] / 'docs/evidence/runtime'
            / 'code-boot-fs-user-priority-model/review-v2/durable-producer-v1.py')


def _load_producer():
    spec = importlib.util.spec_from_file_location('durable_producer_v1', PRODUCER)
    assert spec is not None and spec.loader is not None
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class HostileStr(str):
    copies = 0

    def __deepcopy__(self, memo):  # noqa: D401 - deliberately hostile
        type(self).copies += 1
        if type(self).copies == 1:
            return str(self)
        return 'x' * 70000


class HostileList(list):
    copies = 0

    def __deepcopy__(self, memo):  # noqa: D401 - deliberately hostile
        type(self).copies += 1
        raise RuntimeError('foreign copy hook on a list subclass')


def _fresh_record():
    record = {'kind': 'synthetic',
              'linearization': {'record_bytes': None},
              'observers': [{'native_execution_witness': 'pending',
                             'instructions': []}],
              'pad': ''}
    assert shared._seal_record(record)
    return record


def _whole(record) -> int:
    return len(json.dumps(record).encode())


def _identities(record):
    return (id(record), id(record['linearization']), id(record['observers']),
            id(record['observers'][0]),
            id(record['observers'][0]['instructions']))


def _assert_untouched(test, record, before_bytes, before_ids) -> None:
    test.assertEqual(_whole(record), before_bytes)
    test.assertEqual(_identities(record), before_ids)
    test.assertEqual(record['serialized_bytes'], before_bytes)
    test.assertEqual(record['linearization']['record_bytes'], before_bytes)
    test.assertLess(before_bytes + RESERVE, CAP)


class PlainFreezeTests(unittest.TestCase):
    def test_a_str_subclass_is_refused_without_evaluating_any_copy_hook(self):
        HostileStr.copies = 0
        record = _fresh_record()
        before_bytes = _whole(record)
        before_ids = _identities(record)
        calls = {'n': 0}

        def mutate(target) -> None:
            calls['n'] += 1
            target['meta'] = HostileStr('ok')

        self.assertFalse(shared._postcommit_mutate(record, mutate))
        self.assertEqual(calls['n'], 1)
        self.assertEqual(HostileStr.copies, 0)
        self.assertNotIn('meta', record)
        _assert_untouched(self, record, before_bytes, before_ids)

    def test_a_list_subclass_is_refused_without_evaluating_any_copy_hook(self):
        HostileList.copies = 0
        record = _fresh_record()
        before_bytes = _whole(record)
        before_ids = _identities(record)

        def mutate(target) -> None:
            target['meta'] = HostileList([1, 2, 3])

        self.assertFalse(shared._postcommit_mutate(record, mutate))
        self.assertEqual(HostileList.copies, 0)
        self.assertNotIn('meta', record)
        _assert_untouched(self, record, before_bytes, before_ids)

    def test_plain_json_metadata_still_commits_and_keeps_the_nested_identities(self):
        record = _fresh_record()
        before_ids = _identities(record)
        self.assertTrue(shared._postcommit_mutate(
            record, lambda target: target.update(
                {'observer_truncated': True,
                 'meta': {'plain': [1, True, None, 'ok']}})))
        self.assertIs(record['observer_truncated'], True)
        self.assertEqual(record['meta'], {'plain': [1, True, None, 'ok']})
        self.assertEqual(_identities(record)[:4], before_ids[:4])
        self.assertEqual(record['serialized_bytes'], _whole(record))
        self.assertEqual(record['linearization']['record_bytes'], _whole(record))


class ProducerSceneBuilderTests(unittest.TestCase):
    def test_priority_twice_body_really_answers_two_set_priority_calls(self):
        producer = _load_producer()
        body = producer.priority_twice_body()
        literal = struct.unpack_from(
            '<I', body, producer.prio.PRIO_LITERAL_AT - producer.TEXT)[0]
        self.assertEqual(literal, fs_priority_boot.SPEC.literal)
        with tempfile.TemporaryDirectory() as td:
            result = producer.prio.run_cli(
                Path(td), body=body,
                extra=tuple(producer.sdkcli.INIT_FLAGS)
                + tuple(producer.prio.PRIORITY_FLAGS))
        self.assertEqual(result['exit'], 0)
        report = result['report']
        assert report is not None
        self.assertEqual(report['fs_user_registration']['transaction_count'], 2)
        family = report['fs_user_priority']
        self.assertEqual(family['transaction_count'], 2)
        first, second = family['transactions']
        self.assertIsNone(first['service_state']['priority_before'])
        self.assertEqual(first['service_state']['priority_after'], 0)
        self.assertEqual(second['service_state']['priority_before'], 0)
        self.assertEqual(second['service_state']['priority_after'], 0)
        self.assertEqual(first['command']['request_hex'], '4000620800000000')
        self.assertEqual(second['command']['request_hex'], '4000620800000000')
        self.assertEqual(first['reply']['kernel_write_receipt']['size'], 8)
        self.assertEqual(second['reply']['kernel_write_receipt']['size'], 8)
        self.assertTrue(report['execution']['stop_is_expected_platform_stop'])
        for txn in family['transactions']:
            self.assertEqual(txn['observers'][0]['native_execution_witness'],
                             'all_roles_and_next_hook_readback_confirmed')
            self.assertEqual(txn['serialized_bytes'],
                             len(json.dumps(txn).encode()))
            self.assertLess(txn['serialized_bytes'] + RESERVE, CAP)

    def test_sdk_absent_arm_body_has_no_registration_and_no_fs_ref_binding(self):
        producer = _load_producer()
        body = producer.prio.priority_body(with_sdk=False, follow='arm')
        with tempfile.TemporaryDirectory() as td:
            result = producer.prio.run_cli(
                Path(td), body=body,
                extra=tuple(producer.prio.PRIORITY_FLAGS))
        self.assertEqual(result['exit'], 0)
        report = result['report']
        assert report is not None
        self.assertIsNone(report.get('fs_user_registration'))
        self.assertTrue(report['execution']['stop_is_expected_platform_stop'])
        family = report['fs_user_priority']
        self.assertEqual(family['transaction_count'], 1)
        txn = family['transactions'][0]
        self.assertIsNone(txn['service_state']['priority_before'])
        self.assertEqual(txn['service_state']['priority_after'], 0)
        self.assertEqual(txn['unchanged']['program_id_bindings'], [0, 0])
        modes = [item.get('mode') for item in txn['observers'][0]['instructions']
                 if item.get('mode')]
        self.assertEqual(modes[-1], 'arm')


if __name__ == '__main__':
    unittest.main()
