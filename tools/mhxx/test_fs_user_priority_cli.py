"""Whole-CLI proof of the ONE narrow fs:USER ``SetPriority`` command (0x862).

The generated guest is the accepted NDM 0x14/0x6 + APT 0x101 + fs:USER
GetServiceHandle scene (optionally followed by the accepted 0x861 registration
calls) and then calls the REAL ``SetPriority`` wrapper at pc 0x12C5F0..0x12C61F
of the immutable decompressed code image: 11 words + the ``0x08620040`` literal
(48 bytes / 0x30) copied BYTE-IDENTICALLY, only the address relocated.  Two
follow modes are exercised with the SAME copy: a Thumb ``blx`` caller (the
follow hook lands in Thumb) and an ARM ``blx`` caller (the follow hook lands in
ARM), so the witness proves both modes without patching a single opcode.

Assertions are made on the REAL report and the REAL engine memory: the shared
FS-service-object priority goes ``None -> 0``, the 8-byte reply is byte-identical
to the request and is proven by mem_write + readback + the kernel-write ledger
entry + the model delta, ``--fs-user-init``/program-id are NOT required, and the
five accepted native witness roles close on the caller follow hook.
"""
from __future__ import annotations

import struct
import tempfile
import unittest
from pathlib import Path

import code_boot
import fs_priority_boot
import test_fs_user_profile_gate_cli as gate
import test_fs_user_sdk_registration_cli as cli

TEXT, RODATA, DATA = gate.TEXT, gate.RODATA, gate.DATA
STAGE, FS_OUT, FS_RESULT = gate.STAGE, gate.FS_OUT, gate.FS_RESULT
FS_NAME, FS_HELPER = gate.FS_NAME, gate.FS_HELPER
#: The byte-identical COPY of the real SetPriority wrapper (11 words + literal).
PRIO_WRAPPER = TEXT + 0xC60
PRIO_LITERAL_AT = PRIO_WRAPPER + 0x2C
PRIO_STAGE = TEXT + 0xCA0
PRIO_POOL = TEXT + 0xD00
PRIO_ARM = TEXT + 0xD40
ARM_POOL = PRIO_ARM + 0x20
#: A dedicated trampoline slot (outside every literal pool of the accepted body).
TRAMP = TEXT + 0xE00
PRIO_MARK = DATA + 0x150
REQUEST_HEX = '4000620800000000'
PRIORITY_FLAGS = ('--fs-user-priority', 'set-zero')
SDK_FLAGS = tuple(cli.INIT_FLAGS)
ROLES = ('svc_return_transport_result', 'negative_result_test',
         'result_word_load', 'result_word_readback', 'caller_follow_hook')


def _trampoline(body: bytearray, at: int, target: int) -> None:
    """Replace one Thumb ``svc #0x7F`` with ``b TRAMP`` + ``ldr r5,=target ; bx``."""
    assert struct.unpack_from('<H', body, at - TEXT)[0] == 0xDF7F, hex(at)
    branch = (TRAMP - (at + 4)) // 2
    assert -2048 <= branch <= 2047, hex(branch)
    struct.pack_into('<H', body, at - TEXT, 0xE000 | (branch & 0x7FF))
    struct.pack_into('<H', body, TRAMP - TEXT, 0x4D00)      # ldr r5,[pc,#0]
    struct.pack_into('<H', body, TRAMP - TEXT + 2, 0x4728)  # bx r5
    struct.pack_into('<I', body, TRAMP - TEXT + 4, target)


def _wrapper(body: bytearray) -> None:
    for index, word in enumerate(fs_priority_boot.SPEC.words):
        struct.pack_into('<I', body, PRIO_WRAPPER - TEXT + index * 4, word)
    struct.pack_into('<I', body, PRIO_LITERAL_AT - TEXT,
                     fs_priority_boot.SPEC.literal)


