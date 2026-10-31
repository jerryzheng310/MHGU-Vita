"""Parent hardening v1: targeted regressions for the 0x862 SetPriority layer.

Each test here pins ONE of the three blockers the parent review found in the
uncommitted ``fs:USER`` SetPriority change set:

  A. ``Kernel3DS.prepare_fs_user_priority`` must be PURE (static policy + live
     owned-endpoint proof + a typed sealed plan).  It must call ZERO replaceable
     controller methods; ``available``/``supports``/``prepare``/``snapshot``/
     ``same_state``/``restore``/``record_completion``/``as_record`` may only run
     in the deferred ``apply_transition`` protected region (after the engine
     stopped and after the full CPU/graph/TLS recovery baseline exists).
  B. Every POST-COMMIT metadata/error/truncation append (observer registration
     failure, observer truncation at finalize) must re-seal BOTH size mirrors
     (``serialized_bytes`` + ``linearization.record_bytes``) at a fixed point, so
     a committed record can never carry the byte count of the record from before
     its own metadata.
  C. The shared service state and the controller receipts are typed strictly: a
     ``bool`` is never the legal u32 zero, a bool host counter is not a counter,
     and ``written``/``readback`` receipts must be real ``int`` equal to the
     sealed expectation.  Malformed decisions / hostile detail text are internal
     tool errors, never a constructed business refusal.

The rows drive the REAL kernel object graph and the REAL Unicorn engine (the
same ``Scene`` as the accepted 0x862 matrix); nothing here mocks
``Runner.run`` and no guest instruction is skipped for the deferred transactions.
"""
from __future__ import annotations

import json
import unittest
from unittest import mock

import code_boot
import fs_priority_boot
import fs_registration_boot as shared
import kernel_3ds
import test_fs_user_priority as base
from unicorn import arm_const as arm

REQUEST = base.REQUEST
REQUEST_HEX = base.REQUEST_HEX
ZERO = 0
TRAP = base.TRAP
Scene = base.Scene
TinyController = base.TinyController
MutableRegistration = base.MutableRegistration
RecordingResolver = base.RecordingResolver


COUNTED_METHODS = ('available', 'supports', 'prepare', 'expected_priority',
                   'apply', 'snapshot', 'same_state', 'restore',
                   'record_completion', 'as_record')


class CountingController(TinyController):
    """``TinyController`` with a counter on EVERY public protocol method."""

    def __init__(self) -> None:
        super().__init__()
        self.counts = dict.fromkeys(COUNTED_METHODS, 0)

    def available(self) -> bool:
        self.counts['available'] += 1
        return super().available()

    def supports(self, command_id) -> bool:
        self.counts['supports'] += 1
        return super().supports(command_id)

    def prepare(self, plan) -> dict:
        self.counts['prepare'] += 1
        return super().prepare(plan)

    def expected_priority(self, plan):
        self.counts['expected_priority'] += 1
        return super().expected_priority(plan)

    def apply(self, plan) -> dict:
        self.counts['apply'] += 1
        return super().apply(plan)

    def snapshot(self):
        self.counts['snapshot'] += 1
        return super().snapshot()

    def same_state(self, before, after) -> bool:
        self.counts['same_state'] += 1
        return super().same_state(before, after)

    def restore(self, snapshot):
        self.counts['restore'] += 1
        return super().restore(snapshot)

    def record_completion(self) -> None:
        self.counts['record_completion'] += 1
        return super().record_completion()

    def as_record(self) -> dict:
        self.counts['as_record'] += 1
        return super().as_record()


class SequenceController(CountingController):
    """Records WHAT was seen when ``supports``/``prepare`` actually ran."""

    def __init__(self) -> None:
        super().__init__()
        self.seen: list = []

    def supports(self, command_id) -> bool:
        self.seen.append(('supports', self.counts['snapshot'],
                          self.counts['prepare']))
        return super().supports(command_id)

    def prepare(self, plan) -> dict:
        self.seen.append(('prepare', self.counts['snapshot'],
                          self.counts['supports']))
        return super().prepare(plan)


class SupportsPollutionController(CountingController):
    """A controller that pollutes hidden CPU state INSIDE ``supports``."""

    def __init__(self) -> None:
        super().__init__()
        self.holder: dict = {}

    def supports(self, command_id) -> bool:
        uc = self.holder.get('uc')
        if uc is not None:
            uc.reg_write(arm.UC_ARM_REG_R7, 0xDEADBEEF)
            uc.cpr_write(15, 0, 13, 0, 3, 0, True, 0x12345678)
        return super().supports(command_id)


