"""Real-Kernel/ThreadManager/Unicorn Runner integration for the opt-in Glance transaction.

The synthetic guest program (test bytes, NOT original MHXX code) is:

    ARM entry  -> BX to a Thumb caller -> BLX to an ARM helper
    ARM helper -> writes request/table into the CURRENT TLS, SVC 0x32, BX LR
    Thumb caller (after the ARM return) -> native LDR of Result/signal/
                  actualsize/null-handle/dynamic target, then a SENTINEL guest
                  store (0x5A to bss) and SVC 0x7F (stop)

The sentinel store proves whether the ORIGINAL guest was allowed to keep
executing after the transaction: a post-commit observation failure must stop
the run before it, so the sentinel byte stays 0.

So the transaction is proven end-to-end: real SVC trap -> prepared typed plan ->
three-stage commit + readbacks -> CPU transport return -> the ORIGINAL guest
continues and consumes the reply. No original game is run.
"""
# ruff: noqa: B023 -- fault closures are bound to the loop iteration and used synchronously
import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import apt_glance_3ds as model
import apt_glance_boot as boot
import apt_glance_runner as runner_mod
import apt_init_3ds
import code_boot
import cro
import kernel_3ds as k3
import resource_3ds
from test_apt_lock import apt_session
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER
from unicorn.arm_const import (
    UC_ARM_REG_CPSR,
    UC_ARM_REG_PC,
    UC_ARM_REG_R1,
    UC_ARM_REG_R4,
)

TEXT_BASE = 0x100000
HELPER = 0x100080
THUMB = 0x100100
POOL = 0x1000C0
TARGET = 0x2E6000
SENTINEL = 0x5A5A5A5A
SENTINEL_ADDR = 0x2E7000        # bss byte the post-reply store writes (guest sentinel)
SENTINEL_VALUE = 0x5A
BODY_SIZE = 0x1E8000
TRAP_PC = HELPER + 0x34          # the ARM `svc #0x32`
RETURN_PC = TRAP_PC + 4          # ARM `bx lr`
THUMB_CONTINUATION = THUMB + 2   # first Thumb LDR after BLX return
THUMB_SENTINEL_STORE = THUMB + 0x10  # `str r0,[r3]` copying 0x5A to SENTINEL_ADDR
THUMB_STOP = THUMB + 0x14        # final `svc #0x7f`

ARM_ENTRY = [0xE59F5008, 0xE59F3008, 0xE12FFF13]  # ldr r5,[pc,#8]; ldr r3,[pc,#8]; bx r3
HELPER_WORDS = [0xEE1D4F70, 0xE2844080, 0xE59F5030, 0xE5845000,
                0xE59F502C, 0xE5845004, 0xE59F5028, 0xE5845008,
                0xE59F5024, 0xE5845100, 0xE59F5020, 0xE5845104,
                0xE59F001C, 0xEF000032, 0xE12FFF1E]
THUMB_WORDS = [0x47A8, 0x6821, 0x68A2, 0x68E3, 0x69A5, 0x6A26, 0x6837,
               0x205A, 0x4B01, 0x6018, 0xDF7F]
SENTINEL_LITERAL = THUMB + 0x18  # `ldr r3,[pc,#4]` reads SENTINEL_ADDR here
LDR_R1_R4 = bytes.fromhex('2168')  # Thumb `ldr r1,[r4]` used by observer witness tests