def _thumb_stage(body: bytearray) -> None:
    stage = [
        0xB5F0,                                          # push {r4,r5,r6,lr}
        gate._thumb_ldr(0, PRIO_STAGE + 0x02, PRIO_POOL + 0),    # r0 = FS_OUT
        0x2100,                                          # movs r1,#0
        gate._thumb_ldr(5, PRIO_STAGE + 0x06, PRIO_POOL + 4),    # WRAPPER
        0x47A8,                                          # blx r5
        gate._thumb_ldr(4, PRIO_STAGE + 0x0A, PRIO_POOL + 8),    # PRIO_MARK
        0x6020,                                          # str r0,[r4]
        gate._thumb_ldr(0, PRIO_STAGE + 0x0E, PRIO_POOL + 12),   # FS_RESULT
        0x6820,                                          # ldr r0,[r4]
        0x2200,                                          # movs r2,#0 (marker)
        gate._thumb_ldr(4, PRIO_STAGE + 0x14, PRIO_POOL + 16),   # FS_RESULT
        0x6020,                                          # str r0,[r4]
        0xDF7F,                                          # svc #0x7F (stop)
    ]
    for index, half in enumerate(stage):
        struct.pack_into('<H', body, PRIO_STAGE - TEXT + index * 2, half)
    for index, literal in enumerate((FS_OUT, PRIO_WRAPPER, PRIO_MARK,
                                     FS_RESULT, FS_RESULT)):
        struct.pack_into('<I', body, PRIO_POOL - TEXT + index * 4, literal)


def _arm_stage(body: bytearray) -> None:
    """The SAME wrapper called from ARM: the follow hook is an ARM address."""
    words = [
        0xE92D4010,                                       # push {r4,lr}
        gate._arm_ldr(0, PRIO_ARM + 0x04, ARM_POOL + 0),  # r0 = &handle
        gate._arm_ldr(1, PRIO_ARM + 0x08, ARM_POOL + 4),  # r1 = 0
        gate._arm_ldr(12, PRIO_ARM + 0x0C, ARM_POOL + 8),  # r12 = wrapper
        0xE12FFF3C,                                       # blx r12
        gate._arm_ldr(4, PRIO_ARM + 0x14, ARM_POOL + 12),  # r4 = marker
        0xE5840000,                                       # str r0,[r4]
        0xEF00007F,                                       # svc #0x7F
    ]
    for index, word in enumerate(words):
        struct.pack_into('<I', body, PRIO_ARM - TEXT + index * 4, word)
    for index, literal in enumerate((FS_OUT, 0, PRIO_WRAPPER, PRIO_MARK)):
        struct.pack_into('<I', body, ARM_POOL - TEXT + index * 4, literal)


def priority_body(*, with_sdk: bool, follow: str = 'thumb',
                  wrapper_word: int | None = None) -> bytes:
    """The accepted scene + the REAL 0x862 wrapper call."""
    body = bytearray(cli.registration_body() if with_sdk else gate.generated_body())
    find_from = cli.STAGE2 if with_sdk else STAGE
    stop_at = None
    for offset in range(0x00, 0x40, 2):
        if struct.unpack_from('<H', body, find_from - TEXT + offset)[0] == 0xDF7F:
            stop_at = find_from + offset
    assert stop_at is not None
    _wrapper(body)
    if wrapper_word is not None:
        struct.pack_into('<I', body, PRIO_WRAPPER - TEXT + wrapper_word * 4,
                         0xE1A00000)          # a real `nop`, wrong code bytes
    if follow == 'thumb':
        _thumb_stage(body)
        _trampoline(body, stop_at, PRIO_STAGE | 1)
    else:
        _arm_stage(body)
        _trampoline(body, stop_at, PRIO_ARM)
    return bytes(body)


def run_cli(root: Path, *, body: bytes, extra: tuple[str, ...]) -> dict:
    return cli.run_cli(root, extra=extra, body=body)


def _family(report: dict) -> dict:
    family = report.get('fs_user_priority')
    assert family is not None, 'the priority family is missing from the report'
    return family


