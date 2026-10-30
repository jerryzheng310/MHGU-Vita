"""Real-CLI positive for the unlocked-contended APT service-mutex reacquire subset.

The ONLY test-only fixture pre-seed is the APT service-mutex *reference* (through
the real ``Kernel3DS`` handle namespace inside a ``Runner.setup`` hook) plus the
host-side SM notification-enablement precondition the accepted three-thread
fixtures also set.  Nothing else is fabricated: ``code_boot.main`` builds the real
Kernel3DS/ThreadManager/Unicorn runner and the generated guest really executes

    main:   SVC 0x24 first Acquire -> 3x SVC 0x17 CreateEvent -> SVC 0x8
            CreateThread -> SVC 0x14 ReleaseMutex (single-waiter transfer),
    child:  SVC 0x24 contended wait -> SVC 0x14 owner/no-waiter release (leaves
            priority 63, no owner) -> SVC 0x25 zero-ready three-event WaitN block,
    main:   restored at its own SVC14 return -> ARM ``bx lr`` -> caller which
            reloads the mutex handle and executes the REAL ``svc #0x24``
            reacquire -> ``bx lr`` -> caller storing its own R0 result (0) into
            the guest WORK word -> SVC 0x7F bounded stop.

So the reacquire Result/native return is produced by the model + actual CPU and
proven by the guest's own store, not by the HLE.  No original MHXX ``.code`` is
executed this round; host Unicorn only.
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

import apt_mutex_reacquire_record as record_bound
import code_boot
import kernel_3ds
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader

TEXT = 0x100000
RODATA = 0x101000
DATA = 0x102000
WORK = 0x102100
CHILD_STACK = 0x102800
CHILD_ENTRY = 0x100200
SM_ENTRY = 0x100280
MAIN_CALLER = 0x100100
RECALL_CALLER = 0x100124
TRAP_WN = 0x100238
MAIN_RESUME = 0x100074
REACQUIRE_TRAP = 0x100114
REACQUIRE_NEXT = 0x100118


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
    for index, word in enumerate(main):
        struct.pack_into('<I', body, index * 4, word)
    struct.pack_into('<IIIII', body, 0xA0, WORK, MAIN_CALLER, SM_ENTRY, CHILD_ENTRY, CHILD_STACK)
    # Main's restored continuation: a REAL ARM svc #0x24 reacquire, then bx lr to
    # a caller that stores its own result into WORK and stops on SVC 0x7F.
    caller = [
        0xE59F4014,          # 0x100100 ldr r4,=WORK
        0xE5940000,          # 0x100104 ldr r0,[r4] lock handle
        0xE3E02000,          # 0x100108 mvn r2,#0
        0xE3E03000,          # 0x10010C mvn r3,#0
        0xE59FE008,          # 0x100110 ldr lr,=RECALL_CALLER
        0xEF000024,          # 0x100114 svc #0x24 unlocked reacquire (trap)
        0xE12FFF1E,          # 0x100118 bx lr
        WORK,                # 0x10011C literal WORK
        RECALL_CALLER,       # 0x100120 literal RECALL_CALLER
        0xE58A0000,          # 0x100124 str r0,[r10] (guest-native Result store)
        0xEF00007F,          # 0x100128 svc #0x7f bounded stop
    ]
    for index, word in enumerate(caller):
        struct.pack_into('<I', body, MAIN_CALLER - TEXT + index * 4, word)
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
    # Child A (thread 2): real SVC 0x24 on the process notification semaphore handle
    # (SM-prereq fixture) -> a real blocked WaitSynchAny peer with semaphore count 0.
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
    return bytes(body)


class PreseedRunner(code_boot.Runner):
    """Test-only fixture hook: allocate the APT mutex reference via the real registry.

    The APT backend/ApplicationFirst object already exist from the real CLI kernel
    construction; this hook only adds the single ServiceMutexRef handle and writes
    its real handle value into the generated guest's WORK word.  No runner result,
    Ready binding, blocked state or mutex ownership is fabricated.
    """

    def setup(self):
        super().setup()
        kernel = self.kernel
        assert kernel is not None and kernel.handles is not None and kernel.process_identity is not None
        entry = kernel.service_registry['APT:A']
        backend = entry.transport.server_backend
        assert isinstance(backend, kernel_3ds.APTServerService) and backend.lock is not None
        import apt_lock_3ds
        ref = apt_lock_3ds.ServiceMutexRef(backend.lock, kernel.process_identity.pid, 0, 0)
        kernel.handles.allocate('ServiceMutexRef', 0, 0, session=ref)
        service = kernel.srv_service()
        assert service is not None and service.notification_registry is not None
        process = service.notification_registry.records[kernel.process_identity.pid]
        process.notification_enabled = True
        import notification_3ds
        semaphore_ref = notification_3ds.SemaphoreRef(process.semaphore, 0, 0)
        kernel.handles.allocate('SemaphoreRef', 0, 0, session=semaphore_ref)
        self.uc.mem_write(WORK, struct.pack('<I', ref.handle))
        self.uc.mem_write(WORK + 32, struct.pack('<I', semaphore_ref.handle))
        self.preseeded_handle = ref.handle


BASE_FLAGS = [
    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
    '--thread-context', 'kernel-tls', '--system-profile', 'old3ds-exheader',
    '--resource-limits', 'application-commit', '--cpu', 'arm11mpcore',
    '--fp-context', 'kernel-enabled-vfp', '--threading', 'create-preempt-core0-page8',
    '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a',
    '--apt-lock', 'get-lock-attr0', '--sync-objects', 'mutex-create-unlocked',
    '--mutex-waits', 'apt-unlocked-contended-reacquire', '--apt-init', 'application-first',
    '--sync-events', 'event-create-oneshot', '--mutex-release', 'apt-transfer-and-owner-release',
    '--thread-waits', 'notification-infinite',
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


class ReacquireCliPositiveTests(unittest.TestCase):
    def run_positive(self):
        with tempfile.TemporaryDirectory() as td:
            return run_cli(Path(td))

    def test_real_cli_reacquire_positive(self):
        result = self.run_positive()
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        self.assertIsNotNone(report)
        record = result['runner']
        self.assertIsNotNone(record)
        # 1) the accepted first-acquire/transfer/release/WaitN chain really ran
        self.assertEqual(len(report['apt_mutex']['calls']), 1)
        self.assertEqual(report['apt_mutex']['policy'], 'apt-unlocked-contended-reacquire')
        first = report['apt_mutex']['calls'][0]
        self.assertEqual((first['result'], first['completed']), (0, True))
        self.assertEqual(len(report['wait_n_block']['transactions']), 1)
        block = report['wait_n_block']['transactions'][0]
        self.assertEqual(block['child']['thread_id'], 3)
        self.assertTrue(block['ready_main']['restored_architecture_is_binding'])
        self.assertFalse(block['result_ready'] or block['svc_complete'])
        # 2) exactly ONE bounded reacquire operation, independent schema, < 64KiB
        reacquire = report['apt_mutex_reacquire']
        self.assertIsNotNone(reacquire)
        self.assertEqual(reacquire['operation_count'], 1)
        self.assertEqual(reacquire['kind'], 'apt_mutex_unlocked_contended_reacquire')
        operation = reacquire['operations'][0]
        self.assertEqual(operation['record_schema'], record_bound.RECORD_SCHEMA)
        self.assertLess(record_bound.record_bytes(operation), 64 * 1024)
        self.assertTrue(record_bound.verify_operation(operation)['ok'],
                        record_bound.verify_operation(operation))
        expanded = record_bound.expand_final(operation)
        self.assertTrue(expanded['ok'], expanded['reason'])
        self.assertEqual(expanded['final']['cpu_architecture'], operation['final_cpu'])
        self.assertNotIn('wait_n_block_record/2', json.dumps(operation))
        self.assertEqual(operation['trap']['pc'], REACQUIRE_TRAP)
        self.assertEqual(operation['trap']['bytes'] if 'bytes' in operation['trap'] else
                         operation['trap']['raw_hex'], '240000ef')
        self.assertEqual(operation['trap']['next_pc'], REACQUIRE_NEXT)
        # 3) real model delta + reschedule request with no competitor
        self.assertEqual(operation['mutation']['mutex_priority'], [63, 48])
        self.assertEqual(operation['mutation']['owner_thread_id'], [None, 1])
        self.assertEqual(operation['mutation']['recursion'], [0, 1])
        self.assertEqual(operation['mutation']['effective_priority'], [48, 48])
        self.assertEqual(operation['priority_reschedule']['selected_thread_id'], 1)
        self.assertEqual(operation['priority_reschedule']['other_ready_thread_ids'], [])
        self.assertFalse(operation['priority_reschedule']['context_switch'])
        self.assertTrue(operation['priority_reschedule']['requested'])
        self.assertTrue(all(operation['boundary_checks'][key] is True
                            for key in operation['boundary_checks']
                            if key != 'stable_components'))
        self.assertTrue(all(operation['boundary_checks']['stable_components'].values()))
        live = report['apt_mutex']['live_ownership']
        self.assertEqual(live['owner_tid'], 1)
        self.assertEqual(live['mutex']['recursion'], 1)
        self.assertEqual(live['mutex']['priority'], 48)
        self.assertTrue(live['mutex']['currently_unlocked'] is False)
        # 4) the actual native continuation: ARM bx lr -> frozen-LR caller -> guest store
        observer = operation['observers'][0]
        self.assertEqual(len(observer['instructions']), 2)
        self.assertEqual(observer['instructions'][0]['pc'], REACQUIRE_NEXT)
        self.assertEqual(observer['instructions'][0]['raw_hex'], '1eff2fe1')
        self.assertEqual(observer['instructions'][0]['mode'], 'arm')
        self.assertEqual(observer['instructions'][0]['frozen_lr'], RECALL_CALLER)
        self.assertEqual(observer['instructions'][1]['pc'], RECALL_CALLER)
        self.assertEqual(observer['instructions'][1]['mode'], 'arm')
        self.assertGreater(observer['instructions'][1]['hook_count'],
                           observer['instructions'][0]['hook_count'])
        self.assertEqual(observer['instructions'][1]['before']['gpr']['lr'], RECALL_CALLER)
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertTrue(observer['native_guest_executed_by_owner'])
        # The guest's own `str r0,[r10]` (not the HLE) wrote the Result 0 sentinel.
        runner = result['runner']
        assert runner is not None
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(WORK, 4)))[0], 0)
        # 5) bounded stop on the real SVC 0x7F after the store, no extra guest step
        self.assertEqual(report['execution']['stop_category'], 'svc_unhandled')
        self.assertEqual(report['execution']['stop_detail']['svc_immediate'], 0x7F)
        self.assertEqual(report['execution']['stop_detail']['pc'], RECALL_CALLER + 4)
        threading = report['threading']
        self.assertEqual(threading['current_thread_id'], threading['primary_thread_id'])
        self.assertIn('apt-unlocked-contended-reacquire', result['stdout'] + json.dumps(report))
        json.dumps(report)

    def test_default_off_and_old_combined_profile_never_take_the_reacquire(self):
        # (a) Default-off: the accepted combined-release flags do not enable the new
        # route; the CLI refuses the inconsistent stack up front (exit 2, no report).
        result = self.run_positive_with_profile('none')
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertIn('--mutex-waits', result['stderr'])
        self.assertIn('--mutex-waits apt-unlocked-and-contended', result['stderr'])
        self.assertIsNone(result['report'])
        # (b) The old combined profile still owns ONLY first-Acquire + deferred wait:
        # the real reacquire SVC fails closed before any model/CPU write and the
        # new operation report stays absent.
        result = self.run_positive_with_profile('apt-unlocked-and-contended')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        self.assertIsNotNone(report)
        self.assertIsNone(report.get('apt_mutex_reacquire'))
        stop = report['execution']
        self.assertEqual(stop['stop_category'], 'apt_mutex_failclosed')
        self.assertEqual(stop['stop_detail']['reason'], 'mutex_not_first_unlocked_acquire')
        self.assertEqual(stop['stop_detail']['pc'], REACQUIRE_TRAP)
        live = report['apt_mutex']['live_ownership']
        self.assertIsNone(live['owner_tid'])
        self.assertEqual((live['mutex']['recursion'], live['mutex']['priority']), (0, 63))

    def run_positive_with_profile(self, profile):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                         data=(DATA, 1, 0x1000), bss=0x60,
                                         kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
            exh[0x20E], exh[0x20F] = 0x34, 0x30
            struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
            (root / 'code').write_bytes(generated_body())
            (root / 'exheader').write_bytes(bytes(exh))
            (root / 'crs').write_bytes(make_crs(
                [(TEXT, 0x1000, 0), (RODATA, 0x40, 1), (DATA, 0x1060, 2)], bss_size=0x60))
            flags = list(BASE_FLAGS)
            flags[flags.index('--mutex-waits') + 1] = profile
            out, err = io.StringIO(), io.StringIO()
            captured = {}
            class Capturing(PreseedRunner):
                def setup(self):
                    super().setup()
                    captured['runner'] = self
            args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
            with (mock.patch.object(code_boot, 'Runner', Capturing),
                  contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
                code = code_boot.main(args)
            report_path = root / 'out/report.json'
            return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
                    'report': json.loads(report_path.read_text()) if report_path.is_file() else None,
                    'runner': captured.get('runner')}


if __name__ == '__main__':
    unittest.main()
