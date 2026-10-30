"""Bounded, schema-versioned WaitN block record: 64KiB cap, deduped fresh final, tamper.

Two layers:

* pure metadata tests build synthetic boundary snapshots and verify the canonical
  digest/expansion contract with the test's OWN ``json``/``hashlib`` code (the
  production helpers are only the subject, never the oracle);
* real Kernel3DS/ThreadManager/Unicorn tests reuse the accepted three-thread mixed
  ServiceEvent/ApplicationEvent fixture, include the two real native observer hooks
  and prove: the complete committed record is under the unchanged 64KiB cap, the
  pre/post strong facts are still independently readable, the actual fresh final
  read equals the reconstructible post+delta snapshot, near-cap observation growth
  is refused honestly post-commit, and an oversized base rolls back for real.

Host Unicorn only; no original game, no capture file is an input.
"""
from __future__ import annotations

import copy
import hashlib
import json
import unittest
from typing import Any, cast
from unittest import mock

from unicorn import UC_HOOK_CODE

import ready_context_binding
import test_wait_n_block
import wait_n_block_boot
import wait_n_block_record as record_bound
from test_wait_n_block_transaction import (
    BINDING_PC,
    CALLER_PC,
    LITERAL_PC,
    RETURN_BRANCH_PC,
    STORE_PC,
    fixture,
    state,
)

MAX = 64 * 1024
PARTS = ('stable', 'scheduler', 'observations', 'cpu_architecture')


def canon(value):
    """Independent canonical JSON: sorted keys, compact separators, ASCII."""
    return json.dumps(value, sort_keys=True, separators=(',', ':'),
                      ensure_ascii=True).encode('ascii')


def sha(value):
    return hashlib.sha256(canon(value)).hexdigest()


def serialized(record):
    return len(json.dumps(record).encode())


def synthetic_snapshot(records=0, marker='pre'):
    return {
        'stable': {'conserved': {'app_commit': 1}, 'marker': marker,
                   'handles': {'open': 1, 'objects': [{'handle': 1, 'type': 'T'}]}},
        'scheduler': {'current_id': 3, 'status': {'1': 'Ready', '3': 'Running'}},
        'observations': {'records': records, 'count': 10, 'events': 2},
        'cpu_architecture': {'gpr': {'pc': 0x100480, 'lr': 0x100200},
                             'tpidruro': 0x20000000, 'spsr': 0x10},
    }


def synthetic_pair():
    post = synthetic_snapshot(records=0)
    final = synthetic_snapshot(records=1, marker='pre')
    return post, final


def synthetic_record():
    post, final = synthetic_pair()
    return {
        'kind': 'wait_n_block_zero_ready',
        'record_schema': record_bound.RECORD_SCHEMA,
        'boundary_pre': synthetic_snapshot(records=0),
        'boundary_post': post,
        'boundary_final': record_bound.final_readback(
            final, post, appended_index=0, hook_count=9),
        'final_cpu': copy.deepcopy(final['cpu_architecture']),
        'linearization': {'post_record_boundary_verified': True,
                          'post_record_cpu_verified': True,
                          'container_identities_verified': True,
                          'binding_consumed_verified': True,
                          'record_appended_before_verification_withdrawable': True},
    }


def padded_record(nbytes):
    probe = {'pad': ''}
    return {'pad': 'x' * (nbytes - serialized(probe))}


