"""review-v2: hook-metadata purity (D), single-evaluation post-commit metadata (E)
and the deferred reply tri-state (F).

These rows run against the REAL kernel graph and the REAL Unicorn engine (the
same ``Scene`` as the accepted 0x862 matrix).  They are regressions for the
parent's second review:

* D: ``Kernel3DS.answer_fs_user_priority`` must call ZERO replaceable plugin
  methods on EVERY SVC-hook branch (success AND refusal).  Refusal metadata is
  static (policy / class name / owned service identity / explicit
  ``record_not_queried``), never a fabricated public provider record.
* E: post-commit metadata must evaluate its mutation callback EXACTLY ONCE and
  commit a frozen delta in place, preserving the root/nested observer/list
  identities the native-witness bindings point at.  A budget failure or a
  partial callback must leave the committed record byte-for-byte untouched.
* F: the deferred reply tri-state.  Once the 8-byte reply was really written, a
  failure whose rollback is NOT confirmed (``transaction_committed=None``) must
  report the reply as unknown (``None``), never as ``False``; a fully verified
  rollback reports ``False``; a confirmed commit after a native fault reports
  ``True``/incomplete.
"""
from __future__ import annotations

import json
import unittest
from unittest import mock

import fs_priority_boot
import fs_registration_boot as shared
import fs_service_3ds
import kernel_3ds
import test_fs_user_priority as base

COMMAND = fs_service_3ds.SET_PRIORITY
SET_ZERO = fs_service_3ds.SET_PRIORITY_ZERO
TRAP = base.TRAP
Scene = base.Scene
TinyController = base.TinyController

PLUGIN_METHODS = ('available', 'supports', 'prepare', 'expected_priority',
                  'apply', 'snapshot', 'same_state', 'restore',
                  'record_completion', 'as_record')


class SpyPriorityController(TinyController):
    """Counts EVERY replaceable call; its ``as_record`` would corrupt the model."""

    type = 'SpyPriorityController'

    def __init__(self) -> None:
        super().__init__()
        self.calls = dict.fromkeys(PLUGIN_METHODS, 0)
        self.side_effects = 0
        #: Only the early-refusal rows switch this on: an ``as_record`` call from
        #: a hook would then corrupt the model, proving the call must not happen.
        self.corrupt_on_record = False

    def available(self) -> bool:
        self.calls['available'] += 1
        return super().available()

    def supports(self, command_id) -> bool:
        self.calls['supports'] += 1
        return super().supports(command_id)

    def prepare(self, plan) -> dict:
        self.calls['prepare'] += 1
        return super().prepare(plan)

    def expected_priority(self, plan):
        self.calls['expected_priority'] += 1
        return super().expected_priority(plan)

    def apply(self, plan) -> dict:
        self.calls['apply'] += 1
        return super().apply(plan)

    def snapshot(self):
        self.calls['snapshot'] += 1
        return super().snapshot()

    def same_state(self, before, after) -> bool:
        self.calls['same_state'] += 1
        return super().same_state(before, after)

    def restore(self, snapshot):
        self.calls['restore'] += 1
        return super().restore(snapshot)

    def record_completion(self) -> None:
        self.calls['record_completion'] += 1
        return super().record_completion()

    def as_record(self) -> dict:
        self.calls['as_record'] += 1
        self.side_effects += 1
        if self.corrupt_on_record and self.owner is not None:
            # A hook-time ``as_record`` call would visibly corrupt the model.
            self.owner.fs_user_priority = 0xFFFFFFFF
        return {'type': self.type, 'side_effect': self.side_effects}


class SpyHandler:
    """Counts ``handler_record``; a hook-time call must never happen."""

    type = 'SpyHandler'
    commands_implemented = ()
    command_labels = ()

    def __init__(self) -> None:
        self.record_calls = 0
        self.side_effects = 0

    def as_record(self) -> dict:
        self.record_calls += 1
        self.side_effects += 1
        return {'type': self.type, 'side_effect': True}


class HostileTypeHandler(SpyHandler):
    """A handler whose ``type`` attribute raises if the hook reads it."""

    def __init__(self) -> None:
        super().__init__()
        self.type_reads = 0

    @property
    def type(self):  # noqa: A003 - deliberately shadows the class attribute
        self.type_reads += 1
        raise RuntimeError('handler.type must not be read from the SVC hook')


