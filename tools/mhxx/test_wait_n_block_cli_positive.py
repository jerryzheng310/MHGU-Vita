"""Real-CLI zero-ready WaitN block positive with an explicit test-only fixture pre-seed.

Only the APT service-mutex *reference* is pre-seeded through the real Kernel3DS
registry API inside a test-only Runner.setup hook (the supervisor-authorized fixture
scope: APT backend/ApplicationFirst/events/session/mutex reference).  Nothing about
the run is mocked: ``code_boot.main`` builds the real Kernel3DS/ThreadManager/Unicorn
Runner, and the generated guest really executes SVC 0x24 acquire/wait, SVC 0x17
CreateEvent, SVC 0x8 CreateThread, the SVC 0x14 ReleaseMutex transfer that produces
the sealed Ready binding, the child's SVC 0x14 no-waiter release, the zero-ready SVC
0x25 WaitSynchronizationN, and main's own SVC14 return (BX LR -> caller -> native
STR of its own 0 result) before the bounded stop.  No original MHXX ``.code`` runs
here; host Unicorn only.
"""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import apt_lock_3ds
import code_boot
import kernel_3ds
import wait_n_block_record
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader

TEXT = 0x100000
RODATA = 0x101000
DATA = 0x102000
WORK = 0x102100
CHILD_STACK = 0x102800
CHILD_ENTRY = 0x100200
MAIN_CALLER = 0x100100
TRAP_WN = 0x100238
MAIN_RESUME = 0x100074


def generated_body() -> bytes:
    body = bytearray(0x4000)
    main = [
        0xE59FA098,          # 0x000 ldr r10,=WORK
        0xE59A0000,          # 0x004 ldr r0,[r10]  lock handle (pre-seeded handle)
        0xE3E02000,          # 0x008 mvn r2,#0
        0xE3E03000,          # 0x00C mvn r3,#0
        0xEF000024,          # 0x010 svc #0x24 first APT mutex acquire
        0xE3A01000, 0xEF000017, 0xE1A07001,   # 0x014..0x01C event 0 -> r7
        0xE3A01000, 0xEF000017, 0xE1A08001,   # 0x020..0x028 event 1 -> r8
        0xE3A01000, 0xEF000017, 0xE1A09001,   # 0x02C..0x034 event 2 -> r9
        0xE58A7010, 0xE58A8014, 0xE58A9018,   # 0x038..0x040 handle array at WORK+16
        0xE59FE058,          # 0x044 ldr lr,=MAIN_CALLER
        0xE3A0002F,          # 0x048 mov r0,#47 (child priority, below main 48)
        0xE59F1054,          # 0x04C ldr r1,=CHILD_ENTRY
        0xE1A0200A,          # 0x050 mov r2,r10 (arg = WORK)
        0xE59F3050,          # 0x054 ldr r3,=CHILD_STACK
        0xE3E04001,          # 0x058 mvn r4,#1 (0xFFFFFFFE)
        0xEF000008,          # 0x05C svc #0x8 CreateThread (trap)
        0xEE1D6F70,          # 0x060 resume: mrc p15,0,r6,c13,c0,3 (own TLS base)
        0xE3A00066,          # 0x064 mov r0,#0x66 sentinel
        0xE5860000,          # 0x068 str r0,[r6]
        0xE59A0000,          # 0x06C ldr r0,[r10] lock handle
        0xEF000014,          # 0x070 svc #0x14 ReleaseMutex transfer (trap)
        0xE12FFF1E,          # 0x074 bx lr (staged main resume)
    ]
    for index, word in enumerate(main):
        struct.pack_into('<I', body, index * 4, word)
    struct.pack_into('<IIII', body, 0xA0, WORK, MAIN_CALLER, CHILD_ENTRY, CHILD_STACK)
    struct.pack_into('<II', body, MAIN_CALLER - TEXT, 0xE5860000, 0xEF00007F)
    child = [
        0xE59F4038,          # 0x200 ldr r4,=WORK
        0xE5940000,          # 0x204 ldr r0,[r4]
        0xE3E02000, 0xE3E03000,   # 0x208/0x20C
        0xEF000024,          # 0x210 svc #0x24 contended mutex wait (trap)
        0xE59F4024,          # 0x214 resume: ldr r4,=WORK
        0xE5940000,          # 0x218 ldr r0,[r4]
        0xEF000014,          # 0x21C svc #0x14 no-waiter release (trap)
        0xE59F4018,          # 0x220 resume: ldr r4,=WORK
        0xE2841010,          # 0x224 add r1,r4,#16 event array
        0xE3E00000,          # 0x228 mvn r0,#0 timeout low
        0xE3A02003, 0xE3A03000,   # 0x22C/0x230 count 3 / wait_all 0
        0xE3E04000,          # 0x234 mvn r4,#0 timeout high
        0xEF000025,          # 0x238 svc #0x25 zero-ready WaitN (trap)
        0xEF00007F,          # 0x23C bounded stop (never reached here)
    ]
    for index, word in enumerate(child):
        struct.pack_into('<I', body, CHILD_ENTRY - TEXT + index * 4, word)
    struct.pack_into('<I', body, 0x240, WORK)
    return bytes(body)