class PreparePollutionController(CountingController):
    """A controller that runs an injected side effect INSIDE ``prepare``."""

    def __init__(self, pollute=None, decision=None) -> None:
        super().__init__()
        self.pollute = pollute
        self.decision = decision

    def prepare(self, plan) -> dict:
        self.counts['prepare'] += 1
        if self.pollute is not None:
            self.pollute(plan)
        if self.decision is not None:
            return self.decision
        return TinyController.prepare(self, plan)


class FalseReceiptController(TinyController):
    """Writes the real zero but LIES about the receipt with ``False`` values."""

    def apply(self, plan) -> dict:
        self.applies += 1
        previous = self.owner.fs_user_priority
        self.owner.fs_user_priority = ZERO
        self.owner.priority_writes += 1
        return {'ok': True, 'previous': previous, 'written': False,
                'readback': False, 'host_writes': 1}


class HostileDetail:
    """A detail object whose ``__str__`` raises (must never escape bounded)."""

    def __str__(self) -> str:  # noqa: D401 - deliberate hostile override
        raise RuntimeError('hostile detail __str__')


def _record_whole(record) -> int:
    return len(json.dumps(record).encode())


def _assert_resealed(test: unittest.TestCase, record) -> int:
    whole = _record_whole(record)
    test.assertEqual(record['serialized_bytes'], whole,
                     'serialized_bytes is not the final JSON byte count')
    test.assertEqual(record['linearization']['record_bytes'], whole,
                     'linearization.record_bytes is not the final JSON byte count')
    test.assertLess(record_bytes_with_reserve(record), 64 * 1024)
    return whole


def record_bytes_with_reserve(record) -> int:
    return _record_whole(record) + fs_priority_boot.OBSERVER_HEADROOM_BYTES


# ---------------------------------------------------------------------------
# A. Kernel.prepare is pure; replaceable methods only run in the deferred region
# ---------------------------------------------------------------------------
class KernelPreparePurityTests(unittest.TestCase):
    def test_kernel_prepare_calls_zero_controller_methods_and_returns_a_typed_plan(self):
        controller = CountingController()
        scene = Scene(controller)
        plan = scene.plan()
        self.assertEqual(sum(controller.counts.values()), 0, controller.counts)
        self.assertIs(type(plan), kernel_3ds.FsUserPriorityPlan)
        self.assertIs(plan.controller, controller)
        self.assertEqual(plan.expected_priority, ZERO)

    def test_deferred_protocol_calls_run_after_the_stop_with_a_snapshot_baseline(self):
        controller = SequenceController()
        scene = Scene(controller)
        scene.reset()
        plan = scene.plan()
        self.assertEqual(controller.seen, [],
                         'the pure Kernel plan must not call controller methods')
        answer = kernel_3ds.SyncRequestAnswer(True, session=scene.session)
        answer.fs_user_priority = plan
        record: dict = {}
        fs_priority_boot.request(scene.runner, scene.uc, TRAP,
                                 fs_priority_boot.SVC32_RAW, 'arm', 4,
                                 record, answer, scene.session)
        self.assertIsNotNone(scene.runner._pending_fs_user_priority)
        self.assertEqual(controller.seen, [],
                         'the SVC hook must not call controller methods')
        outcome = fs_priority_boot.apply_transition(scene.runner, scene.uc)
        self.assertTrue(outcome['ok'], outcome)
        self.assertEqual([item[0] for item in controller.seen],
                         ['supports', 'prepare'], controller.seen)
        # The active provider's opaque snapshot was ALREADY captured (the undo
        # baseline) before the replaceable methods were allowed to run.
        self.assertGreaterEqual(controller.seen[0][1], 1, controller.seen)

    def test_supports_false_is_a_pure_verified_refusal_without_restore(self):
        class Unsupported(CountingController):
            supported_commands = ()

        controller = Unsupported()
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertEqual(outcome['reason'],
                         'fs_user_priority_backend_unimplemented')
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(outcome.get('provider_restore_calls'), 0)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.runner.fs_user_priority_records, [])

    def test_a_controller_mutating_hidden_cpu_state_in_supports_is_fully_restored(self):
        controller = SupportsPollutionController()
        scene = Scene(controller)
        engine = scene.uc
        controller.holder['uc'] = engine
        pre_r7 = scene.cpu['gpr']['r7']
        pre_tpidruro = scene.cpu['tpidruro']
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(engine.reg_read(arm.UC_ARM_REG_R7), pre_r7)
        self.assertEqual(engine.cpr_read(15, 0, 13, 0, 3, 0, False),
                         pre_tpidruro)
        self.assertIsNone(scene.backend.fs_user_priority)

    def test_a_controller_mutating_a_neighbour_tls_region_in_prepare_is_rolled_back(self):
        controller = PreparePollutionController()
        scene = Scene(controller)
        engine = scene.uc
        address = scene.primary.slot_base + 0x100
        before = bytes(engine.mem_read(address, 4))

        def pollute(_plan) -> None:
            engine.mem_write(address, b'\xaa' * 4)

        controller.pollute = pollute
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(bytes(engine.mem_read(address, 4)), before)
        self.assertIsNone(scene.backend.fs_user_priority)

    def test_a_controller_mutating_an_unselected_typed_ref_is_rolled_back(self):
        controller = PreparePollutionController()
        scene = Scene(controller)
        second = scene._open_session()
        other = scene.backend.handoff_refs[second.server_session.session_id]
        self.assertIsNone(other.sdk_version)

        def pollute(_plan) -> None:
            other.sdk_version = 'injected-by-a-controller'

        controller.pollute = pollute
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIsNone(other.sdk_version)

    def test_an_inactive_sdk_public_state_change_then_refusal_is_restored_once(self):
        registration = MutableRegistration(RecordingResolver())
        controller = PreparePollutionController(
            pollute=lambda _plan: setattr(registration, 'registrations',
                                          registration.registrations + 1),
            decision={'ok': False,
                      'reason': 'fs_user_priority_controller_refused',
                      'detail': 'the scene refuses after touching the inactive provider'})
        scene = Scene(controller, fs_user_init='sdk-version-current-caller',
                      registration=registration)
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(registration.registrations, 0)
        self.assertEqual(registration.restores, 1,
                         'the inactive provider must be restored exactly once')
        self.assertEqual(outcome.get('inactive_restore_calls'), 1)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.runner.fs_user_priority_records, [])


