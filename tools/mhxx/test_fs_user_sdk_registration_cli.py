"""Whole-CLI proof of the one narrow fs:USER registration command (0x861).

The generated guest is the accepted Group scene extended with the pinned real
``ndm:u``/``APT:A``/``fs:USER`` helpers of
``test_fs_user_profile_gate_cli`` (so the real NDM 0x14/0x6, APT 0x101 and
fs:USER GetServiceHandle transactions all commit first) and then calls
``InitializeWithSdkVersion`` twice on the SAME real fs:USER session with two
different CallingPid placeholder payloads, opens a SECOND real fs:USER session
and stops.  The runner is the REAL ``code_boot.main`` / real Unicorn engine; the
only test-side bytes are the relocated guest instructions and literals, exactly
like the accepted harnesses.

Assertions are made on the REAL report and the REAL engine memory: the trusted
PID is the kernel's synthetic identity (16), the program id is the exheader u64,
the reply is the 8-byte ``[0x08610040, 0]`` written and read back, the SDK word
is NOT persisted, ``initialized``/``archives``/``romfs_mounted``/``sdk_version``
stay ``None``, the server session stays unbound 0xFFFFFFFF and the second
session's slot stays ``None``.
"""
from __future__ import annotations

import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import code_boot
import test_fs_user_profile_gate_cli as gate
import test_ndm_daemons_suspend_cli as suspend
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER

TEXT, RODATA, DATA = gate.TEXT, gate.RODATA, gate.DATA
STAGE = gate.STAGE
FS_OUT, FS_RESULT, FS_NAME, FS_HELPER = gate.FS_OUT, gate.FS_RESULT, gate.FS_NAME, gate.FS_HELPER
FS_OUT2 = DATA + 0x140
STAGE2 = TEXT + 0xA00
STAGE2_POOL = STAGE2 + 0x20
#: A byte-identical COPY of the REAL caller wrapper at pc 0x12D878..0x12D8AC of
#: the immutable decompressed code image (push {r4,lr} ... svc #0x32 ;
#: and/cmp/ldrge/pop {r4,pc}, literal 0x08610042).  Only the ADDRESS is
#: relocated; the opcodes and the pc-relative literal distance are unchanged, so
#: the native witness compares the executing words with the pinned source bytes.
WRAPPER = TEXT + 0xC00
WRAPPER_WORDS = (0xE92D4010, 0xEE1D4F70, 0xE59F2024, 0xE5A42080, 0xE5841004,
                 0xE3A01020, 0xE5841008, 0xE5900000, 0xEF000032, 0xE2001102,
                 0xE3510000, 0xA5940004, 0xE8BD8010)
WRAPPER_LITERAL_AT = WRAPPER + 0x34
PREP = TEXT + 0xC40
STAGE2_POOL = STAGE2 + 0x40
#: The SDK version word the real scene carried in r1 and the two CallingPid
#: placeholder payloads this round proves are IGNORED (same trusted PID).
SDK_VERSION = 0x0B0500C8
INIT_FLAGS = ['--fs-user-init', 'sdk-version-current-caller']
#: The kernel's synthetic identity PID for the single guest process (0x10 = 16)
#: and the harness exheader's u64 program id; both asserted from the real report.
TRUSTED_PID = 0x10
PROGRAM_ID = 0x0004000000000001
REPLY_HEX = '4000610800000000'