class PreseedRunner(code_boot.Runner):
    """Test-only fixture hook: allocate the APT mutex reference via the real registry.

    The APT backend/ApplicationFirst object already exist from the real CLI kernel
    construction; this hook only adds the single ServiceMutexRef handle and writes
    its real handle value into the generated guest's WORK word.  No runner result,
    Ready binding, context or blocked state is fabricated.
    """

    def setup(self):
        super().setup()
        kernel = self.kernel
        assert kernel is not None and kernel.handles is not None and kernel.process_identity is not None
        entry = kernel.service_registry['APT:A']
        backend = entry.transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService) and backend.lock is not None
        ref = apt_lock_3ds.ServiceMutexRef(backend.lock, kernel.process_identity.pid, 0, 0)
        kernel.handles.allocate('ServiceMutexRef', 0, 0, session=ref)
        # The accepted unit fixtures set the same SM notification-enablement
        # precondition host-side; the real guest would set it through the SM
        # EnableNotification IPC. This is fixture session state, not a runner
        # result or a fabricated Ready/blocked condition.
        service = kernel.srv_service()
        assert service is not None and service.notification_registry is not None
        process = service.notification_registry.records[kernel.process_identity.pid]
        process.notification_enabled = True
        self.uc.mem_write(WORK, struct.pack('<I', ref.handle))
        self.preseeded_handle = ref.handle


BASE_FLAGS = [
    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
    '--fp-context', 'kernel-enabled-vfp', '--threading', 'create-preempt-core0-page8',
    '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a',
    '--apt-lock', 'get-lock-attr0', '--sync-objects', 'mutex-create-unlocked',
    '--mutex-waits', 'apt-unlocked-and-contended', '--apt-init', 'application-first',
    '--sync-events', 'event-create-oneshot', '--mutex-release', 'apt-transfer-and-owner-release',
    '--wait-n', 'event-any-signaled-or-block', '--max-instructions', '4000',
]


def run_cli(root: Path) -> dict:
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                 data=(DATA, 1, 0x1000), bss=0x60,
                                 kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    crs = make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1), (DATA, 0x1060, 2)], bss_size=0x60)
    (root / 'code').write_bytes(generated_body())
    (root / 'exheader').write_bytes(bytes(exh))
    (root / 'crs').write_bytes(crs)
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + BASE_FLAGS
    out, err = io.StringIO(), io.StringIO()
    captured = {}
    class Capturing(PreseedRunner):
        def setup(self):
            super().setup()
            captured['handle'] = self.preseeded_handle
    with (mock.patch.object(code_boot, 'Runner', Capturing),
          contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
        code = code_boot.main(args)
    report_path, trace_path = root / 'out/report.json', root / 'out/trace.json'
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': json.loads(report_path.read_text()) if report_path.is_file() else None,
            'trace': json.loads(trace_path.read_text()) if trace_path.is_file() else None,
            'trace_sha256': (hashlib.sha256(trace_path.read_bytes()).hexdigest()
                             if trace_path.is_file() else None),
            'handle': captured.get('handle')}


class WaitNBlockCliPositiveTests(unittest.TestCase):
    def test_real_cli_zero_ready_block_positive(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td))
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        self.assertIsNotNone(report)
        record, = report['wait_n_block']['transactions']
        self.assertEqual(report['wait_n'], [])
        # The complete record (both native observer hooks included) fits the real
        # 64KiB cap, and its compact final readback expands to the actual fresh
        # final snapshot with independently recomputed canonical digests.
        self.assertEqual(record['record_schema'], wait_n_block_record.RECORD_SCHEMA)
        self.assertLess(len(json.dumps(record).encode()), 64 * 1024)
        self.assertEqual(len(record['observers'][0]['instructions']), 2)
        self.assertTrue(record['observers'][0]['native_guest_executed_by_owner'])
        expanded = wait_n_block_record.expand_final(record)
        self.assertTrue(expanded['ok'], expanded['reason'])
        self.assertEqual(expanded['final']['observations']['records'],
                         record['boundary_post']['observations']['records'] + 1)
        self.assertEqual(expanded['final']['cpu_architecture'], record['final_cpu'])
        self.assertTrue(wait_n_block_record.verify_record(record)['ok'])
        self.assertEqual([m['member_index'] for m in record['members']], [0, 1, 2])
        self.assertTrue(all(m['backing']['type'] == 'ApplicationEventBacking'
                            for m in record['members']))
        self.assertEqual(record['ready_main']['origin'], 'apt_mutex_release_transfer')
        self.assertTrue(record['ready_main']['restored_architecture_is_binding'])
        self.assertEqual(record['ready_main']['restored_architecture']['gpr']['r0'], 0)
        self.assertEqual(record['ready_main']['restored_architecture']['gpr']['pc'], MAIN_RESUME)
        self.assertFalse(record['result_ready'] or record['svc_complete'])
        self.assertFalse(record['timer_scheduled'] or record['wake_implemented'])
        self.assertEqual(record['child']['saved_r0'], 0xFFFFFFFF)
        self.assertEqual(record['child']['saved_pc'], TRAP_WN)
        self.assertTrue(record['linearization']['binding_consumed_verified'])
        observer = record['observers'][0]
        self.assertTrue(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertIn('wait-n block wait_n_block_zero_ready', result['stdout'])
        self.assertIn('plural=True', result['stdout'])
        self.assertEqual(report['execution']['stop_category'], 'svc_unhandled')
        self.assertEqual(report['execution']['stop_detail']['svc_immediate'], 0x7F)
        self.assertEqual(report['execution']['stop_detail']['pc'], MAIN_CALLER + 4)
        threading = report['threading']
        self.assertEqual(threading['current_thread_id'], threading['primary_thread_id'])
        json.dumps(report)


if __name__ == '__main__':
    unittest.main()
