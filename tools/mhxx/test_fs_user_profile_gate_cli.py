"""Whole-CLI proof of the MISSING fs:USER superset prerequisite combination.

Round context: the authorized original capture command uses *every* prerequisite
flag at once -- ``--service-handles apt-a-and-ndm-u-and-fs-user`` together with
``--apt-parameters glance-wakeup``, ``--ndm-daemons azahar-counter-zero-state``
and ``--apt-target-platform old3ds-effective-target``.  The committed tree
rejected that combination at CLI validation because two old guards still
enumerated the two old profiles literally (``code_boot.py`` target-platform
prerequisite and ``apt_glance_runner.check_cli``), and the two NDM daemon
runtime guards still compared ``service_handles == NDM_PROFILE``.

This module does not re-run the original capture and does not execute the
original ``.code``.  It is a generated-guest unit/CLI proof over the REAL
``code_boot.main`` / real ``Kernel3DS`` / real ``ThreadManager`` / real Unicorn
runner: the accepted Group guest (primary cycle + real ``srv:`` connect) is
extended with the pinned real ``ndm:u`` GetServiceHandle helper, the two
counter-zero NDM wrappers, the pinned APT:A 0x101 caller (two real reply reads +
the guest's own STRB), and the pinned real ``fs:USER`` GetServiceHandle helper.
Only relocated literals / ``bl`` displacements are test-side, exactly like the
accepted harnesses.

Assertions are made on the REAL report: the APT provider really answered with
declared target 0, the NDM controller committed 0x14/0xF then 0x6/0x6, and the
FS Get produced a real MOVE handle whose guest store is read back; the FS
``program_id``/``initialized`` stay ``None`` (no FSInitialize is invented).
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
import ndm_service_boot
import test_apt_target_platform_runner as apt_runner
import test_ndm_daemons_suspend_cli as suspend
import test_ndm_service_cli_positive as ndm_cli
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER

TEXT, RODATA, DATA = ndm_cli.TEXT, ndm_cli.RODATA, ndm_cli.DATA
#: The accepted guest's final independent marker (``svc #0x7F``): replaced by a
#: trampoline to this module's APT 0x101 + fs:USER stages.
OLD_MARKER = suspend.THUMB + 32
STAGE = TEXT + 0x800
APT_HELPER = TEXT + 0x880
APT_CALLER = TEXT + 0x8C0
APT_POOL = TEXT + 0x900
FS_HELPER = TEXT + 0x940
FS_NAME_WRITER = TEXT + 0x9B0
FS_NAME = TEXT + 0x9D0
APT_OUT = DATA + 0x130
FS_OUT = DATA + 0x134
FS_RESULT = DATA + 0x138
FS_RAW = b'fs:USER\0'
_SESSION_SLOT = 0x102104

#: The exact prerequisite option/value set of the authorized original capture,
#: minus the four input/output paths and ``--expect-code-hash`` (the fixture has
#: its own bytes).  Keeping the same values here is the point of the test.
CAPTURE_FLAGS = [
    '--tls-init', 'azahar-zero-slot',
    '--event-ops', 'clear-owned-oneshot', '--diagnose-wait-n',
    '--wait-n', 'event-any-signaled-or-block',
    '--kernel', 'minimal-srv-connect', '--srv-protocol', 'app-notifications',
    '--process-context', 'ctr-exheader', '--thread-context', 'kernel-tls',
    '--thread-queries', 'current-id', '--cpu', 'arm11mpcore',
    '--fp-context', 'kernel-enabled-vfp', '--system-profile', 'old3ds-exheader',
    '--resource-limits', 'application-commit', '--memory-control', 'application-linear',
    '--system-clock', 'host-monotonic', '--handle-ops', 'current-thread-duplicate',
    '--sync-objects', 'mutex-create-unlocked',
    '--threading', 'create-preempt-core0-page8',
    '--thread-waits', 'notification-infinite',
    '--service-handles', 'apt-a-and-ndm-u-and-fs-user',
    '--apt-parameters', 'glance-wakeup', '--apt-lock', 'get-lock-attr0',
    '--mutex-waits', 'apt-unlocked-contended-reacquire',
    '--mutex-release', 'apt-transfer-owner-primary-cycle',
    '--address-arbitration', 'signal-all-empty',
    '--apt-init', 'application-first', '--sync-events', 'event-create-oneshot',
    '--max-instructions', '3000000',
    '--apt-screen-capture', 'set-zero',
    '--ndm-daemons', 'azahar-counter-zero-state',
    '--apt-target-platform', 'old3ds-effective-target',
]


def _thumb_ldr(rd: int, at: int, pool: int) -> int:
    """A Thumb ``ldr rd,[pc,#imm]`` to a 4-byte-aligned literal in range."""
    base_pc = (at + 4) & ~3
    delta = pool - base_pc
    assert 0 <= delta <= 1020 and delta % 4 == 0, (hex(at), hex(pool), delta)
    return 0x4800 | (rd << 8) | (delta // 4)


def _arm_ldr(rd: int, at: int, pool: int) -> int:
    delta = pool - (at + 8)
    assert 0 <= delta <= 4095, (hex(at), hex(pool))
    return 0xE59F0000 | (rd << 12) | delta


def generated_body() -> bytes:
    """The accepted suspend/6 chain + APT 0x101 + fs:USER Get (real bytes)."""
    body = bytearray(suspend.generated_body())
    # 1) trampoline: the accepted final `svc #0x7F` becomes ldr r5,=STAGE; blx r5
    assert struct.unpack_from('<H', body, OLD_MARKER - TEXT)[0] == 0xDF7F
    stage_ptr = suspend.THUMB + 0x5C
    struct.pack_into('<HH', body, OLD_MARKER - TEXT, 0x4D0E, 0x47A8)
    struct.pack_into('<I', body, stage_ptr - TEXT, STAGE | 1)
    # 2) APT:A 0x101 ARM helper: MRC TLS, 4B request, save command buffer, SVC32
    pool = {'header': APT_POOL, 'session': APT_POOL + 4}
    helper = [
        0xEE1D6F70,                                  # mrc p15,0,r6,c13,c0,3
        0xE2866080,                                  # add r6,r6,#0x80
        _arm_ldr(1, APT_HELPER + 0x08, pool['header']),
        0xE5861000,                                  # str r1,[r6]
        0xE58D6004,                                  # str r6,[sp,#4]
        _arm_ldr(0, APT_HELPER + 0x14, pool['session']),
        0xE5900000,                                  # ldr r0,[r0] the APT session
        0xEF000032,                                  # svc #0x32 (0x101, deferred)
        0xE12FFF1E,                                  # bx lr (trap+4, real ABI)
    ]
    for index, word in enumerate(helper):
        struct.pack_into('<I', body, APT_HELPER - TEXT + index * 4, word)
    # The session slot literal is the real SESSION_SLOT the accepted preseed fills.
    struct.pack_into('<II', body, APT_POOL - TEXT, 0x01010000, _SESSION_SLOT)
    # 3) the accepted 11 real Thumb caller halfwords (cmp/blt/ldrb/STRB/ldr/pop)
    for index, half in enumerate(apt_runner.THUMB_NORMAL):
        struct.pack_into('<H', body, APT_CALLER - TEXT + index * 2, half)
    # 4) the pinned real fs:USER GetServiceHandle helper (same 21 words as NDM)
    for index, word in enumerate(ndm_cli.HELPER_WORDS):
        struct.pack_into('<I', body, FS_HELPER - TEXT + index * 4, word)
    struct.pack_into('<I', body, FS_HELPER - TEXT + 0x28,
                     0xEB000000 | ((FS_NAME_WRITER - (FS_HELPER + 0x28 + 8)) >> 2))
    struct.pack_into('<II', body, FS_HELPER - TEXT + 0x54, 0x00050100, ndm_cli.SRV_SLOT)
    for index, word in enumerate(ndm_cli.NAME_WRITER_WORDS):
        struct.pack_into('<I', body, FS_NAME_WRITER - TEXT + index * 4, word)
    body[FS_NAME - TEXT:FS_NAME - TEXT + len(FS_RAW)] = FS_RAW
    # 5) this module's Thumb stage: APT 0x101 caller -> fs:USER get -> marker
    pool_at = STAGE + 0x20
    stage = [
        0xB510,                                      # +0x00 push {r4,lr}
        _thumb_ldr(0, STAGE + 0x02, pool_at + 0),    # +0x02 r0 = APT_OUT
        _thumb_ldr(5, STAGE + 0x04, pool_at + 4),    # +0x04 r5 = APT_HELPER
        _thumb_ldr(3, STAGE + 0x06, pool_at + 8),    # +0x06 r3 = APT_CALLER|1
        0x4798,                                      # +0x08 blx r3 (real Thumb caller)
        _thumb_ldr(0, STAGE + 0x0A, pool_at + 12),   # +0x0A r0 = FS_OUT
        _thumb_ldr(1, STAGE + 0x0C, pool_at + 16),   # +0x0C r1 = FS name
        0x2207,                                      # +0x0E movs r2,#7 length
        0x2300,                                      # +0x10 movs r3,#0 flags
        _thumb_ldr(5, STAGE + 0x12, pool_at + 20),   # +0x12 r5 = FS_HELPER
        0x47A8,                                      # +0x14 blx r5 (pinned helper)
        _thumb_ldr(4, STAGE + 0x16, pool_at + 24),   # +0x16 r4 = FS_OUT
        0x6820,                                      # +0x18 ldr r0,[r4]
        _thumb_ldr(4, STAGE + 0x1A, pool_at + 28),   # +0x1A r4 = FS_RESULT
        0x6020,                                      # +0x1C str r0,[r4]
        0xDF7F,                                      # +0x1E svc #0x7F stop
    ]
    for index, half in enumerate(stage):
        struct.pack_into('<H', body, STAGE - TEXT + index * 2, half)
    for index, literal in enumerate((APT_OUT, APT_HELPER, APT_CALLER | 1, FS_OUT,
                                     FS_NAME, FS_HELPER, FS_OUT, FS_RESULT)):
        struct.pack_into('<I', body, pool_at - TEXT + index * 4, literal)
    return bytes(body)


def _capture_flags(service_handles: str = 'apt-a-and-ndm-u-and-fs-user') -> list[str]:
    flags = list(CAPTURE_FLAGS)
    flags[flags.index('--service-handles') + 1] = service_handles
    return flags


def run_cli(root: Path, *, service_handles: str = 'apt-a-and-ndm-u-and-fs-user',
            include_target: bool = True, include_ndm: bool = True,
            body: bytes | None = None, observe_log: list | None = None) -> dict:
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                  data=(DATA, 1, 0x1000), bss=0x60,
                                  kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    (root / 'code').write_bytes(generated_body() if body is None else body)
    (root / 'exheader').write_bytes(bytes(exh))
    (root / 'crs').write_bytes(make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1),
                                        (DATA, 0x1060, 2)], bss_size=0x60))
    flags = _capture_flags(service_handles)
    if not include_target:
        index = flags.index('--apt-target-platform')
        del flags[index:index + 2]
    if not include_ndm:
        index = flags.index('--ndm-daemons')
        del flags[index:index + 2]
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
    out, err = io.StringIO(), io.StringIO()
    captured: dict = {}

    class Capturing(suspend.Caller):
        def setup(self):
            super().setup()
            captured['runner'] = self

    patchers = [mock.patch.object(code_boot, 'Runner', Capturing)]
    if observe_log is not None:
        real_observe = ndm_service_boot.observe

        def spy(runner, uc, pc, size):
            observe_log.append((runner.count, pc,
                                bool(getattr(runner, 'ndm_service_records', None)),
                                bool(getattr(runner, 'fs_user_service_records', None))))
            return real_observe(runner, uc, pc, size)

        patchers.append(mock.patch.object(ndm_service_boot, 'observe', side_effect=spy))
    with contextlib.ExitStack() as stack:
        for patcher in patchers:
            stack.enter_context(patcher)
        stack.enter_context(contextlib.redirect_stdout(out))
        stack.enter_context(contextlib.redirect_stderr(err))
        code = code_boot.main(args)
    report_path = root / 'out/report.json'
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': (json.loads(report_path.read_text())
                       if report_path.is_file() else None),
            'runner': captured.get('runner')}