def _bind_spies(kernel):
    served = base.backend(kernel)
    controller = SpyPriorityController()
    served.priority_controller = controller
    assert controller.bind(served)
    handler = SpyHandler()
    served.fs_user_handler = handler
    return served, controller, handler


def _model_state(kernel, served):
    # Deliberately excludes the refusal counters: a refusal legitimately charges
    # ``sync_requests_refused``/``refused_requests``.  The invariant here is that
    # no PLUGIN side effect changes the service/model state.
    return {
        'priority': served.fs_user_priority,
        'writes': served.priority_writes,
        'refs': tuple(sorted(served.handoff_refs)),
        'sessions': tuple(sorted(served.server_sessions)),
        'rpc': served.rpc_received,
        'replies': served.replies_sent,
        'sync_answered': kernel.sync_requests_answered,
        'handler_identity': id(served.fs_user_handler),
        'controller_identity': id(served.priority_controller),
    }


def _plugin_total(controller, handler=None) -> int:
    total = sum(controller.calls.values())
    if handler is not None:
        total += handler.record_calls
    return total


class HookMetadataPurityTests(unittest.TestCase):
    def test_service_endpoint_identity_calls_no_plugin(self):
        kernel = base.make_kernel()
        session = base.open_session(kernel)
        served, controller, handler = _bind_spies(kernel)
        identity = kernel.service_endpoint_identity(session)
        self.assertEqual(identity['service_name'], fs_service_3ds.SERVICE_NAME)
        self.assertEqual(_plugin_total(controller, handler), 0)

    def test_static_policy_off_refusal_calls_no_plugin_and_changes_nothing(self):
        kernel = base.make_kernel(priority='none')
        session = base.open_session(kernel)
        served, controller, handler = _bind_spies(kernel)
        controller.corrupt_on_record = True
        before = _model_state(kernel, served)
        answer = kernel.answer_fs_user_priority(
            session, base.snapshot(kernel), base.entry(kernel), served, True,
            COMMAND)
        self.assertFalse(answer.ok, answer)
        self.assertEqual(answer.reason, 'fs_user_priority_profile_disabled')
        self.assertEqual(_plugin_total(controller, handler), 0, controller.calls)
        self.assertEqual(_model_state(kernel, served), before)
        self.assertIsNone(served.fs_user_priority)
        self.assertEqual(served.priority_writes, 0)

    def test_malformed_request_refusal_calls_no_plugin_and_changes_nothing(self):
        kernel = base.make_kernel()
        session = base.open_session(kernel)
        served, controller, handler = _bind_spies(kernel)
        controller.corrupt_on_record = True
        before = _model_state(kernel, served)
        bad = base.snapshot(kernel, (0x08610042, 0))
        answer = kernel.answer_fs_user_priority(
            session, bad, base.entry(kernel), served, True, COMMAND)
        self.assertFalse(answer.ok, answer)
        self.assertEqual(answer.reason, 'fs_user_priority_header_unsupported')
        self.assertEqual(_plugin_total(controller, handler), 0, controller.calls)
        self.assertEqual(_model_state(kernel, served), before)
        self.assertIsNone(served.fs_user_priority)

    def test_hostile_handler_type_is_not_read_from_the_hook(self):
        kernel = base.make_kernel()
        session = base.open_session(kernel)
        served, controller, _handler = _bind_spies(kernel)
        controller.corrupt_on_record = True
        hostile = HostileTypeHandler()
        served.fs_user_handler = hostile
        before = _model_state(kernel, served)
        answer = kernel.answer_fs_user_priority(
            session, base.snapshot(kernel, (0x08610042, 0)),
            base.entry(kernel), served, True, COMMAND)
        self.assertFalse(answer.ok, answer)
        self.assertEqual(hostile.type_reads, 0)
        self.assertEqual(hostile.record_calls, 0)
        self.assertEqual(controller.calls['as_record'], 0)
        self.assertEqual(_model_state(kernel, served), before)

    def test_foreign_session_refusal_calls_no_plugin_and_changes_nothing(self):
        kernel = base.make_kernel()
        other = base.make_kernel()
        foreign = base.open_session(other)
        served, controller, handler = _bind_spies(kernel)
        before = _model_state(kernel, served)
        answer = kernel.answer_fs_user_priority(
            foreign, base.snapshot(kernel), base.entry(kernel), served, False,
            COMMAND)
        self.assertFalse(answer.ok, answer)
        self.assertEqual(answer.reason, 'foreign_fs_user_session')
        self.assertEqual(_plugin_total(controller, handler), 0, controller.calls)
        self.assertEqual(_model_state(kernel, served), before)

    def test_a_valid_request_returns_the_typed_plan_without_plugin_calls_until_the_stop(self):
        controller = SpyPriorityController()
        scene = Scene(controller)
        handler = SpyHandler()
        scene.backend.fs_user_handler = handler
        scene.reset()
        plan = scene.plan()
        self.assertIs(type(plan), kernel_3ds.FsUserPriorityPlan)
        self.assertEqual(_plugin_total(controller, handler), 0, controller.calls)
        answer = kernel_3ds.SyncRequestAnswer(True, session=scene.session)
        answer.fs_user_priority = plan
        record: dict = {'reply_sent': False}
        fs_priority_boot.request(scene.runner, scene.uc, TRAP,
                                 fs_priority_boot.SVC32_RAW, 'arm', 4,
                                 record, answer, scene.session)
        self.assertIsNotNone(scene.runner._pending_fs_user_priority)
        self.assertEqual(_plugin_total(controller, handler), 0, controller.calls)
        outcome = fs_priority_boot.apply_transition(scene.runner, scene.uc)
        self.assertTrue(outcome['ok'], outcome)
        self.assertGreaterEqual(controller.calls['supports'], 1)
        self.assertGreaterEqual(controller.calls['prepare'], 1)
        self.assertGreaterEqual(controller.calls['apply'], 1)
        self.assertEqual(handler.record_calls, 0)