def registration_body(sdk_version: int = SDK_VERSION) -> bytes:
    """The accepted gate body + two real-wrapper 0x861 calls + a second session."""
    body = bytearray(gate.generated_body())
    # 1) the accepted final `svc #0x7F` branches over the (still needed) stage
    #    literal pool to a small trampoline in the free 0x840 region.
    assert struct.unpack_from('<H', body, STAGE + 0x1E - TEXT)[0] == 0xDF7F
    pending = STAGE + 0x50
    struct.pack_into('<H', body, STAGE + 0x1E - TEXT,
                     0xE000 | ((pending - (STAGE + 0x22)) // 2))
    struct.pack_into('<H', body, pending - TEXT, 0x4D00)        # ldr r5,[pc,#0]
    struct.pack_into('<H', body, pending - TEXT + 2, 0x4728)    # bx r5
    struct.pack_into('<I', body, pending - TEXT + 4, STAGE2 | 1)
    # 2) the pinned real wrapper (unchanged words) + its literal + the tiny
    #    payload writer that fills TLS+0x8C with a guest-written placeholder.
    for index, word in enumerate(WRAPPER_WORDS):
        struct.pack_into('<I', body, WRAPPER - TEXT + index * 4, word)
    struct.pack_into('<I', body, WRAPPER_LITERAL_AT - TEXT, 0x08610042)
    for index, word in enumerate((0xEE1D6F70, 0xE286608C, 0xE5860000, 0xE12FFF1E)):
        struct.pack_into('<I', body, PREP - TEXT + index * 4, word)
    # 3) Thumb stage2: 0x861 via the REAL wrapper (payload 0x15), rewrite the
    #    placeholder to 0xDEADBEEF, 0x861 again on the SAME handle, then open a
    #    real SECOND fs:USER session.
    stage2 = [
        0xB530,                                          # push {r4,r5,lr}
        0x2015,                                          # movs r0,#0x15
        gate._thumb_ldr(5, STAGE2 + 0x04, STAGE2_POOL + 0),
        0x47A8,                                          # blx PREP
        gate._thumb_ldr(0, STAGE2 + 0x08, STAGE2_POOL + 4),   # r0 = &handle word
        gate._thumb_ldr(1, STAGE2 + 0x0A, STAGE2_POOL + 8),   # r1 = SDK version
        gate._thumb_ldr(5, STAGE2 + 0x0C, STAGE2_POOL + 12),  # WRAPPER
        0x47A8,                                          # blx WRAPPER
        gate._thumb_ldr(4, STAGE2 + 0x10, STAGE2_POOL + 16),  # FS_RESULT
        0x6020,                                          # str r0,[r4] marker
        gate._thumb_ldr(0, STAGE2 + 0x14, STAGE2_POOL + 20),  # 0xDEADBEEF
        gate._thumb_ldr(5, STAGE2 + 0x16, STAGE2_POOL + 24),  # PREP
        0x47A8,                                          # blx PREP
        gate._thumb_ldr(0, STAGE2 + 0x1A, STAGE2_POOL + 28),  # FS_OUT
        gate._thumb_ldr(1, STAGE2 + 0x1C, STAGE2_POOL + 32),  # SDK
        gate._thumb_ldr(5, STAGE2 + 0x1E, STAGE2_POOL + 36),  # WRAPPER
        0x47A8,                                          # blx WRAPPER
        gate._thumb_ldr(4, STAGE2 + 0x22, STAGE2_POOL + 40),  # FS_RESULT
        0x6020,                                          # str r0,[r4] marker
        gate._thumb_ldr(0, STAGE2 + 0x26, STAGE2_POOL + 44),  # FS_OUT2
        gate._thumb_ldr(1, STAGE2 + 0x28, STAGE2_POOL + 48),  # FS_NAME
        0x2207,                                          # movs r2,#7
        0x2300,                                          # movs r3,#0
        gate._thumb_ldr(5, STAGE2 + 0x2E, STAGE2_POOL + 52),  # FS_HELPER
        0x47A8,                                          # blx r5
        0xDF7F,                                          # svc #0x7F stop
    ]
    for index, half in enumerate(stage2):
        struct.pack_into('<H', body, STAGE2 - TEXT + index * 2, half)
    for index, literal in enumerate((PREP, FS_OUT, sdk_version, WRAPPER,
                                     FS_RESULT, 0xDEADBEEF, PREP, FS_OUT,
                                     sdk_version, WRAPPER, FS_RESULT, FS_OUT2,
                                     FS_NAME, FS_HELPER)):
        struct.pack_into('<I', body, STAGE2_POOL - TEXT + index * 4, literal)
    return bytes(body)


def run_cli(root: Path, *, service_handles: str = 'apt-a-and-ndm-u-and-fs-user',
            extra: tuple[str, ...] = tuple(INIT_FLAGS), body: bytes | None = None,
            sdk_version: int = 0x0B0500C8) -> dict:
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                  data=(DATA, 1, 0x1000), bss=0x60,
                                  kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    (root / 'code').write_bytes(registration_body(sdk_version) if body is None else body)
    (root / 'exheader').write_bytes(bytes(exh))
    (root / 'crs').write_bytes(make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1),
                                        (DATA, 0x1060, 2)], bss_size=0x60))
    flags = gate._capture_flags(service_handles)
    flags.extend(extra)
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
    out, err = io.StringIO(), io.StringIO()
    captured: dict = {}

    class Capturing(suspend.Caller):
        def setup(self):
            super().setup()
            captured['runner'] = self

    with (mock.patch.object(code_boot, 'Runner', Capturing),
          contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
        code = code_boot.main(args)
    report_path = root / 'out/report.json'
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': (json.loads(report_path.read_text())
                       if report_path.is_file() else None),
            'runner': captured.get('runner')}