def fs_transport(report: dict) -> dict:
    service = next(service for service in report['service_handles']['registered_services']
                   if service['service_name'] == 'fs:USER')
    return service['transport']


class FsUserProfileGateCliTests(unittest.TestCase):
    def test_capture_prerequisite_combination_really_runs_and_commits(self):
        """The exact capture flag set is ACCEPTED and the real RPCs commit."""
        observe_log: list = []
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), observe_log=observe_log)
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        # The run really got past the CLI gate and executed the generated guest.
        self.assertEqual(report['execution']['stop_category'], 'svc_unhandled')
        self.assertEqual(report['execution']['stop_detail']['svc_immediate'], 0x7F)
        self.assertTrue(report['execution']['stop_is_expected_platform_stop'])
        services = [entry['service_name']
                    for entry in report['service_handles']['registered_services']]
        self.assertEqual(services, ['APT:A', 'ndm:u', 'fs:USER'])
        # 1) the two counter-zero NDM daemon transactions really committed
        txns = report['ndm_daemons']['transactions']
        self.assertEqual([(txn['command']['id'], txn['command']['param']) for txn in txns],
                         [('0x14', '0xf'), ('0x6', '0x6')])
        self.assertEqual([txn['reply']['payload_hex'] for txn in txns],
                         ['4000140000000000', '4000060000000000'])
        controller = report['ndm_daemons']['controller']
        self.assertEqual(controller['policy'], 'azahar-counter-zero-state')
        self.assertEqual(controller['fields']['daemon_mask'], 9)
        self.assertEqual(controller['fields']['default_daemon_mask'], 15)
        self.assertEqual(controller['fields']['daemon_status'], [1, 3, 3, 1])
        self.assertEqual(controller['fields']['suspend_counters'], [0, 1, 1, 0])
        # 2) the real APT:A 0x101 provider answered declared target 0 and the
        #    guest's own ldrb/STRB read path completed (native, not mocked)
        apt = report['apt_target_platform']
        self.assertEqual(apt['policy'], 'old3ds-effective-target')
        self.assertEqual(apt['provider']['declared_effective_target'], '0x0')
        self.assertTrue(apt['provider']['declared_effective_target_typed_int'])
        self.assertGreaterEqual(apt['provider']['queries'], 1)
        record = apt['transactions'][0]
        self.assertEqual(record['reply']['readback_hex'], '800001010000000000000000')
        self.assertEqual(record['transport_result'], 0)
        self.assertEqual(record['service_result'], 0)
        self.assertEqual(record['effective_target'], 0)
        native = record['native_consumption']
        self.assertTrue(native['target_word_read_completed'])
        self.assertTrue(native['result_word_read_completed'])
        self.assertTrue(native['word1_and_word2_reads_are_distinct'])
        self.assertEqual(len(native['stores']), 1)
        self.assertEqual(native['stores'][0]['state'], 'completed')
        self.assertEqual(native['stores'][0]['value'], 0)
        # 3) the real fs:USER GetServiceHandle MOVE + the guest's own store
        fs_txn = report['fs_user_service']['transactions'][0]
        handle = fs_txn['handle']
        self.assertTrue(fs_txn['committed'])
        self.assertEqual(fs_txn['kind'], 'fs_user_get_service_handle')
        self.assertEqual(fs_txn['pair']['new_session_server_bound_pid'], 0xFFFFFFFF)
        self.assertFalse(fs_txn['pair']['fs_user_session_pid_binding_created'])
        self.assertEqual(fs_txn['reply']['wire_words'],
                         ['0x50042', '0x0', '0x10', hex(handle)])
        self.assertTrue(fs_txn['reply']['written_and_readback_verified'])
        self.assertFalse(fs_txn['reply']['guest_outptr_written_by_host'])
        observer = fs_txn['observers'][0]
        self.assertEqual(observer['native_execution_witness'],
                         'all_roles_and_next_hook_readback_confirmed')
        self.assertTrue(observer['store_readback_confirmed'])
        self.assertTrue(observer['dataloads_are_real_mem_reads'])
        self.assertEqual(observer['instructions'][3]['value_being_stored'], handle)
        self.assertTrue(observer['instructions'][3]
                        ['fresh_readback_at_next_hook']['matches_new_handle'])
        runner = result['runner']
        assert runner is not None
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(FS_OUT, 4)))[0],
                         handle)
        # 4) no FS business state was invented by the Get (or anything else)
        backend = fs_transport(report)['server_backend']
        self.assertEqual(backend['type'], 'FsUserBackend')
        self.assertEqual(backend['handler']['type'], 'FailClosedFsUserHandler')
        self.assertIsNone(backend['program_id'])
        self.assertIsNone(backend['session_state']['initialized'])
        self.assertIsNone(backend['session_state']['archives'])
        self.assertIsNone(backend['session_state']['romfs_mounted'])
        self.assertIsNone(backend['session_state']['sdk_version'])
        self.assertTrue(all(ref['program_id'] is None
                            for ref in backend['typed_session_refs']))
        self.assertEqual(fs_transport(report)['max_sessions'], 30)
        # ONE shared observer dispatch per code hook: with BOTH the ndm:u and the
        # fs:USER record families live, no (hook_counter, pc) may be observed twice
        # (the old two-call dispatch advanced the fs witness twice at 0x10097C).
        both = [entry for entry in observe_log if entry[2] and entry[3]]
        self.assertTrue(both, 'both endpoint record families must be live together')
        keys = [(entry[0], entry[1]) for entry in both]
        self.assertEqual(len(keys), len(set(keys)),
                         'the same code hook was dispatched twice to the shared engine')
        self.assertIn('fs:USER deferred', result['stdout'])
        self.assertNotIn('tool error', result['stderr'])

    def test_old_ndm_profile_keeps_the_published_unsupported_fs_boundary(self):
        """The guard fix does not widen the old profile: fs:USER stays refused."""
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), service_handles='apt-a-and-ndm-u')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        self.assertEqual(result['stderr'], '')
        report = result['report']
        assert report is not None
        services = [entry['service_name']
                    for entry in report['service_handles']['registered_services']]
        self.assertEqual(services, ['APT:A', 'ndm:u'])
        self.assertIsNone(report['fs_user_service'])
        stop = report['execution']['stop_detail']
        self.assertEqual(report['execution']['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(stop['reason'], 'unsupported_service_backend')
        self.assertFalse(stop['reply_sent'])
        # the earlier real APT/NDM stages still committed on the old profile
        self.assertEqual(len(report['apt_target_platform']['transactions']), 1)
        self.assertEqual(len(report['ndm_daemons']['transactions']), 2)

    def test_cli_gate_still_refuses_missing_apt_capable_profile(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), service_handles='none')
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        # An earlier prerequisite guard in the same CLI block still reports the
        # historical profile wording; the contract here is the honest exit 2 and
        # no report, not a particular sentence.
        self.assertIn('--service-handles', result['stderr'])
        self.assertIn('apt-a', result['stderr'])
        self.assertIsNone(result['report'])

    def test_cli_gate_still_refuses_a_missing_apt_init_prerequisite(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                          data=(DATA, 1, 0x1000), bss=0x60,
                                          kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
            exh[0x20E], exh[0x20F] = 0x34, 0x30
            struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
            exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
            (root / 'code').write_bytes(generated_body())
            (root / 'exheader').write_bytes(bytes(exh))
            (root / 'crs').write_bytes(make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1),
                                                 (DATA, 0x1060, 2)], bss_size=0x60))
            flags = _capture_flags()
            index = flags.index('--apt-init')
            del flags[index:index + 2]
            args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
            out, err = io.StringIO(), io.StringIO()
            with (contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
                code = code_boot.main(args)
        self.assertEqual(code, code_boot.EXIT_TOOL_ERROR)
        # The event-ops guard fires before the target-platform guard and names
        # the same missing prerequisite; no report/output is produced.
        self.assertIn('application-first', err.getvalue())
        self.assertFalse((root / 'out/report.json').is_file())


if __name__ == '__main__':
    unittest.main()