class PureRecordBoundTests(unittest.TestCase):
    def test_cap_is_the_unchanged_strict_64k_serialized_gate(self):
        self.assertEqual(record_bound.MAX_RECORD_BYTES, 65536)
        self.assertEqual(MAX, record_bound.MAX_RECORD_BYTES)
        under = padded_record(65535)
        at = padded_record(65536)
        self.assertEqual(serialized(under), 65535)
        self.assertEqual(serialized(at), 65536)
        self.assertEqual(record_bound.record_bytes(under), serialized(under))
        self.assertTrue(record_bound.within_bound(under))
        self.assertFalse(record_bound.within_bound(at))
        # Commit additionally reserves the proven observer-refusal headroom.
        self.assertFalse(record_bound.within_commit_bound(under))
        self.assertLess(record_bound.OBSERVER_HEADROOM_BYTES, MAX)
        refusal = record_bound.observer_refusal(stage='second_hook',
                                                latched_bytes=65535,
                                                projected_bytes=65536)
        self.assertLessEqual(serialized({'capacity_refusal': refusal}) + 8,
                             record_bound.OBSERVER_HEADROOM_BYTES)

    def test_final_readback_digests_come_from_the_actual_final_values(self):
        post, final = synthetic_pair()
        readback = record_bound.final_readback(final, post, appended_index=0, hook_count=7)
        self.assertEqual(readback['schema'], record_bound.FINAL_READBACK_SCHEMA)
        self.assertEqual(readback['base'], 'boundary_post')
        self.assertEqual(readback['delta'], {'observations': {'records': 1}})
        self.assertEqual(set(readback['parts_sha256']), set(PARTS))
        for name in PARTS:
            self.assertEqual(readback['parts_sha256'][name], sha(final[name]), name)
        self.assertEqual(readback['sha256'], sha(final))
        self.assertEqual(readback['final_cpu'], final['cpu_architecture'])
        self.assertTrue(readback['provenance']['read_after_record_append'])
        self.assertFalse(readback['provenance']['reconstructed_from_post'])
        self.assertEqual(readback['provenance']['record_count_at_read'], 1)
        # The deduplicated final is a bounded fixed-shape reference, not a copy.
        self.assertLess(serialized(readback), 2048)
        for name in PARTS:
            self.assertNotIn(name, readback)
        self.assertNotIn('boundary_post', readback)

    def test_expand_final_reconstructs_the_actual_final_exactly(self):
        _post, final = synthetic_pair()
        record = synthetic_record()
        expanded = record_bound.expand_final(record)
        self.assertTrue(expanded['ok'], expanded['reason'])
        self.assertEqual(expanded['final'], final)
        self.assertEqual(expanded['final']['observations']['records'],
                         record['boundary_post']['observations']['records'] + 1)

    def test_tamper_of_post_delta_or_any_digest_is_rejected(self):
        mutations = {
            'post_value': lambda r: r['boundary_post']['scheduler'].update({'current_id': 4}),
            'post_stable': lambda r: r['boundary_post']['stable'].update({'marker': 'tamper'}),
            'delta_not_plus_one': lambda r: r['boundary_final']['delta'].update(
                {'observations': {'records': 2}}),
            'delta_extra_part': lambda r: r['boundary_final']['delta'].update(
                {'stable': {'marker': 'pre'}}),
            'delta_extra_field': lambda r: r['boundary_final']['delta']['observations'].update(
                {'count': 11}),
            'part_digest': lambda r: r['boundary_final']['parts_sha256'].update(
                {'stable': '0' * 64}),
            'whole_digest': lambda r: r['boundary_final'].update({'sha256': '0' * 64}),
            'final_cpu': lambda r: r['boundary_final']['final_cpu']['gpr'].update({'pc': 1}),
            'provenance_order': lambda r: r['boundary_final']['provenance'].update(
                {'read_after_record_append': False}),
            'provenance_count': lambda r: r['boundary_final']['provenance'].update(
                {'record_count_at_read': 9}),
            'provenance_reconstructed': lambda r: r['boundary_final']['provenance'].update(
                {'reconstructed_from_post': True}),
            'schema': lambda r: r['boundary_final'].update({'schema': 'other/1'}),
            'base': lambda r: r['boundary_final'].update({'base': 'boundary_pre'}),
            'drop_final_cpu': lambda r: r['boundary_final'].pop('final_cpu'),
        }
        for name, mutate in mutations.items():
            with self.subTest(mutation=name):
                record = synthetic_record()
                mutate(record)
                result = record_bound.expand_final(record)
                self.assertFalse(result['ok'], name)
                self.assertIsNone(result['final'])
                self.assertIsNotNone(result['reason'])
                self.assertFalse(record_bound.verify_record(record)['ok'])

    def test_verify_record_rejects_schema_and_bound_violations(self):
        record = synthetic_record()
        result = record_bound.verify_record(record)
        self.assertTrue(result['ok'], result)
        self.assertLess(result['bytes'], MAX)
        broken = copy.deepcopy(record)
        broken['record_schema'] = 'wait_n_block_record/1'
        self.assertFalse(record_bound.verify_record(broken)['ok'])
        big = copy.deepcopy(record)
        big['padding'] = 'x' * MAX
        self.assertGreater(serialized(big), MAX)
        self.assertFalse(record_bound.verify_record(big)['checks']['within_bound'])