# ---------------------------------------------------------------------------
# E. single-evaluation post-commit metadata
# ---------------------------------------------------------------------------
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


def _assert_mirrors(test, record) -> None:
    whole = _whole(record)
    test.assertEqual(record['serialized_bytes'], whole)
    test.assertEqual(record['linearization']['record_bytes'], whole)
    test.assertLess(whole + shared.OBSERVER_HEADROOM_BYTES,
                    shared.MAX_RECORD_BYTES)


def _identities(record):
    return (id(record), id(record['linearization']), id(record['observers']),
            id(record['observers'][0]),
            id(record['observers'][0]['instructions']))


class SingleEvaluationMetadataTests(unittest.TestCase):
    def test_callback_runs_exactly_once_and_a_second_call_cannot_corrupt_it(self):
        record = _fresh_record()
        calls = {'n': 0}

        def mutate(target) -> None:
            calls['n'] += 1
            target['native_execution_witness'] = 'incomplete'
            if calls['n'] > 1:
                # A stateful/iterator-consuming callback would grow (or raise) on
                # its second invocation.  The API must never invoke it twice.
                target['pad'] = 'x' * 70000
                raise RuntimeError('second callback invocation')

        recorded = shared._postcommit_mutate(record, mutate)
        self.assertTrue(recorded)
        self.assertEqual(calls['n'], 1)
        self.assertEqual(record['native_execution_witness'], 'incomplete')
        _assert_mirrors(self, record)
        self.assertLess(_whole(record), shared.MAX_RECORD_BYTES)

    def test_partial_callback_raise_leaves_the_committed_record_untouched(self):
        record = _fresh_record()
        saved = _whole(record)
        ids = _identities(record)
        calls = {'n': 0}

        def mutate(target) -> None:
            calls['n'] += 1
            target['observer_truncated'] = True
            raise RuntimeError('partial mutation then raise')

        self.assertFalse(shared._postcommit_mutate(record, mutate))
        self.assertEqual(calls['n'], 1)
        self.assertEqual(_whole(record), saved)
        self.assertEqual(_identities(record), ids)
        _assert_mirrors(self, record)

    def test_near_cap_budget_failure_keeps_bytes_mirrors_and_nested_identities(self):
        record = None
        for pad_len in range(64800, 65100):
            candidate = _fresh_record()
            candidate['pad'] = 'x' * pad_len
            if not shared._seal_record(candidate):
                continue
            probe = json.loads(json.dumps(candidate))
            probe['observer_truncated'] = True
            if (_whole(probe) + shared.OBSERVER_HEADROOM_BYTES
                    >= shared.MAX_RECORD_BYTES):
                record = candidate
                break
        self.assertIsNotNone(record, 'no near-cap legal record was found')
        assert record is not None
        saved = _whole(record)
        ids = _identities(record)
        _assert_mirrors(self, record)
        self.assertFalse(shared._postcommit_mutate(
            record, lambda target: target.update({'observer_truncated': True})))
        self.assertNotIn('observer_truncated', record)
        self.assertEqual(_whole(record), saved)
        self.assertEqual(_identities(record), ids)
        _assert_mirrors(self, record)

    def test_finalize_metadata_keeps_the_native_binding_object_identities(self):
        scene = Scene()
        outcome = scene.execute()
        self.assertTrue(outcome['ok'], outcome)
        record = scene.runner.fs_user_priority_records[0]
        before = _identities(record)
        fs_priority_boot.finalize(scene.runner)
        self.assertEqual(_identities(record), before)
        self.assertIs(record['observer_truncated'], True)
        self.assertEqual(record['observers'][0]['incomplete_reason'],
                         'run_ended_before_the_caller_follow_hook')
        _assert_mirrors(self, record)