class FsUserSdkRegistrationCliTests(unittest.TestCase):
    def test_two_registrations_persist_only_the_per_session_program_id(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td))
            runner = result['runner']
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        self.assertEqual(report['execution']['stop_category'], 'svc_unhandled')
        self.assertEqual(report['execution']['stop_detail']['svc_immediate'], 0x7F)
        # The earlier accepted transactions of the same run still committed.
        self.assertEqual([(txn['command']['id'], txn['command']['param'])
                          for txn in report['ndm_daemons']['transactions']],
                         [('0x14', '0xf'), ('0x6', '0x6')])
        self.assertEqual(report['apt_target_platform']['provider']['queries'], 1)
        self.assertEqual(len(report['fs_user_service']['transactions']), 2)
        # 1) the two 0x861 registrations: same session, same trusted PID, same
        #    exheader program id, two DIFFERENT ignored placeholder payloads.
        family = report['fs_user_registration']
        self.assertEqual(family['profile'], 'sdk-version-current-caller')
        self.assertEqual(family['registration_backend']['type'],
                         'CurrentCallerProgramRegistration')
        txns = family['transactions']
        self.assertEqual(len(txns), 2)
        self.assertEqual([txn['command']['raw_payload'] for txn in txns],
                         ['0x15', '0xdeadbeef'])
        self.assertEqual([txn['trust']['pid'] for txn in txns],
                         [TRUSTED_PID, TRUSTED_PID])
        self.assertEqual([txn['session']['program_id_after'] for txn in txns],
                         [hex(PROGRAM_ID), hex(PROGRAM_ID)])
        self.assertTrue(all(txn['session']['program_id_u64_absolute_assignment']
                            for txn in txns))
        self.assertEqual([txn['reply']['payload_hex'] for txn in txns],
                         [REPLY_HEX, REPLY_HEX])
        self.assertTrue(all(txn['reply']['written_and_readback_verified'] for txn in txns))
        # 1b) the NATIVE witness of the pinned 0x12D878 caller wrapper: and/cmp/
        #     ldrge/pop decoded from the real bytes, the engine's own MEM_READ of
        #     TLS+0x84, its destination readback at the next hook, and the caller
        #     follow hook loaded by the closing POP.
        for txn in txns:
            observer = txn['observers'][0]
            self.assertEqual(observer['native_execution_witness'],
                             'all_roles_and_next_hook_readback_confirmed')
            self.assertEqual([item['role'] for item in observer['instructions']],
                             ['svc_return_transport_result', 'negative_result_test',
                              'result_word_load', 'result_word_readback',
                              'caller_follow_hook'])
            self.assertTrue(observer['dataloads_are_real_mem_reads'])
            self.assertEqual(observer['dataloads'][0]['captures'][0]['address'],
                             hex(runner.kernel.thread_state.slot_base + 0x84))
            self.assertTrue(observer['wrapper_prologue']['matches_pinned_wrapper'])
            self.assertFalse(observer['instructions'][3]['pop_execution_claimed'])
            self.assertTrue(observer['instructions'][4]['r4_restored'])
        self.assertTrue(all(txn['boundary']['post_is_expected'] for txn in txns))
        self.assertTrue(all(txn['boundary']['cpu_exact'] for txn in txns))
        self.assertEqual([txn['counters']['backend']['program_id_bindings'][1]
                          for txn in txns], [1, 2])
        self.assertEqual([txn['counters']['backend']['rpc_received'][1]
                          for txn in txns], [1, 2])
        # 2) the SDK word is NOT persisted anywhere, and no FS state is invented.
        self.assertTrue(all(txn['command']['sdk_version_observed'] == '0xb0500c8'
                            for txn in txns))
        self.assertTrue(all(txn['command']['descriptor'] == '0x20' for txn in txns))
        self.assertTrue(all(txn['reply']['request_tail_unchanged'] is True
                            for txn in txns))
        self.assertTrue(all(txn['sdk_version_persisted'] is False for txn in txns))
        self.assertTrue(all(txn['fs_state']['initialized'] is None for txn in txns))
        self.assertTrue(all(txn['fs_state']['archives'] is None for txn in txns))
        self.assertTrue(all(txn['fs_state']['sdk_version'] is None for txn in txns))
        self.assertTrue(all(txn['fs_state']['filesystem_ready'] is False
                            for txn in txns))
        self.assertTrue(all(txn['server_session']['bound_pid'] == '0xffffffff'
                            for txn in txns))
        self.assertTrue(all(txn['server_session']['pid_bindings'] == 0 for txn in txns))
        # 3) exactly ONE session slot carries the program id; the SECOND real
        #    session opened afterwards is untouched.
        fs = report['service_handles']['registered_services']
        backend = next(service for service in fs
                       if service['service_name'] == 'fs:USER')['transport']['server_backend']
        refs = backend['typed_session_refs']
        self.assertEqual(len(refs), 2)
        registered = [ref for ref in refs if ref['program_id'] == PROGRAM_ID]
        untouched = [ref for ref in refs if ref['program_id'] is None]
        self.assertEqual(len(registered), 1, refs)
        self.assertEqual(len(untouched), 1, refs)
        self.assertNotEqual(registered[0]['server_session_id'],
                            untouched[0]['server_session_id'])
        self.assertIsNone(backend['program_id'])
        self.assertIsNone(backend['session_state']['sdk_version'])
        self.assertIsNone(backend['session_state']['initialized'])
        self.assertIsNone(backend['session_state']['archives'])
        self.assertIsNone(backend['session_state']['romfs_mounted'])
        self.assertEqual(backend['registration_backend']['registrations'], 2)
        # 4) the guest read each kernel-written Result word back (guest-derived
        #    marker 0) and the shared TLS command buffer really moved on to the
        #    LATER fs:USER GetServiceHandle MOVE reply of the second session.
        assert runner is not None
        slot = runner.kernel.thread_state.slot_base + kernel_offset()
        final = bytes(runner.uc.mem_read(slot, 16)).hex()
        self.assertEqual(final[:16], '4200050000000000')
        self.assertEqual(final[16:24], '10000000')
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(FS_RESULT, 4)))[0], 0)
        self.assertEqual([txn['reply']['address'] for txn in txns],
                         [hex(slot), hex(slot)])
        self.assertIn('fs:USER 0x861 registration', result['stdout'])
        self.assertNotIn('tool error', result['stderr'])

    def test_wrong_sdk_version_is_a_platform_refusal_with_no_write(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), sdk_version=0x0B0500C9)
            runner = result['runner']
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        self.assertEqual(report['execution']['stop_category'], 'srv_ipc_failclosed')
        detail = report['execution']['stop_detail']
        self.assertEqual(detail['reason'], 'fs_user_registration_sdk_version_unsupported')
        self.assertFalse(detail['reply_sent'])
        self.assertIsNone(report['fs_user_registration'])
        fs = report['service_handles']['registered_services']
        backend = next(service for service in fs
                       if service['service_name'] == 'fs:USER')['transport']['server_backend']
        self.assertTrue(all(ref['program_id'] is None
                            for ref in backend['typed_session_refs']))
        assert runner is not None
        slot = runner.kernel.thread_state.slot_base + kernel_offset()
        self.assertEqual(bytes(runner.uc.mem_read(slot, 4)),
                         (0x08610042).to_bytes(4, 'little'))

    def test_flag_without_the_fs_user_superset_profile_exits_2(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), service_handles='apt-a-and-ndm-u')
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertIn('--fs-user-init', result['stderr'])
        self.assertIn('apt-a-and-ndm-u-and-fs-user', result['stderr'])
        self.assertIsNone(result['report'])

    def test_default_off_keeps_the_published_boundary(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), extra=())
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        self.assertIsNone(report['fs_user_registration'])
        self.assertEqual(report['execution']['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(report['execution']['stop_detail']['reason'],
                         'fs_user_command_unimplemented')
        backend = next(service for service in
                       report['service_handles']['registered_services']
                       if service['service_name'] == 'fs:USER')['transport']['server_backend']
        self.assertTrue(all(ref['program_id'] is None
                            for ref in backend['typed_session_refs']))


def kernel_offset() -> int:
    return 0x80


if __name__ == '__main__':
    unittest.main()
