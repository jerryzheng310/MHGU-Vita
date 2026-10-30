"""Scale / record-bound tests for the primary/no-waiter release transaction.

The accepted capture's record is ~58 KB, so the 64 KiB bound must be proven for a
namespace at the ORIGINAL scene's magnitude (17 handles) and for much larger real
namespaces, without ever appending an oversized record after the commit:

* a 17-handle namespace (mutex ref + real typed non-mutex aliases) still commits
  with the FULL pre/post copies and stays below ``65536 - 512`` bytes;
* a much larger real namespace switches to the transparent deduplicated post
  readback (``boundary_pre`` reference + exact per-part delta + actual part/whole
  digests + actual CPU) and still stays below the bound;
* if even that cannot fit, the transaction is REFUSED BEFORE the append with a
  confirmed rollback (``transaction_committed=False``) and no publication.

Every handle added here is a real typed object allocated through the real
``Kernel3DS`` handle namespace; nothing is fabricated and no original code runs.
"""
from __future__ import annotations

import json
import unittest
from typing import Any, cast
from unittest import mock

import apt_init_3ds
import apt_mutex_reacquire_record as record_bound
import apt_owner_primary_cycle_3ds as model
import apt_owner_primary_cycle_boot as boot
import event_3ds
import kernel_3ds
import notification_3ds
import test_apt_owner_primary_cycle as base


def live(target: object) -> Any:
    """Typed Any view used by the deliberately hostile negative tests."""
    return cast(Any, target)


def add_alias_pairs(k, pairs):
    """Allocate real typed NON-mutex alias handles (2 per pair group) on the live kernel."""
    manager, handles = live(k).thread_manager, live(k).handles
    service = live(k).srv_service()
    process = service.notification_registry.records[live(k).process_identity.pid]
    application = live(k).service_registry['APT:A'].transport.server_backend.application
    for _ in range(pairs):
        for event in (application.notification_event, application.parameter_event):
            handles.allocate('ServiceEventRef', 0, 0,
                             session=apt_init_3ds.ServiceEventRef(event, live(k).process_identity.pid, 0, 0))
        for backing in list(k.event_registry.live.values()):
            handles.allocate('ApplicationEventRef', 0, 0, session=event_3ds.EventRef(backing, 0, 0))
        handles.allocate('SemaphoreRef', 0, 0,
                         session=notification_3ds.SemaphoreRef(process.semaphore, 0, 0))
        for tid in (2, 3):
            handles.allocate('ThreadRef', 0, 0,
                             session=kernel_3ds.ThreadRef(manager.threads[tid], 0, 0, 0))


def run_release(pairs):
    k, runner, uc, backing, handle = base.fixture()
    if pairs:
        add_alias_pairs(k, pairs)
    plan = base.staged(k, runner, uc, handle)
    assert plan.get('ok'), plan
    before = (base.fingerprint(k, runner), base.mutex_fingerprint(backing))
    outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                'uc': uc, 'pc': base.TRAP_PC})
    return k, runner, uc, backing, handle, outcome, before


class RecordScaleTests(unittest.TestCase):
    def test_original_magnitude_namespace_commits_full_and_bounded(self):
        k, runner, uc, backing, handle, outcome, before = run_release(1)
        self.assertTrue(outcome['ok'], outcome)
        handles = live(k).handles
        assert handles is not None
        self.assertGreaterEqual(handles.open_count, 17)
        record = runner.release_transactions[-1]
        self.assertEqual(record['history']['record_mode'], 'full')
        self.assertIn('boundary_post', record['history'])
        self.assertLess(record_bound.record_bytes(record) + boot.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)
        checks = record['history']['boundary_checks']
        self.assertTrue(all(value is True for key, value in checks.items()
                            if key != 'stable_components'))
        self.assertTrue(all(checks['stable_components'].values()))
        self.assertEqual(record['history']['mutex_priority_before'], 48)
        self.assertEqual(record['history']['mutex_priority_after'], 48)

    def test_larger_namespace_dedupes_the_post_boundary_transparently(self):
        k, runner, uc, backing, handle, outcome, before = run_release(4)
        self.assertTrue(outcome['ok'], outcome)
        handles = live(k).handles
        assert handles is not None
        self.assertGreaterEqual(handles.open_count, 38)
        record = runner.release_transactions[-1]
        history = record['history']
        self.assertEqual(history['record_mode'], 'deduplicated_post')
        self.assertNotIn('boundary_post', history)
        readback = history['boundary_post_readback']
        self.assertEqual(readback['schema'], 'apt_owner_primary_cycle_post_readback/1')
        self.assertEqual(readback['base'], 'boundary_pre')
        self.assertFalse(readback['provenance']['reconstructed_from_pre'])
        self.assertLess(record_bound.record_bytes(record) + boot.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)
        # The deduplicated post is RECOMPUTABLE from boundary_pre + the exact delta,
        # and its digests are the ACTUAL fresh read's digests.
        pre = history['boundary_pre']
        reconstructed = json.loads(json.dumps(pre))
        for part, fields in readback['delta'].items():
            reconstructed[part].update(fields)
        parts = {part: record_bound.canonical_sha256(reconstructed[part])
                 for part in boot.FINAL_PARTS}
        self.assertEqual(readback['parts_sha256'], parts)
        composite = {part: reconstructed[part] for part in boot.FINAL_PARTS}
        self.assertEqual(readback['sha256'], record_bound.canonical_sha256(composite))
        self.assertEqual(readback['final_cpu'], reconstructed['cpu_architecture'])
        checks = history['boundary_checks']
        self.assertTrue(all(value is True for key, value in checks.items()
                            if key != 'stable_components'))
        self.assertEqual(history['ready_competitors'], 0)
        self.assertEqual(history['wakeups'], 0)

    def test_record_that_cannot_fit_is_refused_before_the_commit(self):
        k, runner, uc, backing, handle = base.fixture()
        add_alias_pairs(k, 4)
        plan = base.staged(k, runner, uc, handle)
        before = (base.fingerprint(k, runner), base.mutex_fingerprint(backing))
        count = len(runner.release_transactions)
        with mock.patch.object(boot, 'MAX_RECORD_BYTES', 40_000):
            outcome = boot.apply_transition(runner, uc, {'kind': model.KIND, 'plan': plan,
                                                         'uc': uc, 'pc': base.TRAP_PC})
        self.assertFalse(outcome['ok'], outcome)
        self.assertEqual(outcome['reason'], 'primary_cycle_transaction_rolled_back', outcome)
        self.assertIs(outcome['transaction_committed'], False)
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertIn('64KiB bound', outcome['error'])
        self.assertEqual(len(runner.release_transactions), count)
        self.assertEqual((base.fingerprint(k, runner), base.mutex_fingerprint(backing)), before)
        self.assertEqual(boot.binding_count(runner), 0)


if __name__ == '__main__':
    unittest.main()