# ---------------------------------------------------------------------------
# F. deferred reply tri-state
# ---------------------------------------------------------------------------
def _drive(scene):
    scene.reset()
    plan = scene.plan()
    answer = kernel_3ds.SyncRequestAnswer(True, session=scene.session)
    answer.fs_user_priority = plan
    record: dict = {'reply_sent': False}
    fs_priority_boot.request(scene.runner, scene.uc, TRAP,
                             fs_priority_boot.SVC32_RAW, 'arm', 4,
                             record, answer, scene.session)
    pending = scene.runner._pending_fs_user_priority
    outcome = fs_priority_boot.apply_transition(scene.runner, scene.uc)
    return record, pending, outcome


class ReplyTriStateTests(unittest.TestCase):
    def test_unconfirmed_rollback_after_a_written_reply_reports_unknown_not_false(self):
        controller = TinyController()
        controller.raise_on_restore = True

        def completion_fault(_controller) -> None:
            raise RuntimeError('completion fault after the 8B reply write')

        controller.completion_hook = completion_fault
        scene = Scene(controller)
        record, pending, outcome = _drive(scene)
        self.assertIsNotNone(pending)
        assert pending is not None
        self.assertIsNone(outcome.get('transaction_committed'), outcome)
        self.assertIsNone(outcome.get('reply_sent'), outcome)
        self.assertIsNone(record['reply_sent'])
        self.assertEqual(record.get('reply_state'),
                         'unknown_after_unconfirmed_rollback')
        self.assertIs(pending['rec'], record)

    def test_a_fully_verified_rollback_reports_the_reply_as_false(self):
        controller = TinyController()
        controller.write_value = 1
        scene = Scene(controller)
        record, pending, outcome = _drive(scene)
        self.assertIsNotNone(pending)
        assert pending is not None
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIs(outcome.get('reply_sent'), False, outcome)
        self.assertIs(record['reply_sent'], False)
        self.assertIs(pending['rec'], record)

    def test_a_confirmed_commit_after_a_native_fault_reports_reply_true_incomplete(self):
        scene = Scene()
        with mock.patch.object(shared, '_register_observer',
                               side_effect=RuntimeError('native witness start fault')):
            record, pending, outcome = _drive(scene)
        self.assertIsNotNone(pending)
        assert pending is not None
        self.assertIs(outcome.get('transaction_committed'), True, outcome)
        self.assertEqual(outcome.get('native_witness'), 'incomplete')
        self.assertIs(outcome.get('reply_sent'), True, outcome)
        self.assertIs(record['reply_sent'], True)
        self.assertIs(pending['rec'], record)


if __name__ == '__main__':
    unittest.main()