def build_exheader() -> bytes:
    exh = bytearray(make_exheader(text=(0x100000, 0x1E4, 0x1E4000),
                                  rodata=(0x2E4000, 1, 0x40), data=(0x2E5000, 2, 0x2000),
                                  kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x30, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    return bytes(exh)


def build_crs() -> bytes:
    return make_crs([(0x100000, 0x1E4000, 0), (0x2E4000, 0x40, 1),
                     (0x2E5000, 0x2000 + 0x60, 2)], bss_size=0x60)


def build_body(session_handle: int, *, header: int = model.REQUEST_WORDS[0],
               descriptor: int = model.STATIC_DESCRIPTOR, target: int = TARGET) -> bytes:
    body = bytearray(BODY_SIZE)
    for i, word in enumerate(ARM_ENTRY):
        struct.pack_into('<I', body, i * 4, word)
    struct.pack_into('<II', body, 0x10, HELPER, THUMB | 1)
    for i, word in enumerate(HELPER_WORDS):
        struct.pack_into('<I', body, HELPER - TEXT_BASE + i * 4, word)
    pool = [header, model.REQUEST_WORDS[1], model.REQUEST_WORDS[2],
            descriptor, target, session_handle]
    for i, word in enumerate(pool):
        struct.pack_into('<I', body, POOL - TEXT_BASE + i * 4, word)
    for i, half in enumerate(THUMB_WORDS):
        struct.pack_into('<H', body, THUMB - TEXT_BASE + i * 2, half)
    struct.pack_into('<I', body, SENTINEL_LITERAL - TEXT_BASE, SENTINEL_ADDR)
    struct.pack_into('<I', body, TARGET - TEXT_BASE, SENTINEL)
    return bytes(body)


def make_kernel(policy: str = 'glance-wakeup'):
    exh = build_exheader()
    process = k3.ProcessState.from_exheader(exh)
    kernel = k3.Kernel3DS('minimal-srv-connect', process_state=process,
                          thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
                          srv_protocol='app-notifications', service_handles='apt-a',
                          apt_lock='get-lock-attr0', sync_objects='mutex-create-unlocked',
                          mutex_waits='apt-unlocked', threading='create-preempt-core0',
                          apt_init='application-first', apt_parameters=policy,
                          resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'))
    kernel.allocate_main_thread([])
    backend_obj = kernel.service_registry['APT:A'].transport.server_backend
    assert isinstance(backend_obj, k3.APTServerService)
    slot = backend_obj.application
    assert slot is not None and kernel.process_state is not None and kernel.handles is not None
    assert kernel.process_state.program_id is not None
    slot.initialize(0x300, 0, kernel.process_state.program_id)
    assert kernel.process_identity is not None
    for event in (slot.notification_event, slot.parameter_event):
        ref = apt_init_3ds.ServiceEventRef(event, kernel.process_identity.pid, 0, 0)
        kernel.handles.allocate('ServiceEventRef', 0, 0, session=ref)
        event.guest_refs += 1
    return kernel, exh, process


def make_runner(policy: str = 'glance-wakeup', *, body_kwargs: dict | None = None):
    kernel, exh, process = make_kernel(policy)
    session = apt_session(kernel)
    body = build_body(session.handle, **(body_kwargs or {}))
    layout = code_boot.build_layout(bytes(BODY_SIZE), code_boot.parse_exheader(exh),
                                    cro.parse_cro('/fixture.crs', build_crs()), None, process)
    runner = code_boot.Runner(layout, body, 2000, 128, 128, kernel)
    return kernel, runner, session


def backend(kernel) -> k3.APTServerService:
    value = kernel.service_registry['APT:A'].transport.server_backend
    assert isinstance(value, k3.APTServerService)
    return value


def session_counters(kernel, session) -> list[int]:
    service = backend(kernel)
    return [session.requests_seen, service.requests_received, service.replies_sent,
            service.refused_requests, session.replies_sent,
            session.server_session.requests_serviced,
            kernel.sync_requests_answered, kernel.sync_requests_refused]


class GlanceRunnerTests(unittest.TestCase):
    def test_native_svc_commit_bx_lr_ldr_and_null_handle(self):
        kernel, runner, session = make_runner()
        ts = kernel.thread_state
        assert ts is not None and kernel.thread_manager is not None and kernel.handles is not None
        handles_before = (kernel.handles.created, kernel.handles.open_count,
                          kernel.handles._next_handle, dict(kernel.handles.objects))
        slot = backend(kernel).application
        assert slot is not None
        pending_before = slot.pending
        assert isinstance(pending_before, dict)
        pending_snapshot = dict(pending_before)
        events_before = [(e.name, e.signaled, e.guest_refs, e.destroyed)
                         for e in (slot.notification_event, slot.parameter_event)]
        counters_before = [session.requests_seen, backend(kernel).requests_received,
                           backend(kernel).replies_sent, backend(kernel).refused_requests,
                           session.replies_sent, session.server_session.requests_serviced,
                           kernel.sync_requests_answered, kernel.sync_requests_refused]
        run = runner.run()
        self.assertEqual(run['stop_category'], 'svc_unhandled')
        self.assertEqual(run['pc_at_stop'], THUMB_STOP)
        self.assertLessEqual(runner.count, runner.max_instructions)
        self.assertEqual(run['budget'], 2000)
        self.assertEqual(run['instruction_count'], runner.count)
        profile = run['apt_glance']
        self.assertIsNotNone(profile)
        self.assertEqual(len(profile['transactions']), 1)
        record = profile['transactions'][0]
        tx = record['apt_glance']
        self.assertTrue(tx['ok'], tx)
        self.assertIs(tx['committed'], True)
        self.assertIs(tx['reply_sent'], True)
        self.assertFalse(tx['reply_visibility_unknown'])
        self.assertTrue(all(tx['checks'].values()))
        self.assertIsNone(tx['observation_error'])
        self.assertTrue(tx['profile_recorded'])
        # EXACT wire reply actually present in guest memory.
        self.assertEqual(struct.unpack('<9I', bytes(runner.uc.mem_read(ts.slot_base + 0x80, 36))),
                         (0xE0104, 0, 0, 1, 0, 0x10, 0, 0x04000002, TARGET))
        self.assertEqual(bytes(runner.uc.mem_read(TARGET, model.SIZE)), bytes(model.SIZE))
        self.assertNotEqual(SENTINEL, 0)
        # The ORIGINAL guest really continued past the reply: sentinel store ran.
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([SENTINEL_VALUE]))
        self.assertGreater(run['pc_at_stop'], THUMB_SENTINEL_STORE)
        self.assertEqual(int.from_bytes(
            bytes.fromhex(tx['profile']['static_table']['bytes_hex'])[4:8], 'little'), TARGET)
        self.assertEqual(tx['profile']['reply']['actual_size'], 0)
        self.assertEqual(tx['profile']['static_payload']['size'], 4096)
        self.assertEqual(tx['profile']['static_payload']['actual_size'], 0)
        self.assertEqual(tx['profile']['static_payload']['written_sha256'],
                         tx['profile']['static_payload']['expected_sha256'])
        # CPU: transport Result R0=0 and PC=trap+4, every other full-arch word same.
        pre_cpu, post_cpu = tx['profile']['pre']['cpu'], tx['profile']['post']['cpu']
        self.assertEqual(pre_cpu['gpr']['r0'], session.handle)
        self.assertEqual(pre_cpu['gpr']['pc'], TRAP_PC)
        self.assertEqual(post_cpu['gpr']['r0'], 0)
        self.assertEqual(post_cpu['gpr']['pc'], RETURN_PC)
        for key in ('spsr', 'cpacr', 'fpsid', 'fpscr', 'fpexc', 'tpidruro', 'tpidrurw', 'd0_d15'):
            self.assertEqual(pre_cpu[key], post_cpu[key], key)
        for name, value in pre_cpu['gpr'].items():
            if name not in ('r0', 'pc'):
                self.assertEqual(post_cpu['gpr'][name], value, name)
        # TLS masks: the 36B reply is kernel-written, the 12B request guest-written.
        self.assertEqual(list(ts.kernel_written[0x80:0xA4]), [1] * 36)
        self.assertEqual(list(ts.initialized[0x80:0x8C]), [1] * 12)
        self.assertEqual(tx['profile']['pre']['guest_mask'], tx['profile']['post']['guest_mask'])
        # null MOVE allocates/closes nothing; pending and events are not consumed.
        self.assertEqual((kernel.handles.created, kernel.handles.open_count,
                          kernel.handles._next_handle), handles_before[:3])
        for handle, obj in handles_before[3].items():
            self.assertIs(kernel.handles.objects[handle], obj)
        self.assertIs(slot.pending, pending_before)
        self.assertEqual(slot.pending, pending_snapshot)
        self.assertEqual([(e.name, e.signaled, e.guest_refs, e.destroyed)
                          for e in (slot.notification_event, slot.parameter_event)],
                         events_before)
        lock = backend(kernel).lock
        assert lock is not None
        self.assertIsNone(lock.holding_owner)
        self.assertEqual(kernel.thread_manager.status[ts.thread_id], 'Running')
        # Per-layer counters: request-seen once, the five completion counters once.
        counters_after = [session.requests_seen, backend(kernel).requests_received,
                          backend(kernel).replies_sent, backend(kernel).refused_requests,
                          session.replies_sent, session.server_session.requests_serviced,
                          kernel.sync_requests_answered, kernel.sync_requests_refused]
        for index in (0, 1, 2, 4, 5, 6):
            self.assertEqual(counters_after[index], counters_before[index] + 1,
                             (index, counters_after, counters_before))
        self.assertEqual(counters_after[3], counters_before[3])  # no refusal charged
        self.assertEqual(counters_after[7], counters_before[7])
        self.assertEqual(record['counters_after'],
                         {name: counters_after[i] for i, name in zip(
                             (1, 2, 4, 5, 6),
                             ('backend_requests', 'backend_replies', 'session_replies',
                              'peer_serviced', 'kernel_answered'), strict=True)})
        # Native continuation + reply consumption, observed from the ORIGINAL hooks.
        native = tx['native_consumption']
        self.assertEqual(native['return_hooks_used'], 2)
        self.assertTrue(native['return_complete'])
        returned = native['return_observation'][0]
        self.assertEqual(returned['state'], 'continued')
        self.assertEqual(returned['pc'], RETURN_PC)
        self.assertEqual(returned['mode'], 'arm')
        self.assertEqual(returned['instruction_size'], 4)
        self.assertEqual(returned['instruction_bytes'], '1eff2fe1')
        self.assertEqual(returned['next_pc'], THUMB_CONTINUATION)
        self.assertEqual(returned['next_mode'], 'thumb')
        self.assertEqual(returned['next_instruction_bytes'], '2168a268')
        self.assertGreater(returned['next_hook_counter'], returned['hook_counter'])
        self.assertTrue(returned['counter_increased'])
        self.assertTrue(native['had_guest_execution'])
        self.assertEqual(native['owner_identity']['slot_base'], hex(ts.slot_base))
        reads = native['reply_read_observations']
        self.assertEqual([int(r['address'], 16) - (ts.slot_base + 0x80) for r in reads],
                         [0, 8, 12, 24, 32])
        self.assertEqual([r['value'] for r in reads],
                         [0xE0104, 0, 1, 0, TARGET])
        self.assertEqual([r['instruction']['destination_register'] for r in reads],
                         ['r1', 'r2', 'r3', 'r5', 'r6'])
        # Actual bytes/size match the REAL engine read, and the decode is a real
        # 16-bit Thumb word LDR (each access is exactly 4 bytes).
        for read in reads:
            self.assertEqual(read['size'], 4)
            self.assertEqual(len(read['bytes']) // 2, read['size'])
            self.assertEqual(read['bytes'],
                             bytes(runner.uc.mem_read(int(read['address'], 16), read['size'])).hex())
            self.assertEqual(read['instruction']['mnemonic'], 'ldr')
            self.assertEqual(read['instruction']['size'], 2)
            self.assertEqual(read['instruction']['operands'][0][0], 'reg')
            self.assertEqual(read['instruction']['operands'][1][0], 'mem')
            self.assertNotEqual(read['instruction']['destination_register'], 'pc')
            self.assertEqual(read['next_pc'], read['pc'] + read['instruction']['size'])
            self.assertGreater(read['next_hook_counter'], read['read_counter'])
            self.assertEqual(read['destination_value'], read['value'])
        self.assertTrue(all(r['state'] == 'completed' and r['ldr_completed'] for r in reads))
        self.assertTrue(native['all_reply_reads_completed'])
        self.assertEqual(native['cap_refusals'], [])
        self.assertEqual(native['identity_violations'], [])
        self.assertEqual(native['owner_thread_id'], ts.thread_id)
        self.assertLess(len(json.dumps(tx)), runner_mod.MAX_RECORD_BYTES)

    def test_default_none_unhandled_buffer_sentinel_unchanged(self):
        kernel, runner, session = make_runner('none')
        ts = kernel.thread_state
        assert ts is not None
        backend_obj = backend(kernel)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['pc_at_stop'], TRAP_PC)
        self.assertEqual(run['stop_detail']['reason'], 'apt_command_unimplemented')
        self.assertIsNone(run['apt_glance'])
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 12)),
                         struct.pack('<3I', *model.REQUEST_WORDS))
        self.assertEqual(int.from_bytes(runner.uc.mem_read(TARGET, 4), 'little'), SENTINEL)
        self.assertEqual(backend_obj.replies_sent, 0)
        self.assertEqual(backend_obj.refused_requests, 1)
        self.assertEqual(session.replies_sent, 0)
        self.assertEqual(kernel.sync_requests_refused, 1)
        self.assertEqual(list(ts.kernel_written[0x80:0x8C]), [0] * 12)

    def test_rollback_stops_guest_and_restores_real_buffers(self):
        kernel, runner, _session = make_runner()
        ts = kernel.thread_state
        assert ts is not None
        def checkpoint(name):
            if name == 'payload_written':
                raise RuntimeError('injected payload checkpoint')
        with mock.patch.object(boot, '_checkpoint', side_effect=checkpoint):
            run = runner.run()
        self.assertEqual(run['stop_category'], 'apt_glance_rolled_back')
        self.assertEqual(run['pc_at_stop'], TRAP_PC)  # guest never resumed
        self.assertIs(run['stop_detail']['committed'], False)
        self.assertIs(run['stop_detail']['reply_sent'], False)
        self.assertFalse(run['stop_detail']['reply_visibility_unknown'])
        self.assertIs(run['stop_detail']['restoration_confirmed'], True)
        self.assertIs(run['stop_detail']['terminal'], True)
        guard = run['stop_detail']['exclusive_guard']
        self.assertEqual(guard['reason'], boot.GUARD_REASON)
        self.assertIs(guard['trusted'], False)
        self.assertEqual(run['apt_glance']['transactions'], [])
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 12)),
                         struct.pack('<3I', *model.REQUEST_WORDS))
        self.assertEqual(int.from_bytes(runner.uc.mem_read(TARGET, 4), 'little'), SENTINEL)
        self.assertEqual(bytes(runner.uc.mem_read(TARGET, model.SIZE)), bytes([SENTINEL & 0xFF,
                         (SENTINEL >> 8) & 0xFF, (SENTINEL >> 16) & 0xFF,
                         (SENTINEL >> 24) & 0xFF]) + bytes(model.SIZE - 4))
        self.assertEqual(list(ts.kernel_written[0x80:0xA4]), [0] * 36)

    def test_unrecoverable_rollback_reports_unknown_and_stops(self):
        _kernel, runner, _session = make_runner()

        def checkpoint(name):
            if name == 'metadata_ready':
                real = runner.uc.mem_write
                def refuse_target(address, data):
                    if address == TARGET:
                        raise RuntimeError('target cannot restore')
                    return real(address, data)
                runner.uc.mem_write = refuse_target
                raise RuntimeError('injected metadata fault')
        with mock.patch.object(boot, '_checkpoint', side_effect=checkpoint):
            run = runner.run()
        self.assertEqual(run['stop_category'], 'apt_glance_rollback_failed')
        self.assertEqual(run['pc_at_stop'], TRAP_PC)
        self.assertIsNone(run['stop_detail']['committed'])
        self.assertIsNone(run['stop_detail']['reply_sent'])
        self.assertTrue(run['stop_detail']['reply_visibility_unknown'])
        self.assertIs(run['stop_detail']['restoration_confirmed'], False)
        self.assertIs(run['stop_detail']['terminal'], True)
        self.assertIs(run['stop_detail']['exclusive_guard']['trusted'], False)

    def _assert_committed_counters(self, kernel, session, before):
        after = session_counters(kernel, session)
        for index in (0, 1, 2, 4, 5, 6):
            self.assertEqual(after[index], before[index] + 1, (index, before, after))
        self.assertEqual(after[3], before[3])
        self.assertEqual(after[7], before[7])

    def _postcommit_evidence(self, kernel, runner, run, expected_guest_resumed, phase):
        ts = kernel.thread_state
        assert ts is not None
        detail = run['stop_detail']
        self.assertEqual(run['stop_category'], 'apt_glance_postcommit_observation_failed')
        self.assertEqual(detail['reason'], 'apt_glance_postcommit_observation_failed')
        self.assertEqual(detail['phase'], phase)
        self.assertIs(detail['committed'], True)
        self.assertIs(detail['transaction_committed'], True)
        self.assertIs(detail['reply_sent'], True)
        self.assertIs(detail['guest_resumed'], expected_guest_resumed)
        self.assertIs(detail['terminal'], True)
        self.assertEqual(detail['reply_memory_hex'],
                         struct.pack('<9I', 0xE0104, 0, 0, 1, 0, 0x10, 0, 0x04000002, TARGET).hex())
        self.assertEqual(struct.unpack('<9I', bytes(runner.uc.mem_read(ts.slot_base + 0x80, 36))),
                         (0xE0104, 0, 0, 1, 0, 0x10, 0, 0x04000002, TARGET))
        # The guest did not reach the post-reply sentinel store, and the run really
        # stopped at the hook where the observation failed (no silent continuation).
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([0]))
        self.assertLess(run['pc_at_stop'], THUMB_SENTINEL_STORE)
        return detail

    def test_postcommit_observation_faults_really_stop_with_committed_true(self):
        cases = ('_profile', '_append', 'on_read', 'on_code',
                 'thread_replaced', 'wrong_tpidruro')
        for case in cases:
            with self.subTest(case=case):
                kernel, runner, session = make_runner()
                counters_before = session_counters(kernel, session)
                slot = backend(kernel).application
                assert slot is not None
                pending_before = slot.pending
                events_before = [(e.name, e.signaled, e.guest_refs, e.destroyed)
                                 for e in (slot.notification_event, slot.parameter_event)]
                patcher = None
                expected_guest_resumed = True
                if case == '_profile':
                    patcher = mock.patch.object(runner_mod, '_profile',
                                                side_effect=RuntimeError('injected _profile'))
                    expected_guest_resumed = False
                elif case == '_append':
                    patcher = mock.patch.object(runner_mod, '_append',
                                                side_effect=RuntimeError('injected _append'))
                    expected_guest_resumed = False
                elif case == 'on_read':
                    patcher = mock.patch.object(runner_mod.NativeObserver, 'on_read',
                                                side_effect=RuntimeError('injected on_read'))
                elif case == 'on_code':
                    real_code = runner_mod.NativeObserver.on_code
                    seen: list[int] = []
                    def faulty_code(self, active_runner, active_uc, pc):
                        seen.append(pc)
                        result = real_code(self, active_runner, active_uc, pc)
                        if len(seen) >= 2:
                            raise RuntimeError('injected on_code')
                        return result
                    patcher = mock.patch.object(runner_mod.NativeObserver, 'on_code',
                                                new=faulty_code)
                elif case == 'thread_replaced':
                    real_answer = runner_mod.answer_glance
                    def replaced(runner_, uc_, pc_, raw_, mode_, size_, rec_, answer_, session_):
                        result = real_answer(runner_, uc_, pc_, raw_, mode_, size_, rec_, answer_, session_)
                        manager = kernel.thread_manager
                        assert manager is not None and kernel.thread_state is not None
                        replacement = k3.ThreadState(kernel.thread_state.slot_base,
                                                     kernel.thread_state.thread_id, 1)
                        manager.threads[kernel.thread_state.thread_id] = replacement
                        return result
                    patcher = mock.patch.object(runner_mod, 'answer_glance', new=replaced)
                    expected_guest_resumed = False
                else:
                    real_answer = runner_mod.answer_glance
                    def wrong_tls(runner_, uc_, pc_, raw_, mode_, size_, rec_, answer_, session_):
                        result = real_answer(runner_, uc_, pc_, raw_, mode_, size_, rec_, answer_, session_)
                        assert kernel.thread_state is not None
                        uc_.cpr_write(15, 0, 13, 0, 3, 0, False,
                                      kernel.thread_state.slot_base + 0x200)
                        return result
                    patcher = mock.patch.object(runner_mod, 'answer_glance', new=wrong_tls)
                    expected_guest_resumed = False
                with patcher:
                    run = runner.run()
                detail = self._postcommit_evidence(kernel, runner, run,
                                                   expected_guest_resumed,
                                                   {'_profile': 'profile', '_append': 'append',
                                                    'on_read': 'on_read', 'on_code': 'on_code',
                                                    'thread_replaced': 'on_code',
                                                    'wrong_tpidruro': 'on_code'}[case])
                # The five completion counters stay +1 each (nothing rolled back).
                self._assert_committed_counters(kernel, session, counters_before)
                self.assertIs(slot.pending, pending_before)
                self.assertEqual([(e.name, e.signaled, e.guest_refs, e.destroyed)
                                  for e in (slot.notification_event, slot.parameter_event)],
                                 events_before)
                assert runner.srv_ipc_request is not None
                tx = runner.srv_ipc_request['apt_glance']
                self.assertIs(tx['committed'], True)
                self.assertIs(tx['reply_sent'], True)
                if case == '_profile':
                    self.assertIn('injected _profile', tx['observation_error'])
                    self.assertIsNone(tx['profile'])
                    self.assertEqual(run['apt_glance']['transactions'], [])
                elif case == '_append':
                    self.assertIn('injected _append', tx['observation_error'])
                    self.assertFalse(tx.get('profile_recorded', False))
                    self.assertEqual(run['apt_glance']['transactions'], [])
                else:
                    errors = run['apt_glance']['observer_errors']
                    self.assertEqual(errors[0]['where'], 'on_read' if case == 'on_read' else 'on_code')
                    self.assertIs(errors[0]['committed'], True)
                    native = detail['native_consumption']
                    if case == 'on_read':
                        self.assertGreaterEqual(native['reply_reads'], 0)
                    if case in ('thread_replaced', 'wrong_tpidruro'):
                        self.assertIn('glance_observer_identity_mismatch',
                                      detail['error_reason'])
                        self.assertTrue(native['identity_violations'])
                        reasons = native['identity_violations'][0]['reasons']
                        if case == 'thread_replaced':
                            self.assertIn('owner_thread_object_replaced', reasons)
                        else:
                            self.assertIn('tpidruro_mismatch', reasons)

    def test_malformed_request_and_unknown_command_fail_closed(self):
        cases = (
            ('unknown_command', {'header': 0xF0080}, 'apt_command_unimplemented'),
            ('bad_descriptor', {'descriptor': 0x4000003}, 'unsupported_static_descriptor'),
            ('unmapped_target', {'target': 0x06000000}, 'static_target_not_mapped_guest_rw'),
        )
        for name, kwargs, reason in cases:
            with self.subTest(case=name):
                kernel, runner, session = make_runner(body_kwargs=kwargs)
                ts = kernel.thread_state
                assert ts is not None
                run = runner.run()
                self.assertEqual(run['stop_category'], 'srv_ipc_failclosed', run)
                self.assertEqual(run['pc_at_stop'], TRAP_PC)
                self.assertEqual(run['stop_detail']['reason'], reason)
                self.assertEqual(run['apt_glance']['transactions'], [])
                self.assertEqual(int.from_bytes(runner.uc.mem_read(TARGET, 4), 'little'), SENTINEL)
                self.assertEqual(session.replies_sent, 0)
                self.assertEqual(backend(kernel).replies_sent, 0)
                self.assertEqual(list(ts.kernel_written[0x80:0xA4]), [0] * 36)
        # DSP/object/nonempty pending variants refuse without a reply or Result.
        for key, value in (('signal', 8), ('object', 'event'), ('buffer', b'x')):
            with self.subTest(pending=key):
                kernel, runner, session = make_runner()
                slot = backend(kernel).application
                assert slot is not None
                original = slot.pending
                assert isinstance(original, dict)
                expected_pending = {**original, key: value}
                slot.pending = expected_pending
                run = runner.run()
                self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
                self.assertEqual(run['stop_detail']['reason'], 'unsupported_pending_parameter')
                self.assertEqual(run['apt_glance']['transactions'], [])
                self.assertEqual(backend(kernel).replies_sent, 0)
                self.assertEqual(slot.pending, expected_pending)  # not consumed

    def _reset_owner(self, kernel, runner) -> None:
        """Restore the ONE real owner thread/manager/engine binding after a sub-case."""
        plan = runner.glance_plan
        ts, manager, uc = (plan.thread if plan is not None else kernel.thread_state,
                           kernel.thread_manager, runner.uc)
        assert ts is not None and manager is not None
        for tid in [tid for tid in manager.threads if tid != ts.thread_id]:
            manager.threads.pop(tid)
            manager.status.pop(tid, None)
        manager.threads[ts.thread_id] = ts
        manager.status[ts.thread_id] = 'Running'
        manager.current_id = ts.thread_id
        kernel.thread_state = ts
        uc.cpr_write(15, 0, 13, 0, 3, 0, False, ts.slot_base)
        uc.reg_write(UC_ARM_REG_PC, ts.slot_base + 0x80)  # writing an even PC clears T
        uc.reg_write(UC_ARM_REG_CPSR, uc.reg_read(UC_ARM_REG_CPSR) | 0x20)

    def _fresh_observer(self, kernel, runner):
        plan = runner.glance_plan
        assert plan is not None
        return runner_mod.NativeObserver(kernel, plan, TRAP_PC, runner.uc, runner.count)

    def _pending_read(self, kernel, runner, observer, *, write=LDR_R1_R4,
                      size=4, address_offset=0, mode='thumb'):
        """Create one pending witness on the REAL engine at a scratch text PC."""
        ts = kernel.thread_state
        assert ts is not None
        uc = runner.uc
        pc = 0x1E3F00
        uc.mem_write(pc, write)
        uc.reg_write(UC_ARM_REG_PC, pc)  # writing an even PC clears CPSR.T
        cpsr = uc.reg_read(UC_ARM_REG_CPSR)
        uc.reg_write(UC_ARM_REG_CPSR, (cpsr | 0x20) if mode == 'thumb' else (cpsr & ~0x20))
        uc.reg_write(UC_ARM_REG_R4, ts.slot_base + 0x80)
        runner.count += 1
        observer.on_read(runner, uc, ts.slot_base + 0x80 + address_offset, size)
        return pc

    def test_observer_strong_identity_and_sequence_witnesses(self):
        kernel, runner, _session = make_runner()
        run = runner.run()
        self.assertEqual(run['stop_category'], 'svc_unhandled')
        runner.stopped = False  # exercise the observer directly on the real engine
        uc = runner.uc
        ts, manager = kernel.thread_state, kernel.thread_manager
        assert ts is not None and manager is not None
        # (a) A genuinely OTHER owner thread with the same PC/value must not close
        # the pending witness of our transaction.
        observer = self._fresh_observer(kernel, runner)
        pc = self._pending_read(kernel, runner, observer)
        self.assertEqual(len(observer.pending_reads), 1)
        second = k3.ThreadState(ts.page_start + 0x200, thread_id=99, slot_index=1)
        manager.threads[99] = second
        manager.status[99] = 'Running'
        manager.current_id = 99
        kernel.thread_state = second
        uc.cpr_write(15, 0, 13, 0, 3, 0, False, second.slot_base)
        uc.reg_write(UC_ARM_REG_PC, pc + 2)
        uc.reg_write(UC_ARM_REG_R1, 0xE0104)
        runner.count += 1
        observer.on_code(runner, uc, pc + 2)  # other owner: returns, closes nothing
        self.assertEqual(observer.pending_reads[0]['state'], 'pending')
        self.assertEqual(observer.violations, [])
        # Back on the real owner the SAME pending closes only now, with a fresh
        # next-hook readback and the destination value.
        self._reset_owner(kernel, runner)
        runner.count += 1
        observer.on_code(runner, uc, pc + 2)
        self.assertEqual(observer.pending_reads, [])
        read = observer.reads[0]
        self.assertEqual(read['state'], 'completed')
        self.assertTrue(read['ldr_completed'])
        self.assertEqual(read['destination_register'], 'r1')
        self.assertEqual(read['destination_value'], read['value'])
        # (b) Non-sequential next PC is incomplete, never completed.
        self._reset_owner(kernel, runner)
        observer = self._fresh_observer(kernel, runner)
        pc = self._pending_read(kernel, runner, observer)
        runner.count += 1
        observer.on_code(runner, uc, pc + 4)
        self.assertEqual(observer.reads[0]['state'], 'incomplete')
        self.assertEqual(observer.reads[0]['incomplete_reason'], 'non_sequential_pc')
        self.assertFalse(observer.reads[0].get('ldr_completed', False))
        # (c) Different mode is incomplete even at the expected PC.
        self._reset_owner(kernel, runner)
        observer = self._fresh_observer(kernel, runner)
        pc = self._pending_read(kernel, runner, observer)
        uc.reg_write(UC_ARM_REG_CPSR, uc.reg_read(UC_ARM_REG_CPSR) & ~0x20)
        runner.count += 1
        observer.on_code(runner, uc, pc + 2)
        self.assertEqual(observer.reads[0]['state'], 'incomplete')
        self.assertEqual(observer.reads[0]['incomplete_reason'], 'mode_changed')
        uc.reg_write(UC_ARM_REG_CPSR, uc.reg_read(UC_ARM_REG_CPSR) | 0x20)
        # (d) Unsupported forms with a coincidentally equal register are never
        # completed: byte LDR, multi-register LDM, and `ldr pc,[r4]`.
        self._reset_owner(kernel, runner)
        for name, write, size, reason in (
                ('ldrb', bytes.fromhex('2178'), 1, 'non_word_access'),
                ('ldm', bytes.fromhex('02c8'), 4, 'unsupported_mnemonic'),
                ('ldr_pc', bytes.fromhex('00f094e5'), 4, 'pc_destination')):
            with self.subTest(form=name):
                self._reset_owner(kernel, runner)
                observer = self._fresh_observer(kernel, runner)
                uc.reg_write(UC_ARM_REG_R1, 0xE0104)  # same value in a register
                self._pending_read(kernel, runner, observer, write=write, size=size,
                                   mode='arm' if name == 'ldr_pc' else 'thumb')
                record = observer.reads[-1]
                self.assertEqual(record['state'], 'incomplete')
                self.assertEqual(record['incomplete_reason'], reason)
                self.assertFalse(record.get('ldr_completed', False))
                self.assertEqual(observer.pending_reads, [])
        # (e) A witness with no next hook is strictly incomplete at run end.
        self._reset_owner(kernel, runner)
        observer = self._fresh_observer(kernel, runner)
        self._pending_read(kernel, runner, observer)
        observer.finish()
        self.assertEqual(observer.reads[0]['state'], 'incomplete')
        self.assertEqual(observer.reads[0]['incomplete_reason'],
                         'no_next_same_owner_hook_before_run_end')
        self.assertFalse(observer.reads[0].get('ldr_completed', False))
        self.assertTrue(observer.as_record()['read_only'])
        serialized = json.dumps(observer.as_record())
        self.assertNotIn('object at 0x', serialized)   # only primitives are serialized
        self.assertNotIn('<kernel_3ds', serialized)    # never the bound engine/thread objects

    def test_report_and_observer_caps_are_bounded_explicit_and_honest(self):
        fake = SimpleNamespace(apt_glance_calls=[], apt_glance_refusals=[],
                               glance_observer=None, glance_observers=[])
        for index in range(runner_mod.MAX_RECORDS):
            self.assertTrue(runner_mod._append(fake, {'apt_glance': {'committed': True, 'index': index}}))
        with self.assertRaises(runner_mod.ObserverError) as capacity:
            runner_mod._append(fake, {'apt_glance': {'committed': True, 'index': 99}})
        self.assertEqual(capacity.exception.reason, 'glance_profile_capacity')
        self.assertEqual(len(fake.apt_glance_calls), runner_mod.MAX_RECORDS)  # no eviction
        oversized = SimpleNamespace(apt_glance_calls=[], apt_glance_refusals=[],
                                    glance_observer=None, glance_observers=[])
        with self.assertRaises(runner_mod.ObserverError) as too_large:
            runner_mod._append(oversized, {'apt_glance': {'blob': 'x' * 70000}})
        self.assertEqual(too_large.exception.reason, 'glance_profile_record_too_large')
        with self.assertRaises(runner_mod.ObserverError) as unserializable:
            runner_mod._append(oversized, {'apt_glance': {'bad': {1, 2}}})
        self.assertEqual(unserializable.exception.reason, 'glance_profile_not_serializable')
        # A REAL successful run, then the observer caps must be bounded: one cap
        # entry per reason, never an unbounded refusal list, and an honest finish.
        kernel, runner, _session = make_runner()
        run = runner.run()
        reported = json.dumps(run['apt_glance'])
        observer = runner.glance_observer
        assert observer is not None
        self.assertEqual(len(observer.reads), 5)
        runner.stopped = False
        self._reset_owner(kernel, runner)
        observer.return_complete = False
        observer.return_hooks = runner_mod.MAX_RETURN_HOOKS
        with self.assertRaises(runner_mod.ObserverError) as return_cap:
            observer.on_code(runner, runner.uc, RETURN_PC)
        self.assertEqual(return_cap.exception.reason, 'glance_return_hook_cap')
        self.assertEqual(len(observer.cap_refusals), 1)
        pc = self._pending_read(kernel, runner, observer)
        owner = kernel.thread_state
        assert owner is not None
        reply = owner.slot_base + 0x80
        while len(observer.reads) < runner_mod.MAX_REPLY_READS:
            runner.count += 1
            runner.uc.reg_write(UC_ARM_REG_PC, pc)
            observer.on_read(runner, runner.uc, reply, 4)
        self.assertEqual(len(observer.reads), runner_mod.MAX_REPLY_READS)
        with self.assertRaises(runner_mod.ObserverError) as read_cap:
            observer.on_read(runner, runner.uc, reply, 4)
        self.assertEqual(read_cap.exception.reason, 'glance_reply_read_cap')
        self.assertEqual(len(observer.cap_refusals), 2)
        with self.assertRaises(runner_mod.ObserverError):
            observer.on_read(runner, runner.uc, reply, 4)
        self.assertEqual(len(observer.cap_refusals), 2)  # never grows per access
        observer.finish()
        tail = observer.reads[5:]
        self.assertTrue(tail)
        self.assertTrue(all(record['state'] == 'incomplete' for record in tail))
        self.assertEqual(json.dumps(run['apt_glance']), reported)  # report unchanged after run

    def test_cli_dependency_gate_and_default_off(self):
        good = SimpleNamespace(apt_parameters='glance-wakeup', kernel='minimal-srv-connect',
                               process_context='ctr-exheader', thread_context='kernel-tls',
                               fp_context='kernel-enabled-vfp', srv_protocol='app-notifications',
                               service_handles='apt-a', apt_lock='get-lock-attr0',
                               mutex_waits='apt-unlocked', apt_init='application-first',
                               threading='create-preempt-core0', system_profile='old3ds-exheader',
                               resource_limits='application-commit')
        self.assertIsNone(runner_mod.check_cli(good))
        self.assertIsNone(runner_mod.check_cli(SimpleNamespace(apt_parameters='none')))
        for field, value, expected in (('apt_lock', 'none', '--apt-lock get-lock-attr0'),
                                       ('threading', 'none', '--threading <real ThreadManager policy>'),
                                       ('service_handles', 'none',
                                        '--service-handles apt-capable profile')):
            with self.subTest(field=field):
                args = SimpleNamespace(**vars(good))
                setattr(args, field, value)
                message = runner_mod.check_cli(args)
                assert message is not None
                self.assertIn(expected, message)
                self.assertIn('will not enable another flag implicitly', message)
                if field == 'service_handles':
                    # The explicit fs:USER superset is now listed as APT-capable;
                    # the old two-profile names stay listed too.
                    self.assertIn('apt-a-and-ndm-u-and-fs-user', message)
                    self.assertIn('apt-a-and-ndm-u', message)
        with self.assertRaisesRegex(ValueError, 'apt-parameters glance-wakeup requires'):
            k3.Kernel3DS('minimal-srv-connect', apt_parameters='glance-wakeup')
        # REAL CLI: a wrong dependency is a tool error (exit 2), never a silent
        # default switch.
        _kernel, exh, _process = make_kernel()
        body = build_body(4)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for name, data in (('code', body), ('exheader', exh), ('crs', build_crs())):
                (root / name).write_bytes(data)
            base = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                    '--crs', str(root / 'crs'), '--out', str(root / 'out'),
                    '--max-instructions', '2000', '--cpu', 'arm11mpcore',
                    '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                    '--thread-context', 'kernel-tls', '--fp-context', 'kernel-enabled-vfp',
                    '--system-profile', 'old3ds-exheader',
                    '--resource-limits', 'application-commit',
                    '--threading', 'create-preempt-core0',
                    '--srv-protocol', 'app-notifications',
                    '--service-handles', 'apt-a', '--apt-lock', 'get-lock-attr0',
                    '--sync-objects', 'mutex-create-unlocked',
                    '--mutex-waits', 'apt-unlocked', '--apt-init', 'application-first']
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                exit_code = code_boot.main(base + ['--apt-parameters', 'glance-wakeup',
                                                   '--fp-context', 'none'])
            self.assertEqual(exit_code, code_boot.EXIT_TOOL_ERROR)
            self.assertIn('--apt-parameters glance-wakeup requires', stderr.getvalue())
            # Default off: the same real CLI run has no Glance record at all.
            stderr = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(stderr):
                exit_code = code_boot.main(base + ['--apt-parameters', 'none'])
            self.assertEqual(exit_code, code_boot.EXIT_EXPECTED_STOP)
            report = json.loads((root / 'out/report.json').read_text())
            self.assertIsNone(report.get('apt_glance'))
            self.assertEqual(report['execution']['stop_category'], 'srv_ipc_failclosed')


if __name__ == '__main__':
    unittest.main()