def run_two_native_hooks(runner, uc):
    executed = []

    def hook(active, address, size, data):
        executed.append(address)
        wait_n_block_boot.observe(runner, active, address, size)

    handle = uc.hook_add(UC_HOOK_CODE, hook, begin=RETURN_BRANCH_PC, end=LITERAL_PC)
    try:
        uc.emu_start(BINDING_PC, 0, count=4)
    finally:
        uc.hook_del(handle)
    return executed


def commit(runner, uc):
    requested = wait_n_block_boot.request(runner, uc, test_wait_n_block.TRAP_PC,
                                          bytes.fromhex('250000ef'), 'arm', 4)
    assert requested['ok'], requested
    return wait_n_block_boot.apply_transition(runner, uc)


class RealRecordBoundTests(unittest.TestCase):
    def test_complete_record_with_both_native_hooks_is_under_the_cap(self):
        k, runner, _refs, events, uc = fixture()
        result = commit(runner, uc)
        self.assertTrue(result['ok'], result)
        record = result['record']
        self.assertIs(record, cast(Any, runner).wait_n_block_transactions[-1])
        self.assertEqual(record['record_schema'], record_bound.RECORD_SCHEMA)
        self.assertLess(serialized(record), MAX)
        # Pre/post strong graph facts stay independent and complete.
        for snapshot in (record['boundary_pre'], record['boundary_post']):
            self.assertEqual(set(snapshot), set(PARTS))
        pre, post = record['boundary_pre'], record['boundary_post']
        for fact in ('conserved', 'event_registry', 'apt_application', 'handles',
                     'sm_registry', 'peers', 'guest_memory', 'archives', 'mutex'):
            self.assertIn(fact, pre['stable'])
            self.assertIn(fact, post['stable'])
        self.assertIn('memberships', post['scheduler'])
        self.assertIn('retentions', post['scheduler'])
        self.assertEqual(record['child']['saved_pc'], test_wait_n_block.TRAP_PC)
        self.assertEqual(record['members'][0]['ref_type'], 'ServiceEventRef')
        self.assertEqual(record['members'][2]['ref_type'], 'ApplicationEventRef')
        self.assertFalse(record['events_consumed'] or record['pending_consumed'])
        self.assertFalse(record['timer_scheduled'] or record['wake_implemented'])
        self.assertFalse(record['guest_resumed_at_commit'])
        self.assertEqual(post['observations']['records'],
                         pre['observations']['records'])  # append happens after post
        self.assertEqual(record['boundary_final']['delta'],
                         {'observations': {'records': post['observations']['records'] + 1}})
        self.assertEqual(record['linearization']['record_cap_bytes'], MAX)
        self.assertEqual(record['linearization']['observer_capacity_policy'],
                         record_bound.OBSERVER_CAPACITY_POLICY)
        self.assertEqual(record['linearization']['record_serialized_bytes_before_observers'],
                         serialized(record))  # measured at commit, before any hook growth
        self.assertLess(record['linearization']['record_serialized_bytes_before_observers'],
                        MAX - record_bound.OBSERVER_HEADROOM_BYTES)
        # The actual fresh final read is reconstructible from post + the exact delta
        # and every stored digest matches the test's independent recomputation.
        readback = record['boundary_final']
        self.assertEqual(readback['provenance']['record_count_at_read'],
                         post['observations']['records'] + 1)
        self.assertLess(serialized(readback), serialized(post) // 4)
        expected_final = copy.deepcopy(post)
        expected_final['observations']['records'] = post['observations']['records'] + 1
        for name in PARTS:
            self.assertEqual(readback['parts_sha256'][name], sha(expected_final[name]), name)
        self.assertEqual(readback['sha256'], sha(expected_final))
        self.assertEqual(readback['final_cpu'], expected_final['cpu_architecture'])
        expanded = record_bound.expand_final(record)
        self.assertTrue(expanded['ok'], expanded['reason'])
        self.assertEqual(expanded['final'], expected_final)
        self.assertEqual(record['final_cpu'], expected_final['cpu_architecture'])
        self.assertTrue(wait_n_block_record_verified(record))
        # Both real native observer hooks grow the same committed record and it
        # still fits; the witness stays honest and the expansion is unchanged.
        executed = run_two_native_hooks(runner, uc)
        self.assertEqual(executed, [BINDING_PC, RETURN_BRANCH_PC, CALLER_PC, STORE_PC])
        self.assertFalse(runner.stopped)
        observer = record['observers'][0]
        self.assertEqual(len(observer['instructions']), 2)
        self.assertTrue(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertNotIn('capacity_refusal', observer)
        self.assertLess(serialized(record), MAX)
        self.assertEqual(record_bound.expand_final(record)['final'], expected_final)
        self.assertTrue(wait_n_block_record_verified(record))
        # The committed facts are untouched by the dedup and the observer growth.
        manager = k.thread_manager
        assert manager is not None
        self.assertEqual((manager.status[3], manager.status[1]), ('WaitSynchAny', 'Running'))
        self.assertIs(manager.waits[3].backings[0], events[0])
        self.assertEqual([m['retained'] for m in record['members']], [1, 1, 1])
        self.assertFalse(record['result_ready'] or record['svc_complete'])
        self.assertTrue(record['ready_main']['restored_architecture_is_binding'])
        self.assertEqual(record['ready_main']['origin'], 'apt_mutex_release_transfer')
        self.assertEqual(ready_context_binding.lookup(k, uc, manager, manager.primary)['ok'],
                         False)

    def test_near_cap_observer_growth_is_refused_bounded_postcommit(self):
        k, runner, _refs, _events, uc = fixture()
        handles = k.handles
        assert handles is not None
        for _ in range(125):
            handles.allocate('AddressArbiter', 0, 0)
        result = commit(runner, uc)
        self.assertTrue(result['ok'], result)
        record = result['record']
        base = serialized(record)
        self.assertLess(base + record_bound.OBSERVER_HEADROOM_BYTES, MAX)
        self.assertGreater(base, 60000)  # genuinely near the cap, not a token test
        run_two_native_hooks(runner, uc)
        self.assertTrue(runner.stopped)
        self.assertIn(runner.stop_category,
                      ('wait_n_block_observer_record_capacity',))
        self.assertIs(runner.stop_detail['transaction_committed'], True)
        self.assertFalse(runner.stop_detail['guest_continued'])
        detail = runner.stop_detail['capacity_refusal']
        self.assertEqual(detail['schema'], record_bound.OBSERVER_REFUSAL_SCHEMA)
        self.assertFalse(detail['appended'])
        self.assertFalse(detail['record_complete'])
        self.assertEqual(detail['cap_bytes'], MAX)
        self.assertGreaterEqual(detail['projected_bytes_with_append'],
                                MAX - record_bound.OBSERVER_HEADROOM_BYTES)
        self.assertLessEqual(serialized({'capacity_refusal': detail}) + 8,
                             record_bound.OBSERVER_HEADROOM_BYTES)
        observer = record['observers'][0]
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
        self.assertEqual(len(observer['instructions']), 1)
        self.assertNotIn('next_readback', observer['instructions'][0])
        self.assertEqual(observer['capacity_refusal'], detail)
        # Honest post-commit state, not a fabricated rollback and not a native hint.
        self.assertLess(serialized(record), MAX)
        self.assertIs(cast(Any, runner).wait_n_block_transactions[-1], record)
        self.assertEqual(state(k, runner)['records'], 1)
        manager = k.thread_manager
        assert manager is not None
        self.assertEqual(manager.status[3], 'WaitSynchAny')
        self.assertEqual(manager.status[1], 'Running')
        self.assertIs(manager.waits[3].backings[0], _events[0])
        self.assertEqual([m['retained'] for m in record['members']], [1, 1, 1])
        self.assertFalse(record['result_ready'] or record['svc_complete'])
        self.assertTrue(record_bound.expand_final(record)['ok'])

    def test_oversized_base_rolls_back_for_real_without_resuming_the_guest(self):
        k, runner, _refs, _events, uc = fixture()
        handles = k.handles
        assert handles is not None
        for _ in range(140):
            handles.allocate('AddressArbiter', 0, 0)
        requested = wait_n_block_boot.request(
            runner, uc, test_wait_n_block.TRAP_PC,
            bytes.fromhex('250000ef'), 'arm', 4)
        self.assertTrue(requested['ok'], requested)
        before = state(k, runner)
        count_before = runner.count
        result = wait_n_block_boot.apply_transition(runner, uc)
        self.assertFalse(result['ok'], result)
        self.assertEqual(result['reason'], 'wait_n_block_transaction_rolled_back')
        self.assertIs(result['transaction_committed'], False)
        self.assertFalse(result['guest_resumed'])
        self.assertEqual(result['stage'], 'linearization')
        self.assertTrue(result['restoration_confirmed'])
        self.assertLess(len(result['error']), 256)
        self.assertIn('64KiB bound', result['error'])
        self.assertNotIn('Traceback', result['error'])
        self.assertEqual(runner.count, count_before)  # no guest instruction ran
        self.assertEqual(len(getattr(runner, 'wait_n_block_transactions', ())), 0)
        now = state(k, runner)
        self.assertEqual(now['architecture'], before['architecture'])
        for key in now:
            if key in ('exclusive', 'architecture'):
                continue
            self.assertEqual(now[key], before[key], key)
        manager = k.thread_manager
        assert manager is not None
        self.assertIs(k.thread_state, manager.threads[3])
        self.assertEqual(manager.current_id, manager.threads[3].thread_id)
        self.assertNotIn(3, manager.waits)
        self.assertTrue(ready_context_binding.lookup(k, uc, manager, manager.primary)['ok'])
        self.assertEqual(wait_n_block_boot.binding_count(runner), 0)
        self.assertFalse(any(getattr(backing, 'signaled', False) for backing in _events))


def _pad_record_to(record, target_bytes):
    """Test-only exact padding: JSON size grows by exactly one byte per added 'x'."""
    base = len(json.dumps({**record, 'trailer_padding': ''}).encode())
    assert target_bytes >= base, (target_bytes, base)
    low, high = 0, target_bytes
    while low < high:
        middle = (low + high + 1) // 2
        size = len(json.dumps({**record, 'trailer_padding': 'x' * middle}).encode())
        if size <= target_bytes:
            low = middle
        else:
            high = middle - 1
    padded = dict(record)
    padded['trailer_padding'] = 'x' * low
    assert len(json.dumps(padded).encode()) == target_bytes
    return padded


class UnprintableObserverError(Exception):
    def __str__(self):
        raise ValueError('no printable text')


class ObserverErrorByteCapTests(unittest.TestCase):
    """Post-commit observer error text is a JSON BYTE budget on the real boot path."""

    def test_bounded_error_helpers_are_json_byte_bounded(self):
        record = record_bound
        samples = ('错' * 400, '"\\' * 500, 'A' * 4000)
        for text in samples:
            self.assertGreater(len(json.dumps(text).encode()), record.ERROR_JSON_BYTES)
            bounded = record.bounded_error(RuntimeError(text))
            self.assertLessEqual(len(json.dumps(bounded).encode()),
                                 record.ERROR_JSON_BYTES)
            self.assertNotEqual(bounded, text)
            self.assertTrue(bounded.endswith('...'))
        unprintable = record.bounded_error(UnprintableObserverError())
        self.assertEqual(unprintable, record.UNPRINTABLE_ERROR)
        self.assertLessEqual(len(json.dumps(unprintable).encode()),
                             record.ERROR_JSON_BYTES)
        self.assertLessEqual(record.json_text_bytes(unprintable)
                             + record.ERROR_METADATA_OVERHEAD_BYTES,
                             record.OBSERVER_HEADROOM_BYTES)

    def test_near_cap_committed_record_observer_error_append_is_byte_capped(self):
        captured = {}
        real_record = wait_n_block_boot._record

        def capture(*args, **kwargs):
            record = real_record(*args, **kwargs)
            captured['at_build'] = serialized(record)
            return record

        _k, runner, _refs, _events, uc = fixture()
        with mock.patch.object(wait_n_block_boot, '_record', side_effect=capture):
            measured = commit(runner, uc)
        self.assertTrue(measured['ok'], measured)
        record = measured['record']
        natural = serialized(record)
        wait_n_block_boot.observe(runner, uc, BINDING_PC, 4)  # first hook only
        entry = serialized(record) - natural
        self.assertGreater(entry, 0)
        headroom = record_bound.OBSERVER_HEADROOM_BYTES
        target_after_first = MAX - headroom - 1
        target_commit = target_after_first - entry
        self.assertGreater(target_commit, natural)
        self.assertLess(target_commit + headroom, MAX)
        target_build = captured['at_build'] + (target_commit - natural)

        variants = (('cjk_400', lambda: RuntimeError('错' * 400)),
                    ('quotes_backslashes', lambda: RuntimeError('"\\' * 500)),
                    ('ascii_4000', lambda: RuntimeError('A' * 4000)),
                    ('unprintable', UnprintableObserverError))
        for name, factory in variants:
            with self.subTest(variant=name):
                _k, runner, _refs, events, uc = fixture()

                def padded(*args, **kwargs):
                    return _pad_record_to(real_record(*args, **kwargs), target_build)

                with mock.patch.object(wait_n_block_boot, '_record', side_effect=padded):
                    result = commit(runner, uc)
                self.assertTrue(result['ok'], result)
                record = result['record']
                self.assertEqual(serialized(record), target_commit)
                wait_n_block_boot.observe(runner, uc, BINDING_PC, 4)
                self.assertFalse(runner.stopped, runner.stop_detail)
                self.assertEqual(serialized(record), target_after_first)
                self.assertEqual(serialized(record) + headroom, MAX - 1)
                with mock.patch.object(wait_n_block_boot.thread_boot, 'snapshot',
                                       side_effect=factory()):
                    wait_n_block_boot.observe(runner, uc, CALLER_PC, 4)
                self.assertTrue(runner.stopped)
                self.assertEqual(runner.stop_category,
                                 'wait_n_block_observer_identity_mismatch')
                stop = runner.stop_detail
                self.assertIs(stop['terminal'], True)
                self.assertIs(stop['transaction_committed'], True)
                self.assertFalse(stop['guest_continued'])
                self.assertIs(stop['identity_failure_recorded'], True)
                self.assertNotIn('restoration_confirmed', stop)
                self.assertNotIn('rollback_error', stop)
                self.assertLessEqual(len(json.dumps(stop['error']).encode()),
                                     record_bound.ERROR_JSON_BYTES)
                observer = record['observers'][0]
                self.assertFalse(observer['native_guest_executed_by_owner'])
                self.assertEqual(observer['native_execution_witness'],
                                 'incomplete_not_witnessed')
                self.assertEqual(len(observer['instructions']), 1)
                self.assertNotIn('next_readback', observer['instructions'][0])
                self.assertLessEqual(len(json.dumps(observer['identity_failure']).encode()),
                                     record_bound.ERROR_JSON_BYTES)
                final = serialized(record)
                self.assertLess(final, MAX)
                self.assertGreaterEqual(final, MAX - headroom)
                self.assertEqual(len(cast(Any, runner).wait_n_block_transactions), 1)
                manager = _k.thread_manager
                assert manager is not None
                self.assertEqual(manager.status[3], 'WaitSynchAny')
                self.assertEqual(manager.status[1], 'Running')
                self.assertIs(manager.waits[3].backings[0], events[0])
                self.assertEqual([m['retained'] for m in record['members']], [1, 1, 1])
                self.assertTrue(record_bound.expand_final(record)['ok'])
                json.dumps(record)


def wait_n_block_record_verified(record):
    return record_bound.verify_record(record)['ok']


if __name__ == '__main__':
    unittest.main()
