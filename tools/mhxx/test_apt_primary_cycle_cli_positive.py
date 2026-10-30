"""Real-CLI positive for the explicit PRIMARY/no-waiter APT mutex release cycle.

The ONLY test-only pre-seed is the disclosed fixture of the accepted reacquire /
screen-capture positives, performed through the real ``Kernel3DS`` APIs inside a
``Runner.setup`` hook: one ``apt_lock_3ds.ServiceMutexRef`` on the real APT
backend lock, one ``notification_3ds.SemaphoreRef`` on the real SM notification
semaphore, and one real APT:A ``ClientSession`` obtained through the kernel's own
srv connect + GetServiceHandle model.  No result, Ready binding, blocked state,
PID binding or mutex ownership is fabricated.

``code_boot.main`` then builds the real Kernel3DS / ThreadManager / Unicorn
runner and the generated guest really executes

    main:    SVC24 first Acquire -> 3x SVC17 CreateEvent -> SVC8 CreateThread ->
             SVC14 transfer -> (restore) -> SVC24 63->48 reacquire,
    peer 2:  SVC24 blocked on the real SM notification semaphore,
    peer 3:  SVC25 zero-ready three-event WaitN block,
    main:    reacquire result store -> Thumb stub BLX ARM helper (ARM SVC32
             command 0x55 x2 with the reply reader) -> ARM cycle routine:
             SVC14 primary/no-waiter release -> SVC24 48->48 reacquire, twice ->
             guest-derived sentinel store + guest read-back -> SVC7F stop.

So the two added cycles are produced by the real model + the actual CPU and
consumed by the guest's own instructions, not by the HLE.  No original MHXX
``.code`` is executed this round; host Unicorn only.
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
from typing import Any, cast
from unittest import mock

import apt_lock_3ds
import apt_owner_primary_cycle_3ds as cycle_model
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
MAIN_RESUME = 0x100074
REACQUIRE_TRAP = 0x100114
REACQUIRE_NEXT = 0x100118
SC_STUB = 0x1002F6
SC_CALLER = SC_STUB + 8
SC_HELPER = 0x100380
SC_TRAP = SC_HELPER + 0x28
SC_STOP = 0x100316
CYCLE = 0x100400
CYCLE_RELEASE_TRAP = CYCLE + 0x40
CYCLE_ACQUIRE_TRAP = CYCLE + 0x48
CYCLE_LITERAL_WORK = CYCLE + 0x50
CYCLE_LITERAL_SENTINEL = CYCLE + 0x54
PRIMARY_CYCLE_PROFILE = cycle_model.PROFILE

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
    0xE59AB000,          # 0x100124 ldr r11,[r10] (keep the real handle in a register)
    0xE58A0000,          # 0x100128 str r0,[r10] (guest-native reacquire Result store)
    0xE3A07000,          # 0x10012C mov r7,#0 (two-request iteration counter)
    0xE59F5014,          # 0x100130 ldr r5,=SC_HELPER (PC 0x100138 + 0x14)
    0xE59FE014,          # 0x100134 ldr lr,=SC_STUB|1 (PC 0x10013C + 0x14)
    0xE12FFF1E,          # 0x100138 bx lr
]
SC_THUMB_WORDS = [
    0xB510,              # 0x1002F6 push {r4,lr}
    0xB082,              # 0x1002F8 sub sp,#8
    0x4D08,              # 0x1002FA ldr r5,[pc,#32] -> 0x10031C SC_HELPER
    0x47A8,              # 0x1002FC blx r5 (LR = SC_CALLER)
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
    0x4D04,              # 0x100312 ldr r5,[pc,#16] -> 0x100324 CYCLE
    0x47A8,              # 0x100314 blx r5 (ARM cycle routine)
    0xDF7F,              # 0x100316 svc #0x7F (bounded stop)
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
CYCLE_WORDS = [
    0xE92D4070,          # 0x100400 push {r4,r5,r6,lr}
    0xE3A06002,          # 0x100404 mov r6,#2 (two complete release/reacquire cycles)
    0xE1A0000B,          # 0x100408 mov r0,r11 (the real handle kept in r11)
    0xEB00000B,          # 0x10040C bl CYCLE_RELEASE_TRAP-4 (ARM SVC14 helper)
    0xE3E02000,          # 0x100410 mvn r2,#0 (infinite timeout low)
    0xE3E03000,          # 0x100414 mvn r3,#0 (infinite timeout high)
    0xE1A0000B,          # 0x100418 mov r0,r11
    0xEB000009,          # 0x10041C bl CYCLE_ACQUIRE_TRAP-4 (ARM SVC24 helper)
    0xE2566001,          # 0x100420 subs r6,r6,#1
    0x1AFFFFF7,          # 0x100424 bne 0x100408
    0xE280005A,          # 0x100428 add r0,r0,#0x5A (guest-derived sentinel from real R0)
    0xE59F301C,          # 0x10042C ldr r3,=SENTINEL (PC 0x100434 + 0x1C)
    0xE5830000,          # 0x100430 str r0,[r3]
    0xE5930000,          # 0x100434 ldr r0,[r3] (guest-native read-back of its own store)
    0xE8BD8070,          # 0x100438 pop {r4,r5,r6,pc} -> Thumb 0x100316
    0x00000000,          # 0x10043C padding
    0xEF000014,          # 0x100440 svc #0x14 primary/no-waiter release (trap)
    0xE12FFF1E,          # 0x100444 bx lr
    0xEF000024,          # 0x100448 svc #0x24 48-stale reacquire (trap)
    0xE12FFF1E,          # 0x10044C bx lr
    SENTINEL,            # 0x100450 literal
    WORK,                # 0x100454 unused guard literal
]


def live(target: object) -> Any:
    """Typed Any view used by the deliberately hostile negative tests."""
    return cast(Any, target)


def generated_body() -> bytes:
    body = bytearray(0x4000)
    for index, word in enumerate(MAIN_WORDS):
        struct.pack_into('<I', body, index * 4, word)
    struct.pack_into('<IIIII', body, 0xA0, WORK, MAIN_CALLER, SM_ENTRY, CHILD_ENTRY,
                     CHILD_STACK)
    for index, word in enumerate(CALLER_WORDS):
        struct.pack_into('<I', body, MAIN_CALLER - TEXT + index * 4, word)
    struct.pack_into('<II', body, 0x14C, SC_HELPER, SC_STUB | 1)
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
    struct.pack_into('<I', body, 0x324, CYCLE)
    for index, word in enumerate(SC_HELPER_WORDS):
        struct.pack_into('<I', body, SC_HELPER - TEXT + index * 4, word)
    struct.pack_into('<I', body, 0x3C0, 0x00550040)
    struct.pack_into('<I', body, 0x3C4, 0)
    struct.pack_into('<I', body, 0x3C8, SESSION_SLOT)
    for index, word in enumerate(CYCLE_WORDS):
        struct.pack_into('<I', body, CYCLE - TEXT + index * 4, word)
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
    '--mutex-release', PRIMARY_CYCLE_PROFILE,
    '--thread-waits', 'notification-infinite',
    '--wait-n', 'event-any-signaled-or-block', '--max-instructions', '6000',
    '--apt-screen-capture', 'set-zero',
]


def run_cli(root: Path, *, release_profile: str = PRIMARY_CYCLE_PROFILE,
            mutex_waits: str = 'apt-unlocked-contended-reacquire') -> dict:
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
    flags = list(BASE_FLAGS)
    flags[flags.index('--mutex-release') + 1] = release_profile
    flags[flags.index('--mutex-waits') + 1] = mutex_waits
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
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
            'runner': captured.get('runner')}


class PrimaryCycleCliPositiveTests(unittest.TestCase):
    def test_real_cli_two_complete_primary_release_cycles(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td))
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        runner = result['runner']
        self.assertIsNotNone(runner)
        # 1) the accepted prefix chain really ran: first acquire, transfer, child
        #    no-waiter release, WaitN block, 63 -> 48 reacquire, 2 screen commands.
        self.assertEqual(report['apt_mutex']['calls'][0]['result'], 0)
        block = report['wait_n_block']['transactions'][0]
        self.assertEqual(block['child']['thread_id'], 3)
        self.assertEqual(report['apt_screen_capture']['module_field']['commits'], 2)
        # 2) release family: transfer + child no-waiter + TWO explicit primary cycles.
        transactions = report['mutex_release']['transactions']
        kinds = [transaction.get('kind') for transaction in transactions]
        self.assertEqual(kinds, [None, 'mutex_owner_release_no_waiter',
                                 cycle_model.KIND, cycle_model.KIND])
        for transaction in transactions[2:]:
            self.assertEqual(transaction['release_profile'], PRIMARY_CYCLE_PROFILE)
            self.assertEqual(transaction['operation_kind'], 'primary_no_waiter_cycle')
            history = transaction['history']
            self.assertEqual(history['mutex_priority_before'], 48)
            self.assertEqual(history['mutex_priority_after'], 48)
            self.assertEqual(history['recursion_before'], 1)
            self.assertEqual(history['recursion_after'], 0)
            self.assertEqual(history['owner_thread_id'], 1)
            self.assertIsNone(history['holding_owner_after'])
            self.assertEqual(history['ready_competitors'], 0)
            self.assertEqual(list(history['blocked_peer_ids']), [2, 3])
            self.assertEqual(history['wakeups'], 0)
            self.assertFalse(history['context_switch'])
            checks = history['boundary_checks']
            self.assertTrue(all(value is True for key, value in checks.items()
                                if key != 'stable_components'))
            self.assertTrue(all(checks['stable_components'].values()))
            observer = transaction['observers'][0]
            self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
            self.assertTrue(observer['native_guest_executed_by_owner'])
            self.assertEqual(len(observer['instructions']), 2)
            self.assertEqual(observer['instructions'][0]['pc'], CYCLE_RELEASE_TRAP + 4)
            self.assertEqual(observer['instructions'][0]['raw_hex'], '1eff2fe1')
            self.assertEqual(observer['instructions'][0]['mode'], 'arm')
            self.assertEqual(observer['instructions'][1]['mode'], 'arm')
            self.assertEqual(observer['instructions'][0]['frozen_lr'] & 0xFFFFFFFE,
                             observer['instructions'][1]['pc'])
            self.assertGreater(observer['instructions'][1]['hook_count'],
                               observer['instructions'][0]['hook_count'])
            # No ready_peer / single-backing fiction in the cycle record.
            encoded = json.dumps(transaction)
            self.assertNotIn('"ready_peer":', encoded)
            self.assertNotIn('ready_peer_priority', encoded)
            self.assertEqual(transaction['operation_kind'], 'primary_no_waiter_cycle')
            self.assertLess(len(json.dumps(transaction).encode()) + 512, 64 * 1024)
        # 3) reacquire family: 63 -> 48 once, then 48 -> 48 twice.
        reacquire = report['apt_mutex_reacquire']
        self.assertEqual(reacquire['operation_count'], 3)
        operations = reacquire['operations']
        self.assertEqual([operation['mutation']['mutex_priority'] for operation in operations],
                         [[63, 48], [48, 48], [48, 48]])
        self.assertEqual(
            [operation['admission']['mode'] for operation in operations],
            ['legacy63_released_idle', 'primary48_stale_priority', 'primary48_stale_priority'])
        for operation in operations:
            self.assertEqual(operation['mutation']['owner_thread_id'], [None, 1])
            self.assertEqual(operation['mutation']['recursion'], [0, 1])
            self.assertEqual(operation['mutation']['effective_priority'], [48, 48])
            self.assertFalse(operation['priority_reschedule']['context_switch'])
            self.assertEqual(operation['priority_reschedule']['other_ready_thread_ids'], [])
            self.assertLess(len(json.dumps(operation).encode()) + 512, 64 * 1024)
        self.assertEqual([operation['trap']['pc'] for operation in operations],
                         [REACQUIRE_TRAP, CYCLE_ACQUIRE_TRAP, CYCLE_ACQUIRE_TRAP])
        # 4) the peers never woke: still blocked, group reverse relations intact.
        final_peers = operations[-1]['boundary_post']['stable']['peers']
        self.assertEqual(final_peers['2']['status'], 'WaitSynchAny')
        self.assertEqual(final_peers['3']['status'], 'WaitSynchAny')
        self.assertEqual(len(operations[-1]['boundary_post']['scheduler']['retentions']), 3)
        # 5) guest-derived sentinel: the guest's own store of its real R0 result (0)
        #    plus 0x5A, read back by the guest itself.
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(SENTINEL, 4)))[0], 0x5A)
        # 6) the real live mutex after the last reacquire: owned by main at 48.
        live = report['apt_mutex']['live_ownership']
        self.assertEqual(live['owner_tid'], 1)
        self.assertEqual(live['mutex']['recursion'], 1)
        self.assertEqual(live['mutex']['priority'], 48)
        # 7) bounded stop on the guest's own SVC 0x7F.
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'svc_unhandled')
        self.assertEqual(execution['stop_detail']['pc'], SC_STOP)
        self.assertEqual(execution['stop_detail']['svc_immediate'], 0x7F)
        self.assertIn('apt-mutex primary-cycle release', result['stdout'])
        self.assertIn('primary48_stale_priority', result['stdout'] + json.dumps(report))
        self.assertIsNotNone(result['trace_sha256'])
        json.dumps(report)

    def test_old_owner_profile_still_refuses_the_primary_release(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), release_profile='apt-transfer-and-owner-release')
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        transactions = report['mutex_release']['transactions']
        self.assertEqual([transaction.get('kind') for transaction in transactions],
                         [None, 'mutex_owner_release_no_waiter'])
        self.assertEqual(report['apt_mutex_reacquire']['operation_count'], 1)
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'release_request_refused')
        self.assertEqual(execution['stop_detail']['reason'], 'invalid_release_plan')
        self.assertEqual(execution['stop_detail']['transfer_reason'],
                         'invalid_ownership_or_waiter_count')
        self.assertEqual(execution['stop_detail']['owner_release_reason'],
                         'unsupported_mutex_priority')
        self.assertEqual(execution['stop_detail']['pc'], CYCLE_RELEASE_TRAP)
        live = report['apt_mutex']['live_ownership']
        self.assertEqual(live['owner_tid'], 1)
        self.assertEqual((live['mutex']['recursion'], live['mutex']['priority']), (1, 48))

    def test_new_profile_missing_dependency_exits_2_without_a_report(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), mutex_waits='none')
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertIsNone(result['report'])
        self.assertIn('--mutex-waits', result['stderr'])


if __name__ == '__main__':
    unittest.main()