# ---------------------------------------------------------------------------
# B. post-commit metadata is re-sealed; a hostile near-cap record is not grown
# ---------------------------------------------------------------------------
class PostCommitSealTests(unittest.TestCase):
    def test_observer_registration_failure_reseals_both_mirrors_and_stays_bounded(self):
        scene = Scene()
        with mock.patch.object(
                shared, '_register_observer',
                side_effect=RuntimeError('injected pre-binding observer failure')):
            outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), True, outcome)
        self.assertEqual(outcome.get('stage'), 'post_commit_observer')
        self.assertEqual(outcome.get('native_witness'), 'incomplete')
        self.assertIs(outcome.get('metadata_recorded'), True, outcome)
        records = scene.runner.fs_user_priority_records
        self.assertEqual(len(records), 1)
        record = records[0]
        self.assertIs(record['observer_truncated'], True)
        self.assertEqual(record['native_execution_witness'], 'incomplete')
        self.assertNotIn('observers', record)
        self.assertFalse(shared._OBSERVERS.get(scene.runner))
        _assert_resealed(self, record)
        # The final standard JSON of the committed record is exactly the two
        # mirrors - never a byte count from before the metadata.
        family = fs_priority_boot.record(scene.runner)
        assert family is not None
        transaction = family['transactions'][0]
        self.assertEqual(_record_whole(transaction), transaction['serialized_bytes'])
        self.assertEqual(transaction['linearization']['record_bytes'],
                         transaction['serialized_bytes'])
        # The bounded error text is JSON-escaped to <= 400 bytes.
        error = outcome.get('error')
        self.assertIsInstance(error, str)
        self.assertLessEqual(len(json.dumps(error).encode()), 400)

    def test_finalize_truncation_metadata_is_resealed_at_the_fixed_point(self):
        scene = Scene()
        outcome = scene.execute()
        self.assertTrue(outcome['ok'], outcome)
        record = scene.runner.fs_user_priority_records[0]
        self.assertEqual(record['observers'][0]['native_execution_witness'],
                         'pending')
        fs_priority_boot.finalize(scene.runner)
        self.assertIs(record['observer_truncated'], True)
        self.assertEqual(record['observers'][0]['incomplete_reason'],
                         'run_ended_before_the_caller_follow_hook')
        _assert_resealed(self, record)

    def test_a_near_cap_record_refuses_the_metadata_instead_of_overgrowing(self):
        record = None
        for pad_len in range(64800, 65100):
            candidate = {'kind': 'synthetic',
                         'linearization': {'record_bytes': None},
                         'pad': 'x' * pad_len}
            if not shared._seal_record(candidate):
                continue
            probe = json.loads(json.dumps(candidate))
            probe['observer_truncated'] = True
            if (_record_whole(probe)
                    + shared.OBSERVER_HEADROOM_BYTES) >= shared.MAX_RECORD_BYTES:
                record = candidate
                break
        self.assertIsNotNone(record, 'no near-cap legal record was found')
        assert record is not None
        legal = _record_whole(record)
        self.assertLess(legal + shared.OBSERVER_HEADROOM_BYTES,
                        shared.MAX_RECORD_BYTES)
        self.assertEqual(record['serialized_bytes'], legal)
        self.assertEqual(record['linearization']['record_bytes'], legal)
        mutate = shared.__dict__['_postcommit_mutate']
        recorded = mutate(
            record, lambda target: target.update({'observer_truncated': True}))
        self.assertFalse(recorded)
        self.assertNotIn('observer_truncated', record)
        # The retained record is still the legal, sealed record it was before.
        self.assertEqual(_record_whole(record), legal)
        self.assertEqual(record['serialized_bytes'], legal)
        self.assertEqual(record['linearization']['record_bytes'], legal)
        self.assertLess(record_bytes_with_reserve(record), 64 * 1024)