class PriorityCliTests(unittest.TestCase):
    def test_sdk_profile_absent_still_answers_set_priority(self):
        # NO --fs-user-init and NO known program id: the pinned handler needs
        # neither, so this is a legal source-backed model case.
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=priority_body(with_sdk=False),
                             extra=PRIORITY_FLAGS)
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        self.assertIsNone(report.get('fs_user_registration'))
        family = _family(report)
        self.assertEqual(family['profile'], 'set-zero')
        self.assertEqual(family['transaction_count'], 1)
        txn = family['transactions'][0]
        self.assertEqual(txn['kind'], 'fs_user_set_priority')
        self.assertIsNone(txn['service_state']['priority_before'])
        self.assertEqual(txn['service_state']['priority_after'], 0)
        self.assertEqual(txn['command']['request_hex'], REQUEST_HEX)
        self.assertEqual(txn['reply']['payload_hex'], REQUEST_HEX)
        self.assertTrue(txn['reply']['request_equals_reply_bytes'])
        self.assertTrue(txn['reply']['written_and_readback_verified'])
        self.assertEqual(txn['reply']['kernel_write_receipt']['size'], 8)
        self.assertIn(txn['reply']['kernel_write_receipt']['newly_marked_bytes'],
                      (0, 8))
        self.assertGreaterEqual(txn['reply']['kernel_write_receipt']
                                ['newly_marked_bytes'], 0)
        self.assertTrue(txn['boundary']['post_is_expected'])
        self.assertTrue(txn['boundary']['cpu_exact'])
        self.assertEqual(txn['unchanged']['sdk_program_id'][0],
                         txn['unchanged']['sdk_program_id'][1])
        self.assertEqual(txn['unchanged']['program_id_bindings'], [0, 0])
        self.assertLess(txn['serialized_bytes'], 64 * 1024 - 512)
        # The real engine still holds the byte-identical 8 bytes and the guest
        # continued past the SVC (the marker was stored by the guest itself).
        runner = result['runner']
        assert runner is not None
        self.assertEqual(bytes(runner.uc.mem_read(
            txn['reply']['address'] and int(txn['reply']['address'], 16), 8)
        ).hex(), REQUEST_HEX)
        self.assertEqual(bytes(runner.uc.mem_read(PRIO_MARK, 4)), b'\0\0\0\0')

    def test_native_witness_closes_on_a_thumb_follow_hook(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=priority_body(with_sdk=False),
                             extra=PRIORITY_FLAGS)
        txn = _family(result['report'] if result['report'] else {})['transactions'][0]
        observer = txn['observers'][0]
        self.assertEqual([item['role'] for item in observer['instructions']],
                         list(ROLES))
        self.assertEqual(observer['native_execution_witness'],
                         'all_roles_and_next_hook_readback_confirmed')
        self.assertTrue(observer['all_code_bytes_match_pinned_wrapper'])
        self.assertTrue(observer['dataloads_are_real_mem_reads'])
        capture = observer['dataloads'][0]['captures'][0]
        # The wrapper's `ldrge r0,[r4,#4]` reads the SECOND reply word (TLS+0x84),
        # i.e. the Result/priority word, not the header at TLS+0x80.
        self.assertEqual(int(capture['address'], 16),
                         int(txn['reply']['address'], 16) + 4)
        self.assertEqual(capture['value'], 0)
        follow = observer['instructions'][-1]
        self.assertTrue(follow['pop_effect_proven_by_pc'])
        self.assertFalse(follow['pop_execution_claimed'])
        self.assertNotEqual(follow['pc'], 0)
        self.assertTrue(observer['wrapper_prologue']['matches_pinned_wrapper'])
        self.assertEqual(observer['frozen_wrapper_words'],
                         [hex(word) for word in fs_priority_boot.SPEC.words])
        self.assertEqual(observer['frozen_literal'],
                         hex(fs_priority_boot.SPEC.literal))

    def test_native_witness_closes_on_an_arm_follow_hook(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=priority_body(with_sdk=False,
                                                          follow='arm'),
                             extra=PRIORITY_FLAGS)
        txn = _family(result['report'] if result['report'] else {})['transactions'][0]
        observer = txn['observers'][0]
        self.assertEqual(observer['native_execution_witness'],
                         'all_roles_and_next_hook_readback_confirmed')
        follow = observer['instructions'][-1]
        self.assertEqual(follow['role'], 'caller_follow_hook')
        self.assertEqual(follow['mode'], 'arm')
        self.assertEqual(follow['size'], 4)
        self.assertTrue(follow['pop_effect_proven_by_pc'])

    def test_sdk_then_priority_keeps_both_witnesses_closed(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=priority_body(with_sdk=True),
                             extra=SDK_FLAGS + PRIORITY_FLAGS)
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        # The accepted 0x861 witness still closes, and the earlier accepted
        # transactions still commit.
        registration = report['fs_user_registration']['transactions'][0]
        self.assertEqual(registration['observers'][0]['native_execution_witness'],
                         'all_roles_and_next_hook_readback_confirmed')
        self.assertEqual(registration['session']['program_id_after'],
                         '0x4000000000001')
        self.assertEqual(registration['reply']['payload_hex'], '4000610800000000')
        self.assertEqual(report['ndm_daemons']['transactions'][1]['command']['id'],
                         '0x6')
        self.assertEqual(report['apt_target_platform']['provider']['queries'], 1)
        txn = _family(report)['transactions'][0]
        self.assertEqual(txn['service_state']['priority_after'], 0)
        self.assertEqual(txn['observers'][0]['native_execution_witness'],
                         'all_roles_and_next_hook_readback_confirmed')
        # The accepted body registers 0x861 TWICE, so the 0x861 binding count is
        # already 2 before this 0x862 transaction and must stay 2.
        self.assertEqual(txn['unchanged']['program_id_bindings'][1], 2)
        self.assertEqual(txn['unchanged']['program_id_bindings'][0],
                         txn['unchanged']['program_id_bindings'][1])

    def test_default_off_keeps_the_published_boundary_and_writes_nothing(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=priority_body(with_sdk=False),
                             extra=())
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        self.assertIsNone(report.get('fs_user_priority'))
        detail = report['execution']['stop_detail']
        self.assertEqual(detail.get('reason'), 'fs_user_command_unimplemented')
        self.assertIs(detail.get('reply_sent'), False)
        runner = result['runner']
        assert runner is not None
        self.assertEqual(bytes(runner.uc.mem_read(
            runner.kernel.thread_state.slot_base + 0x80, 8)).hex(), REQUEST_HEX)
        self.assertIsNone(runner.kernel.fs_user_backend.fs_user_priority)

    def test_a_wrong_wrapper_opcode_is_postcommit_incomplete_and_a_tool_error(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td),
                             body=priority_body(with_sdk=False, wrapper_word=7),
                             extra=PRIORITY_FLAGS)
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        report = result['report']
        assert report is not None
        self.assertEqual(report['execution']['stop_category'],
                         'fs_user_priority_postcommit_observation_failed')
        detail = report['execution']['stop_detail']
        self.assertIs(detail.get('transaction_committed'), True)
        txn = _family(report)['transactions'][0]
        self.assertEqual(txn['service_state']['priority_after'], 0)
        self.assertEqual(txn['native_execution_witness'], 'incomplete')
        self.assertTrue(txn.get('observer_truncated'))
        self.assertNotIn('observers', txn)

    def test_a_budget_stop_before_the_follow_hook_is_a_tool_error(self):
        with tempfile.TemporaryDirectory() as td:
            first = run_cli(Path(td), body=priority_body(with_sdk=False),
                            extra=PRIORITY_FLAGS)
        hook = _family(first['report'] if first['report'] else {})[
            'transactions'][0]['observers'][0]['instructions'][0]['hook_count']
        with tempfile.TemporaryDirectory() as td:
            budget = run_cli(Path(td), body=priority_body(with_sdk=False),
                             extra=PRIORITY_FLAGS + ('--max-instructions',
                                                     str(hook + 1)))
        self.assertEqual(budget['exit'], code_boot.EXIT_TOOL_ERROR)
        report = budget['report']
        assert report is not None
        self.assertEqual(report['execution']['stop_category'],
                         'fs_user_priority_postcommit_observation_failed')
        detail = report['execution']['stop_detail']
        self.assertIs(detail.get('transaction_committed'), True)
        txn = _family(report)['transactions'][0]
        self.assertEqual(txn['observers'][0]['native_execution_witness'], 'pending')
        self.assertTrue(txn.get('observer_truncated'))


if __name__ == '__main__':
    unittest.main()
