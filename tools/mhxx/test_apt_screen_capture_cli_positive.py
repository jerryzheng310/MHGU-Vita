"""Real-CLI positive for the deferred APT:A SetScreenCapturePostPermission subset.

The harness follows the accepted reacquire positive: the ONLY test-only fixture
pre-seed is performed through the real ``Kernel3DS`` APIs inside a
``Runner.setup`` hook, and it is disclosed here exactly:

* one ``apt_lock_3ds.ServiceMutexRef`` is allocated in the real handle namespace
  (the APT service mutex reference the generated guest reloads), and
* one ``notification_3ds.SemaphoreRef`` (the SM notification semaphore the SM
  peer blocks on), and
* one REAL APT:A ``ClientSession`` is obtained through the kernel's own
  ``srv:`` connect + GetServiceHandle model (``test_apt_lock.apt_session``) and
  its real handle value is written into the guest's DATA session slot.

Nothing else is fabricated: ``code_boot.main`` builds the real Kernel3DS /
ThreadManager / Unicorn runner, and the generated guest really executes

    main:   SVC24 first acquire -> 3x SVC17 CreateEvent -> SVC8 CreateThread ->
            SVC14 release/transfer -> restore -> SVC24 reacquire,
    peer 2: SVC24 blocked on the real SM notification semaphore,
    peer 3: SVC25 zero-ready three-event WaitN block,
    main:   reacquire result store -> Thumb stub BLX ARM helper (ARM SVC32
            command 0x55, reply reader `cmp/blt 01db/ldr [sp,#4]/ldr [r0,#4]`)
            -> guest stores Result 0 + 0x5A into the DATA sentinel -> loop for a
            SECOND identical Set-zero request -> SVC7F bounded stop.

So the transport Result 0, the service Result word 0 and the shared module field
are committed by the real model/CPU/engine hooks and consumed by the guest's own
store, never by the HLE. No original MHXX ``.code`` is executed.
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
import notification_3ds
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER

TEXT = 0x100000
RODATA = 0x101000
DATA = 0x102000
WORK = 0x102100
SESSION_SLOT = 0x102104
SENTINEL = 0x102108
CHILD_STACK = 0x102800
CHILD_ENTRY = 0x100200
SM_ENTRY = 0x100280
MAIN_CALLER = 0x100100
RECALL_CALLER = 0x100124
TRAP_WN = 0x100238
MAIN_RESUME = 0x100074
REACQUIRE_TRAP = 0x100114
REACQUIRE_NEXT = 0x100118
SC_STUB = 0x1002F6
SC_CALLER = SC_STUB + 8
SC_HELPER = 0x100380
SC_TRAP = SC_HELPER + 0x28
SC_STOP = SC_STUB + 0x1C

MAIN_WORDS = [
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
    0xE3A00018,          # 0x048 mov r0,#24 (SM waiter child priority)
    0xE59F1054,          # 0x04C ldr r1,=SM_ENTRY
    0xE1A0200A,          # 0x050 mov r2,r10 (arg = WORK)
    0xE59F3054,          # 0x054 ldr r3,=CHILD_STACK
    0xE3E04001,          # 0x058 mvn r4,#1
    0xEF000008,          # 0x05C svc #0x8 CreateThread A (trap -> SM wait)
    0xE3A0002F,          # 0x060 mov r0,#47 (mutex contender priority)
    0xE59F1040,          # 0x064 ldr r1,=CHILD_ENTRY
    0xE1A0200A,          # 0x068 mov r2,r10 (arg = WORK)
    0xE59F303C,          # 0x06C ldr r3,=CHILD_STACK
    0xE3E04001,          # 0x070 mvn r4,#1
    0xEF000008,          # 0x074 svc #0x8 CreateThread B (trap -> contended wait)
    0xEE1D6F70,          # 0x078 mrc p15,0,r6,c13,c0,3 (own TLS base)
    0xE3A00066,          # 0x07C mov r0,#0x66 sentinel
    0xE5860000,          # 0x080 str r0,[r6]
    0xE59A0000,          # 0x084 ldr r0,[r10] lock handle
    0xEF000014,          # 0x088 svc #0x14 ReleaseMutex transfer (trap)
    0xE12FFF1E,          # 0x08C bx lr (staged main resume; LR = MAIN_CALLER)
]
CALLER_WORDS = [
    0xE59F4014,          # 0x100100 ldr r4,=WORK
    0xE5940000,          # 0x100104 ldr r0,[r4] lock handle
    0xE3E02000,          # 0x100108 mvn r2,#0
    0xE3E03000,          # 0x10010C mvn r3,#0
    0xE59FE008,          # 0x100110 ldr lr,=RECALL_CALLER
    0xEF000024,          # 0x100114 svc #0x24 unlocked reacquire (trap)
    0xE12FFF1E,          # 0x100118 bx lr
    WORK,                # 0x10011C literal WORK
    RECALL_CALLER,       # 0x100120 literal RECALL_CALLER
    0xE58A0000,          # 0x100124 str r0,[r10] (guest-native reacquire Result store)
    0xE3A07000,          # 0x100128 mov r7,#0 (two-request iteration counter)
    0xE59F5014,          # 0x10012C ldr r5,=SC_HELPER      (PC 0x100134 + 0x14)
    0xE59FE014,          # 0x100130 ldr lr,=SC_STUB|1       (PC 0x100138 + 0x14)
    0xE12FFF1E,          # 0x100134 bx lr
]
SC_THUMB_WORDS = [
    0xB510,              # 0x1002F6 push {r4,lr}
    0xB082,              # 0x1002F8 sub sp,#8
    0x4D08,              # 0x1002FA ldr r5,[pc,#32] -> 0x10031C SC_HELPER
    0x47A8,              # 0x1002FC blx r5  (LR = SC_CALLER)
    0x2800,              # 0x1002FE cmp r0,#0
    0xDB01,              # 0x100300 blt SC_CALLER+8 (skips the two loads)
    0x9801,              # 0x100302 ldr r0,[sp,#4]
    0x6840,              # 0x100304 ldr r0,[r0,#4]
    0x305A,              # 0x100306 adds r0,#0x5A
    0x4B05,              # 0x100308 ldr r3,[pc,#20] -> 0x100320 sentinel
    0x6018,              # 0x10030A str r0,[r3]
    0x3701,              # 0x10030C adds r7,#1
    0x2F02,              # 0x10030E cmp r7,#2
    0xDBF1,              # 0x100310 blt SC_STUB (second identical request)
    0xDF7F,              # 0x100312 svc #0x7F (bounded stop)
]
SC_HELPER_WORDS = [
    0xEE1D4F70,          # 0x100380 mrc p15,0,r4,c13,c0,3
    0xE2844080,          # 0x100384 add r4,#0x80
    0xE59F5030,          # 0x100388 ldr r5,=0x00550040 (PC 0x100390 + 0x30)
    0xE5845000,          # 0x10038C str r5,[r4]
    0xE59F502C,          # 0x100390 ldr r5,=0 (PC 0x100398 + 0x2C)
    0xE5845004,          # 0x100394 str r5,[r4,#4]
    0xE5C45004,          # 0x100398 strb r5,[r4,#4]
    0xE58D4004,          # 0x10039C str r4,[sp,#4]
    0xE59F5020,          # 0x1003A0 ldr r5,=SESSION_SLOT (PC 0x1003A8 + 0x20)
    0xE5950000,          # 0x1003A4 ldr r0,[r5]
    0xEF000032,          # 0x1003A8 svc #0x32 (the deferred command 0x55 trap)
    0xE12FFF1E,          # 0x1003AC bx lr
]


def generated_body() -> bytes:
    body = bytearray(0x4000)
    for index, word in enumerate(MAIN_WORDS):
        struct.pack_into('<I', body, index * 4, word)
    struct.pack_into('<IIIII', body, 0xA0, WORK, MAIN_CALLER, SM_ENTRY, CHILD_ENTRY,
                     CHILD_STACK)
    for index, word in enumerate(CALLER_WORDS):
        struct.pack_into('<I', body, MAIN_CALLER - TEXT + index * 4, word)
    struct.pack_into('<II', body, 0x148, SC_HELPER, SC_STUB | 1)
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
    sm_child = [
        0xE59F4010,          # 0x280 ldr r4,=WORK
        0xE5940020,          # 0x284 ldr r0,[r4,#32] SM semaphore handle
        0xE3E02000,          # 0x288 mvn r2,#0
        0xE3E03000,          # 0x28C mvn r3,#0
        0xEF000024,          # 0x290 svc #0x24 notification-infinite wait (trap)
        0xEF00007F,          # 0x294 bounded stop (never reached here)
        WORK,                # 0x298 literal WORK
    ]
    for index, word in enumerate(sm_child):
        struct.pack_into('<I', body, SM_ENTRY - TEXT + index * 4, word)
    for index, half in enumerate(SC_THUMB_WORDS):
        struct.pack_into('<H', body, SC_STUB - TEXT + index * 2, half)
    struct.pack_into('<I', body, 0x31C, SC_HELPER)
    struct.pack_into('<I', body, 0x320, SENTINEL)
    for index, word in enumerate(SC_HELPER_WORDS):
        struct.pack_into('<I', body, SC_HELPER - TEXT + index * 4, word)
    struct.pack_into('<I', body, 0x3C0, 0x00550040)
    struct.pack_into('<I', body, 0x3C4, 0)
    struct.pack_into('<I', body, 0x3C8, SESSION_SLOT)
    return bytes(body)


class PreseedRunner(code_boot.Runner):
    """Disclosed fixture hook: real handles + one real APT:A ClientSession."""

    last_session = None

    def setup(self):
        super().setup()
        kernel = self.kernel
        assert kernel is not None and kernel.handles is not None
        assert kernel.process_identity is not None
        entry = kernel.service_registry['APT:A']
        backend = entry.transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService) and backend.lock is not None
        ref = apt_lock_3ds.ServiceMutexRef(backend.lock, kernel.process_identity.pid, 0, 0)
        kernel.handles.allocate('ServiceMutexRef', 0, 0, session=ref)
        service = kernel.srv_service()
        assert service is not None and service.notification_registry is not None
        process = service.notification_registry.records[kernel.process_identity.pid]
        process.notification_enabled = True
        semaphore_ref = notification_3ds.SemaphoreRef(process.semaphore, 0, 0)
        kernel.handles.allocate('SemaphoreRef', 0, 0, session=semaphore_ref)
        self.uc.mem_write(WORK, struct.pack('<I', ref.handle))
        self.uc.mem_write(WORK + 32, struct.pack('<I', semaphore_ref.handle))
        from test_apt_lock import apt_session as open_session
        self.apt_session = open_session(kernel)
        self.uc.mem_write(SESSION_SLOT, struct.pack('<I', self.apt_session.handle))
        PreseedRunner.last_session = self.apt_session
        self.preseeded_handle = ref.handle


BASE_FLAGS = [
    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
    '--fp-context', 'kernel-enabled-vfp', '--threading', 'create-preempt-core0-page8',
    '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a',
    '--apt-lock', 'get-lock-attr0', '--sync-objects', 'mutex-create-unlocked',
    '--mutex-waits', 'apt-unlocked-contended-reacquire', '--apt-init', 'application-first',
    '--sync-events', 'event-create-oneshot',
    '--mutex-release', 'apt-transfer-and-owner-release',
    '--thread-waits', 'notification-infinite',
    '--wait-n', 'event-any-signaled-or-block', '--max-instructions', '6000',
]


def run_cli(root: Path, *, screen_capture: str = 'set-zero') -> dict:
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
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + BASE_FLAGS
    if screen_capture != 'none':
        args += ['--apt-screen-capture', screen_capture]
    out, err = io.StringIO(), io.StringIO()
    captured: dict = {}

    class Capturing(PreseedRunner):
        def setup(self):
            super().setup()
            captured['runner'] = self

    with (mock.patch.object(code_boot, 'Runner', Capturing),
          contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
        code = code_boot.main(args)
    report_path, trace_path = root / 'out/report.json', root / 'out/trace.json'
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': json.loads(report_path.read_text()) if report_path.is_file() else None,
            'trace': json.loads(trace_path.read_text()) if trace_path.is_file() else None,
            'trace_sha256': (hashlib.sha256(trace_path.read_bytes()).hexdigest()
                             if trace_path.is_file() else None),
            'runner': captured.get('runner'),
            'handle': (PreseedRunner.last_session.handle
                       if PreseedRunner.last_session is not None else None)}


class ScreenCaptureCliPositiveTests(unittest.TestCase):
    def test_real_group_cli_commits_two_set_zero_transactions(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td))
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        runner = result['runner']
        self.assertIsNotNone(runner)
        # 1) the accepted reacquire chain really ran before the capture command.
        self.assertEqual(report['apt_mutex']['calls'][0]['result'], 0)
        self.assertEqual(report['apt_mutex_reacquire']['operation_count'], 1)
        block = report['wait_n_block']['transactions'][0]
        self.assertEqual(block['child']['thread_id'], 3)
        # 2) two REAL Set-zero transactions, each with the full native witness.
        section = report['apt_screen_capture']
        self.assertEqual(section['policy'], 'set-zero')
        self.assertEqual(section['module_field']['value'], '0x0')
        self.assertEqual(section['module_field']['commits'], 2)
        calls = section['calls']
        self.assertEqual(len(calls), 2)
        for index, call in enumerate(calls):
            self.assertEqual(call['operation_index'], index)
            self.assertEqual(call['transport_result'], 0)
            self.assertEqual(call['service_result'], 0)
            self.assertEqual(call['bound_pid_after'], '0xffffffff')
            self.assertEqual(call['reply']['readback_hex'], '4000550000000000')
            self.assertTrue(call['reply']['request_and_reply_bytes_identical'])
            self.assertTrue(call['boundary_checks']['cpu_exact_two_register_delta'])
            self.assertTrue(call['boundary_checks']['mask_exact_delta'])
            self.assertTrue(all(call['boundary_checks'][key] is True
                                for key in call['boundary_checks']
                                if key != 'stable_components'))
            self.assertTrue(all(call['boundary_checks']['stable_components'].values()))
            observer = call['observers'][0]
            self.assertEqual(observer['native_execution_witness'],
                             'next_readback_confirmed')
            self.assertEqual([entry['kind'] for entry in observer['instructions']],
                             ['svc_return', 'bx_target', 'blt', 'blt_not_taken',
                              'reply_load'])
            # Source bytes are the ORIGINAL 01db sequence and every recorded raw is
            # the actual fresh read, equal to the frozen witness tuple.
            self.assertEqual([entry['raw_hex'] for entry in observer['instructions']],
                             ['1eff2fe1', '0028', '01db', '0198', '4068'])
            for entry in observer['instructions']:
                self.assertEqual(entry['raw_hex'], entry['frozen_raw_hex'])
            self.assertEqual(observer['instructions'][3]['executed_instruction_kind'],
                             'stack_load')
            reads = {read['kind']: read for read in observer['reads']}
            self.assertEqual(reads['stack_load']['instruction_bytes'], '0198')
            self.assertEqual(reads['stack_load']['frozen_instruction_bytes'], '0198')
            self.assertEqual(reads['stack_load']['instruction_size'], 2)
            self.assertEqual(reads['reply_load']['instruction_bytes'], '4068')
            self.assertEqual(reads['reply_load']['frozen_instruction_bytes'], '4068')
            self.assertEqual(reads['stack_load']['value'], int(call['request']['address'], 16))
            self.assertEqual(reads['reply_load']['value'], 0)
            self.assertEqual(reads['reply_load']['registers_before']['r0'],
                             int(call['request']['address'], 16))
            self.assertEqual(reads['reply_load']['destination_register'], 'r0')
            self.assertTrue(reads['reply_load']['destination_holds_the_read_value'])
        self.assertIsNone(calls[0]['module_field']['before'])
        self.assertEqual(calls[0]['module_field']['after'], '0x0')
        self.assertEqual(calls[0]['reply']['kernel_written_bytes_newly_marked'], 8)
        self.assertEqual(calls[1]['module_field']['before'], '0x0')
        self.assertEqual(calls[1]['module_field']['after'], '0x0')
        # A repeated Set-zero really writes again (one new kernel-write receipt).
        self.assertEqual(calls[1]['reply']['kernel_written_bytes_newly_marked'], 0)
        self.assertEqual(calls[1]['boundary_post']['stable']['masks']['reply_kernel_mask'],
                         [1] * 8)
        print_bytes = [len(json.dumps(call).encode()) for call in calls]
        for size in print_bytes:
            self.assertLess(size + 512, 64 * 1024)
        # 3) the real three-member group peer + SM peer stayed blocked/unchanged.
        pre = calls[0]['boundary_pre']
        self.assertEqual(set(pre['stable']['peers']), {'1', '2', '3'})
        self.assertEqual(len(pre['stable']['peers']['3']['refs']), 3)
        self.assertEqual(len(pre['stable']['peers']['3']['backings']), 3)
        self.assertEqual(len(pre['stable']['peers']['3']['reverse']), 3)
        self.assertEqual(len(pre['scheduler']['retentions']), 3)
        self.assertEqual(pre['stable']['peers']['2']['status'], 'WaitSynchAny')
        self.assertEqual(pre['stable']['peers']['3']['status'], 'WaitSynchAny')
        mutex = pre['stable']['service_mutex']
        self.assertEqual((mutex['owner_thread_id'], mutex['recursion'],
                          mutex['priority']), (1, 1, 48))
        # The guest itself stored the consumed Result 0 (+0x5A) into DATA.
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(SENTINEL, 4)))[0], 0x5A)
        # 4) real bounded stop on the guest's own SVC 0x7F after the store loop.
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'svc_unhandled')
        self.assertEqual(execution['stop_detail']['pc'], SC_STOP)
        self.assertEqual(execution['stop_detail']['svc_immediate'], 0x7F)
        self.assertEqual(report['threading']['current_thread_id'],
                         report['threading']['primary_thread_id'])
        self.assertIn('apt-screen-capture', result['stdout'])
        self.assertIn('native_witness=next_readback_confirmed', result['stdout'])
        self.assertIsNotNone(result['trace_sha256'])
        json.dumps(report)

    def test_default_off_keeps_the_unknown_command_boundary_with_no_reply(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), screen_capture='none')
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        self.assertIsNone(report['apt_screen_capture'])
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(execution['stop_detail']['reason'], 'apt_command_unimplemented')
        self.assertIs(execution['stop_detail']['reply_sent'], False)
        self.assertEqual(execution['stop_detail']['pc'], SC_TRAP)
        self.assertEqual(report['apt_mutex_reacquire']['operation_count'], 1)
        runner = result['runner']
        self.assertIsNotNone(runner)
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(SENTINEL, 4)))[0], 0)
        backend = runner.kernel.service_registry['APT:A'].transport.server_backend
        self.assertIsNone(backend.screen_capture_post_permission)
        self.assertNotIn('apt-screen-capture', result['stdout'])


if __name__ == '__main__':
    unittest.main()