# ---------------------------------------------------------------------------
# C. strict u32 / receipt typing; malformed plugin answers are tool errors
# ---------------------------------------------------------------------------
class StrictStateTypingTests(unittest.TestCase):
    def test_a_false_owner_priority_is_not_accepted_as_the_legal_zero(self):
        scene = Scene()
        scene.backend.fs_user_priority = False
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertEqual(outcome['reason'], 'fs_user_priority_state_invalid')
        self.assertIs(scene.backend.fs_user_priority, False,
                      'the invalid initial value is not silently rewritten')
        self.assertEqual(scene.backend.priority_writes, 0)
        self.assertEqual(scene.runner.fs_user_priority_records, [])

    def test_a_bool_host_write_counter_is_refused_not_coerced(self):
        scene = Scene()
        scene.backend.priority_writes = True
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertEqual(outcome['reason'], 'fs_user_priority_state_invalid')
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.backend.priority_writes, True)
        self.assertEqual(scene.runner.fs_user_priority_records, [])

    def test_false_written_and_readback_receipts_cannot_commit(self):
        controller = FalseReceiptController()
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('restoration_confirmed'), True, outcome)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.backend.priority_writes, 0)
        self.assertEqual(scene.runner.fs_user_priority_records, [])

    def test_a_tampered_false_expected_priority_is_refused_before_any_write(self):
        scene = Scene()
        plan = scene.plan()
        plan.expected_priority = False
        outcome = scene.execute(plan=plan)
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.backend.priority_writes, 0)
        self.assertEqual(scene.runner.fs_user_priority_records, [])

    def test_a_malformed_decision_is_an_internal_tool_error_with_bounded_text(self):
        controller = PreparePollutionController(decision={'ok': 'yes'})
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('internal_error'), True, outcome)
        self.assertEqual(outcome['reason'],
                         'fs_user_priority_transaction_rolled_back')
        self.assertEqual(outcome.get('original_error'),
                         'fs_user_priority_backend_invalid_decision')
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.runner.fs_user_priority_records, [])
        error = outcome.get('error')
        self.assertIsInstance(error, str)
        self.assertLessEqual(len(json.dumps(error).encode()), 400)
        self.assertFalse(code_boot.stop_is_expected_platform_stop(outcome['reason']))
        self.assertEqual(code_boot.EXIT_TOOL_ERROR, 2)

    def test_a_refusal_with_a_hostile_detail_is_internal_not_a_business_refusal(self):
        controller = PreparePollutionController(
            decision={'ok': False, 'reason': 'fs_user_priority_controller_refused',
                      'detail': HostileDetail()})
        scene = Scene(controller)
        outcome = scene.execute()
        self.assertFalse(outcome['ok'], outcome)
        self.assertIs(outcome.get('transaction_committed'), False, outcome)
        self.assertIs(outcome.get('internal_error'), True, outcome)
        self.assertIsNone(scene.backend.fs_user_priority)
        self.assertEqual(scene.runner.fs_user_priority_records, [])
        error = outcome.get('error')
        self.assertIsInstance(error, str)
        self.assertLessEqual(len(json.dumps(error).encode()), 400)

    def test_priority_failures_are_not_new_platform_stops(self):
        self.assertEqual(len(code_boot.PLATFORM_STOPS), 34)
        for reason in ('fs_user_priority_backend_invalid_decision',
                       'fs_user_priority_state_invalid',
                       'fs_user_priority_backend_unimplemented',
                       'fs_user_priority_transaction_rolled_back',
                       'fs_user_priority_postcommit_observation_failed'):
            self.assertNotIn(reason, code_boot.PLATFORM_STOPS)
            self.assertFalse(code_boot.stop_is_expected_platform_stop(reason))
        self.assertEqual(code_boot.EXIT_TOOL_ERROR, 2)


if __name__ == '__main__':
    unittest.main()
