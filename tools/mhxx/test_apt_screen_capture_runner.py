"""Real-Unicorn deferred APT:A command 0x55 transaction (SetScreenCapturePostPermission).

The synthetic guest (test bytes, NOT original MHXX code) reproduces the REAL
caller data flow of the accepted capture:

    ARM entry -> BX to a Thumb caller -> BLX to an ARM helper
    ARM helper -> MRC TLS base, builds the 8B request at TLS+0x80 (whole-word
                  parameter store + the original byte-0 store), stores the
                  command buffer pointer in the caller's stack frame, SVC 0x32,
                  BX LR
    Thumb caller -> cmp r0,#0 / blt 01db / ldr rx,[sp,#4] / ldr ry,[rx,#4]
                  (the ORIGINAL reply-word read) / adds #0x5A / sentinel store
                  / SVC 0x7F stop

The sentinel store proves the original guest really continued after the reply
and consumed Result 0; nothing about the run is mocked (real Kernel3DS /
ThreadManager / Unicorn Runner / engine read hook). The transaction itself is
deferred: the SVC hook only validates and stops the engine.
"""
from __future__ import annotations

import contextlib
import copy
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcError

import apt_screen_capture_3ds as model
import apt_screen_capture_boot as boot
import apt_screen_capture_record as record_bound
import code_boot
import cro
import kernel_3ds as k3
import resource_3ds
from test_apt_lock import apt_session
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER

TEXT = 0x100000
RODATA = 0x102000
DATA = 0x103000
HELPER = 0x100100
THUMB = 0x100200
LITERALS = 0x100148
SENTINEL_ADDR = 0x103100
SENTINEL_VALUE = 0x5A
BODY_SIZE = 0x4100
TRAP_PC = HELPER + 0x24          # the ARM `svc #0x32`
RETURN_PC = TRAP_PC + 4          # the ARM `bx lr`
CALLER_PC = THUMB + 0x6          # the frozen-LR target: `cmp r0,#0`
STACK_LOAD_PC = CALLER_PC + 4
REPLY_READ_PC = CALLER_PC + 6    # the Thumb `ldr r0,[r0,#4]` reading reply word 1
STOP_PC = THUMB + 0x14           # the final `svc #0x7F`

ARM_ENTRY = [0xE59F5008, 0xE59F3008, 0xE12FFF13]  # ldr r5,=HELPER; ldr r3,=THUMB|1; bx r3
HELPER_WORDS = [0xEE1D4F70, 0xE2844080,          # mrc p15,0,r4,c13,c0,3 ; add r4,#0x80
                0xE59F5038, 0xE5845000,          # ldr r5,=header ; str r5,[r4]
                0xE59F5038, 0xE5845004,          # ldr r5,=parameter ; str r5,[r4,#4] (whole word)
                0xE5C45004,                      # strb r5,[r4,#4]                    (byte 0)
                0xE58D4004,                      # str r4,[sp,#4]                     (caller frame)
                0xE59F0030,                      # ldr r0,=session handle
                0xEF000032, 0xE12FFF1E]          # svc #0x32 ; bx lr
NOP = 0xE1A00000
THUMB_WORDS = [0xB510, 0xB082, 0x47A8,            # push {r4,lr}; sub sp,#8; blx r5
               0x2800, 0xDB01,                    # cmp r0,#0 ; blt caller+8 (skips 2 loads)
               0x9801, 0x6840,                    # ldr r0,[sp,#4] ; ldr r0,[r0,#4]
               0x305A, 0x4B02, 0x6018,            # adds r0,#0x5A ; ldr r3,=sentinel ; str r0,[r3]
               0xDF7F]                            # svc #0x7F (stop)


def build_exheader() -> bytes:
    exh = bytearray(make_exheader(text=(TEXT, 2, 0x2000), rodata=(RODATA, 1, 0x40),
                                 data=(DATA, 1, 0x1000), bss=0x60,
                                 kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x30, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    # The REAL service ACL of this title (APT:A authorized at slot 9), so the srv
    # GetServiceHandle subset is not refused by a synthetic empty ACL.
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    return bytes(exh)


def build_crs() -> bytes:
    return make_crs([(TEXT, 0x2000, 0), (RODATA, 0x40, 1), (DATA, 0x1060, 2)], bss_size=0x60)


def build_body(session_handle: int, *, strb_only: bool = False, parameter: int = 0,
               header: int = model.REQUEST_HEADER,
               stack_load: int = 0x9801, reply_load: int = 0x6840) -> bytes:
    body = bytearray(BODY_SIZE)
    for i, word in enumerate(ARM_ENTRY):
        struct.pack_into('<I', body, i * 4, word)
    struct.pack_into('<II', body, 0x10, HELPER, THUMB | 1)
    helper = list(HELPER_WORDS)
    if strb_only:
        helper[5] = NOP  # no whole-word parameter store: bytes 1..3 stay guest-unknown
    for i, word in enumerate(helper):
        struct.pack_into('<I', body, HELPER - TEXT + i * 4, word)
    struct.pack_into('<I', body, LITERALS - TEXT, header)
    struct.pack_into('<I', body, LITERALS - TEXT + 8, parameter)
    struct.pack_into('<I', body, LITERALS - TEXT + 0x10, session_handle)
    thumb = list(THUMB_WORDS)
    thumb[5] = stack_load
    thumb[6] = reply_load
    for i, half in enumerate(thumb):
        struct.pack_into('<H', body, THUMB - TEXT + i * 2, half)
    struct.pack_into('<I', body, THUMB - TEXT + 0x1C, SENTINEL_ADDR)
    return bytes(body)


def make_kernel(stored=None):
    exh = build_exheader()
    process = k3.ProcessState.from_exheader(exh)
    kernel = k3.Kernel3DS('minimal-srv-connect', process_state=process,
                          thread_context='kernel-tls', fp_context='kernel-enabled-vfp',
                          threading='create-preempt-core0',
                          srv_protocol='app-notifications', service_handles='apt-a',
                          apt_lock='get-lock-attr0', sync_objects='mutex-create-unlocked',
                          apt_screen_capture='set-zero',
                          resource_limit_state=resource_3ds.ResourceLimit(0, 0x5000000, 'fixture'))
    kernel.allocate_main_thread([])
    backend = kernel.service_registry['APT:A'].transport.server_backend
    assert isinstance(backend, k3.APTServerService)
    backend.screen_capture_post_permission = stored
    return kernel, exh, process


def make_runner(*, strb_only: bool = False, parameter: int = 0, stored=None,
                header: int = model.REQUEST_HEADER, max_instructions: int = 1200,
                stack_load: int = 0x9801, reply_load: int = 0x6840):
    kernel, exh, process = make_kernel(stored)
    session = apt_session(kernel)
    body = build_body(session.handle, strb_only=strb_only, parameter=parameter,
                      header=header, stack_load=stack_load, reply_load=reply_load)
    layout = code_boot.build_layout(bytes(BODY_SIZE), code_boot.parse_exheader(exh),
                                    cro.parse_cro('/fixture.crs', build_crs()), None, process)
    runner = code_boot.Runner(layout, body, max_instructions, 128, 128, kernel)
    return kernel, runner, session


def backend_of(kernel) -> k3.APTServerService:
    value = kernel.service_registry['APT:A'].transport.server_backend
    assert isinstance(value, k3.APTServerService)
    return value


def counters_of(kernel, session) -> tuple:
    service = backend_of(kernel)
    return (session.requests_seen, service.requests_received, service.replies_sent,
            session.replies_sent, session.server_session.requests_serviced,
            kernel.sync_requests_answered, service.screen_capture_commits)


def record_of(run: dict) -> dict:
    section = run['apt_screen_capture']
    assert section is not None
    call, = section['calls']
    return call


def fingerprint(kernel, runner, session) -> dict:
    ts = kernel.thread_state
    backend = backend_of(kernel)
    manager = kernel.thread_manager
    assert ts is not None and manager is not None and kernel.handles is not None
    return {
        'architecture': (None if runner.uc is None
                         else boot.architecture_snapshot(runner.uc)),
        'module': (backend.screen_capture_post_permission, backend.screen_capture_commits),
        'masks': (bytes(ts.initialized), bytes(ts.kernel_written),
                  copy.deepcopy(ts.kernel_writes)),
        'memory': (bytes(runner.uc.mem_read(ts.slot_base + 0x80, 8))
                   if runner.uc is not None else None),
        'counters': counters_of(kernel, session)[1:],
        'handles': (kernel.handles.created, kernel.handles.closed,
                    kernel.handles.open_count, kernel.handles._next_handle,
                    dict(kernel.handles.objects)),
        'manager': (manager.current_id, dict(manager.status), dict(manager.waits),
                    dict(manager.contexts)),
        'calls': list(getattr(runner, 'apt_screen_capture_calls', ())),
        'bindings': boot.binding_count(runner),
        'exclusive': (manager.exclusive_generation, dict(manager.exclusive)),
    }


def staged_pending(runner):
    """Run to the real SVC 0x32 and stop before the deferred engine transaction."""
    held = {}

    def capture(inner_runner, uc):
        held['runner'] = inner_runner
        return {'ok': False, 'reason': 'injected_deferred_pause',
                'terminal': True, 'guest_resumed': False,
                'transaction_committed': False, 'reply_sent': False}

    with mock.patch.object(boot, 'apply_transition', side_effect=capture):
        run = runner.run()
    pending = getattr(held['runner'], '_pending_screen_capture', None)
    assert pending is not None, run.get('stop_detail')
    return run, pending


class DeferredTransactionTests(unittest.TestCase):
    def test_svc_hook_is_read_only_and_the_transaction_commits_outside_the_engine(self):
        kernel, runner, session = make_runner()
        assert kernel.thread_state is not None and kernel.handles is not None
        ts = kernel.thread_state
        run, pending = staged_pending(runner)
        before = fingerprint(kernel, runner, session)
        # The hook staged a plan and stopped the engine without writing ANY state.
        self.assertEqual(run['stop_category'], 'apt_screen_capture_failclosed')
        self.assertEqual(pending['kind'], model.KIND)
        self.assertIs(pending['plan'].committed, False)
        after_pause = fingerprint(kernel, runner, session)
        self.assertEqual(after_pause['architecture'], pending['plan'].architecture)
        self.assertEqual(after_pause['module'], before['module'])
        self.assertEqual(after_pause['masks'][2], before['masks'][2])
        self.assertEqual(after_pause['memory'], bytes.fromhex('4000550000000000'))
        self.assertEqual(after_pause['calls'], [])
        self.assertEqual(after_pause['bindings'], 0)
        self.assertEqual(after_pause['counters'][1:], before['counters'][1:])
        # Now run the REAL deferred transaction on the same stopped engine.
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertTrue(outcome['ok'], outcome)
        self.assertIs(outcome['transaction_committed'], True)
        self.assertEqual(backend_of(kernel).screen_capture_post_permission, 0)
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 8)),
                         bytes.fromhex('4000550000000000'))
        self.assertEqual(list(ts.kernel_written[0x80:0x88]), [1] * 8)
        self.assertEqual(len(runner.apt_screen_capture_calls), 1)
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([0]))

    def test_native_commit_shared_module_write_and_both_reads(self):
        kernel, runner, session = make_runner()
        assert kernel.thread_state is not None and kernel.thread_manager is not None
        assert kernel.handles is not None
        ts = kernel.thread_state
        backend = backend_of(kernel)
        before = counters_of(kernel, session)
        manager_before = (kernel.thread_manager.current_id,
                          dict(kernel.thread_manager.status),
                          sorted(kernel.thread_manager.waits))
        handles_before = (kernel.handles.created, kernel.handles.open_count,
                          kernel.handles._next_handle, dict(kernel.handles.objects))
        run = runner.run()
        self.assertEqual(run['stop_category'], 'svc_unhandled')
        self.assertEqual(run['pc_at_stop'], STOP_PC)
        call = record_of(run)
        self.assertIs(call['module_field']['before'], None)
        self.assertEqual(call['module_field']['after'], '0x0')
        self.assertTrue(call['module_field']['after_known'])
        self.assertTrue(call['module_field']['assignment_is_absolute'])
        self.assertFalse(call['module_field']['depends_on_previous_value'])
        self.assertEqual(backend.screen_capture_post_permission, 0)
        self.assertEqual(call['transport_result'], 0)
        self.assertEqual(call['service_result'], 0)
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 8)),
                         bytes.fromhex('4000550000000000'))
        self.assertEqual(call['reply']['readback_hex'], '4000550000000000')
        self.assertTrue(call['reply']['request_and_reply_bytes_identical'])
        self.assertEqual(list(ts.initialized[0x80:0x88]), [1] * 8)
        self.assertEqual(list(ts.kernel_written[0x80:0x88]), [1] * 8)
        cpu = call['boundary_checks']['cpu_exact_two_register_delta']
        self.assertTrue(cpu)
        expected = copy.deepcopy(call['boundary_pre']['cpu_architecture'])
        expected['gpr']['r0'] = 0
        expected['gpr']['pc'] = RETURN_PC
        self.assertEqual(call['boundary_post']['cpu_architecture'], expected)
        # Real guest loads really executed and were closed at the next instruction.
        observer = call['observers'][0]
        reads = {read['kind']: read for read in observer['reads']}
        self.assertEqual(set(reads), {'stack_load', 'reply_load'})
        stack = reads['stack_load']
        self.assertEqual(stack['pc'], STACK_LOAD_PC)
        self.assertEqual(stack['instruction_bytes'], '0198')
        self.assertEqual(stack['value'], ts.slot_base + 0x80)
        self.assertTrue(stack['destination_holds_the_read_value'])
        reply = reads['reply_load']
        self.assertEqual(reply['pc'], REPLY_READ_PC)
        self.assertEqual(reply['instruction_bytes'], '4068')
        self.assertEqual(reply['address'], hex(ts.slot_base + 0x84))
        self.assertEqual(reply['value'], 0)
        self.assertEqual(reply['registers_before']['r0'], ts.slot_base + 0x80)
        self.assertEqual(reply['destination_register'], 'r0')
        self.assertEqual(reply['destination_value_after'], 0)
        self.assertTrue(reply['destination_holds_the_read_value'])
        self.assertEqual(reply['observed_closed_at'], 'next_same_owner_instruction')
        self.assertEqual(reply['pc_at_close'], CALLER_PC + 8)
        # Native execution: bx (first hook) -> cmp -> blt -> not taken -> loads.
        self.assertEqual([entry['kind'] for entry in observer['instructions']],
                         ['svc_return', 'bx_target', 'blt', 'blt_not_taken', 'reply_load'])
        self.assertEqual(observer['instructions'][0]['raw_hex'], '1eff2fe1')
        self.assertEqual(observer['instructions'][1]['pc'], CALLER_PC)
        self.assertEqual(observer['instructions'][1]['raw_hex'], '0028')
        self.assertEqual(observer['instructions'][2]['raw_hex'], '01db')
        self.assertEqual(observer['instructions'][2]['condition'], 'LT')
        self.assertEqual(observer['instructions'][3]['not_taken_proof'][:20],
                         'execution continued ')
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertTrue(observer['native_guest_executed_by_owner'])
        self.assertTrue(call['native_reply_reader']['ok'])
        self.assertEqual(call['native_reply_reader']['blt_bytes'], '01db')
        self.assertEqual(call['native_reply_reader']['blt_target'], hex(CALLER_PC + 8))
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([SENTINEL_VALUE]))
        after = counters_of(kernel, session)
        for index in (1, 2, 3, 4, 5, 6):
            self.assertEqual(after[index], before[index] + 1, (index, after, before))
        self.assertEqual(after[0], before[0] + 1)   # request seen charged by the SVC entry
        self.assertEqual((kernel.thread_manager.current_id, dict(kernel.thread_manager.status),
                          sorted(kernel.thread_manager.waits)), manager_before)
        self.assertEqual((kernel.handles.created, kernel.handles.open_count,
                          kernel.handles._next_handle), handles_before[:3])
        for handle, obj in handles_before[3].items():
            self.assertIs(kernel.handles.objects[handle], obj)
        self.assertEqual(session.server_session.bound_pid, 0xFFFFFFFF)
        self.assertEqual(call['bound_pid_after'], '0xffffffff')
        self.assertTrue(all(call['boundary_checks'][key] is True
                            for key in call['boundary_checks']
                            if key != 'stable_components'))
        self.assertTrue(all(call['boundary_checks']['stable_components'].values()))
        self.assertEqual(record_bound.verify_operation(call)['ok'],
                         True, record_bound.verify_operation(call))
        self.assertLess(record_bound.record_bytes(call) + record_bound.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)
        self.assertEqual(run['apt_screen_capture']['policy'], 'set-zero')
        self.assertEqual(run['apt_screen_capture']['command_id'], 0x55)
        self.assertIn('no partial/unknown', run['apt_screen_capture']['limits'])

    def test_guest_byte_store_under_a_known_word_still_commits(self):
        kernel, runner, _session = make_runner(stored=0)
        run = runner.run()
        call = record_of(run)
        self.assertEqual(call['module_field']['before'], '0x0')
        self.assertEqual(call['module_field']['after'], '0x0')
        self.assertEqual(backend_of(kernel).screen_capture_post_permission, 0)
        self.assertEqual(call['boundary_post']['stable']['module_field']['commits'], 1)
        self.assertEqual(call['observers'][0]['native_execution_witness'],
                         'next_readback_confirmed')

    def test_fresh_unknown_high_byte_fails_closed_without_a_write(self):
        kernel, runner, session = make_runner(strb_only=True)
        assert kernel.thread_state is not None and kernel.handles is not None
        ts = kernel.thread_state
        before = counters_of(kernel, session)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        detail = run['stop_detail']
        self.assertEqual(detail['reason'], 'apt_screen_capture_request_shape_invalid')
        self.assertIs(detail['reply_sent'], False)
        self.assertEqual(list(ts.initialized[0x80:0x84]), [1] * 4)
        self.assertEqual(list(ts.initialized[0x85:0x88]), [0, 0, 0])
        self.assertEqual(list(ts.kernel_written[0x80:0x88]), [0] * 8)
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        self.assertEqual(run['apt_screen_capture']['calls'], [])
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([0]))
        after = counters_of(kernel, session)
        self.assertEqual(after[0], before[0] + 1)
        self.assertEqual(after[1], before[1] + 1)
        self.assertEqual(after[2], before[2])

    def test_nonzero_parameter_fails_closed(self):
        kernel, runner, _ = make_runner(parameter=1)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['stop_detail']['reason'],
                         'apt_screen_capture_parameter_not_supported')
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        self.assertEqual(run['apt_screen_capture']['calls'], [])

    def test_get_command_0x56_is_refused_without_a_reply(self):
        kernel, runner, _ = make_runner(header=0x00560040)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(run['stop_detail']['reason'], 'apt_command_unimplemented')
        self.assertIs(run['stop_detail']['reply_sent'], False)
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        self.assertEqual(run['apt_screen_capture']['calls'], [])

    def test_typed_malformed_stored_state_is_rejected_not_crashed(self):
        for stored in (False, 0.0, '0', [0], {}):
            with self.subTest(stored=repr(stored)):
                _kernel, runner, _ = make_runner(stored=stored)
                run = runner.run()
                self.assertEqual(run['stop_category'], 'srv_ipc_failclosed')
                self.assertEqual(run['stop_detail']['reason'],
                                 'apt_screen_capture_state_not_typed')
                self.assertIs(run['stop_detail']['reply_sent'], False)
                self.assertEqual(run['apt_screen_capture']['calls'], [])

    def test_unsupported_stored_value_fails_closed(self):
        kernel, runner, _ = make_runner(stored=2)
        run = runner.run()
        self.assertEqual(run['stop_detail']['reason'],
                         'apt_screen_capture_state_not_supported')
        self.assertEqual(backend_of(kernel).screen_capture_post_permission, 2)


class ReplyReaderByteTests(unittest.TestCase):
    def test_original_bytes_and_only_the_real_blt_01db_are_accepted(self):
        kernel, runner, _ = make_runner()
        _run, pending = staged_pending(runner)
        uc = runner.uc
        assert kernel.thread_state is not None
        ts = kernel.thread_state
        plan = pending['plan']
        real = boot.reply_reader_witness(uc, ts, plan.address)
        self.assertTrue(real['ok'], real)
        self.assertEqual((real['cmp_bytes'], real['blt_bytes'],
                          real['stack_load_bytes'], real['reply_load_bytes']),
                         ('0028', '01db', '0198', '4068'))
        self.assertEqual(real['blt_target'], hex(CALLER_PC + 8))

        def variant(raw: bytes, *, stack: bytes = b'\x01\x98', reply: bytes = b'\x40\x68'):
            uc.mem_write(CALLER_PC, real['cmp_bytes'] and bytes.fromhex('0028'))
            uc.mem_write(CALLER_PC + 2, raw)
            uc.mem_write(CALLER_PC + 4, stack)
            uc.mem_write(CALLER_PC + 6, reply)
            try:
                return boot.reply_reader_witness(uc, ts, plan.address)
            finally:
                uc.mem_write(CALLER_PC + 2, bytes.fromhex('01db'))
                uc.mem_write(CALLER_PC + 4, bytes.fromhex('0198'))
                uc.mem_write(CALLER_PC + 6, bytes.fromhex('4068'))

        self.assertTrue(variant(bytes.fromhex('01db'))['ok'])
        rejected = {
            'beq_db01?': bytes.fromhex('01da'),        # cond=0xA (BEQ)
            'svc': bytes.fromhex('01df'),              # cond=0xF is SVC space
            'bne': bytes.fromhex('01d1'),
            'target_self': bytes.fromhex('00db'),      # target caller+6
            'target_far': bytes.fromhex('02db'),       # target caller+10
            'target_negative': bytes.fromhex('ffdb'),  # target caller+4? signed -1
            'b_00': bytes.fromhex('00e0'),
        }
        for name, raw in rejected.items():
            with self.subTest(name=name):
                out = variant(raw)
                self.assertFalse(out['ok'], (name, out))
                self.assertIn(out['reason'], (
                    'apt_screen_capture_caller_blt_condition_unverified',
                    'apt_screen_capture_caller_blt_target_unverified'), out)
        self.assertFalse(variant(bytes.fromhex('01db'), stack=bytes.fromhex('1c98'))['ok'])
        self.assertFalse(variant(bytes.fromhex('01db'), reply=bytes.fromhex('4069'))['ok'])


class RollbackTests(unittest.TestCase):
    CHECKPOINTS = ('model_field', 'memory_write', 'mask_mark', 'cpu_r0', 'cpu_pc',
                   'counter_requests_received', 'counter_replies_sent',
                   'counter_session_replies', 'counter_server_serviced',
                   'counter_sync_answered', 'counter_commits', 'post_observe',
                   'record', 'linearization', 'observer', 'commit')

    def test_fault_matrix_rolls_back_every_checkpoint(self):
        for point in self.CHECKPOINTS:
            with self.subTest(point=point):
                kernel, runner, session = make_runner()
                _run, _pending = staged_pending(runner)
                before = fingerprint(kernel, runner, session)

                def fault(name, expected=point):
                    if name == expected:
                        raise RuntimeError('injected ' + expected)

                with mock.patch.object(boot, '_checkpoint', side_effect=fault):
                    outcome = boot.apply_transition(runner, runner.uc)
                self.assertFalse(outcome['ok'], point)
                self.assertEqual(outcome['reason'],
                                 'apt_screen_capture_transaction_rolled_back', outcome)
                self.assertIs(outcome['restoration_confirmed'], True)
                self.assertIs(outcome['transaction_committed'], False)
                self.assertIs(outcome['reply_sent'], False)
                self.assertTrue(outcome['terminal'])
                now = fingerprint(kernel, runner, session)
                self.assertEqual(now['architecture'], before['architecture'])
                self.assertEqual(now['module'], before['module'])
                self.assertEqual(now['masks'], before['masks'])
                self.assertEqual(now['memory'], before['memory'])
                self.assertEqual(now['handles'], before['handles'])
                self.assertEqual(now['manager'], before['manager'])
                self.assertEqual(now['calls'], [])
                self.assertEqual(now['bindings'], 0)
                self.assertEqual(now['counters'], before['counters'])
                self.assertIsNone(backend_of(kernel).screen_capture_post_permission)

    def test_reply_write_fault_rolls_back_everything(self):
        kernel, runner, session = make_runner()
        assert kernel.thread_state is not None
        ts = kernel.thread_state
        _run, _pending = staged_pending(runner)
        before = fingerprint(kernel, runner, session)
        with mock.patch.object(boot, 'write_reply_verified',
                               side_effect=RuntimeError('injected reply write failure')):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertFalse(outcome['ok'])
        self.assertEqual(outcome['reason'], 'apt_screen_capture_transaction_rolled_back')
        self.assertIs(outcome['reply_sent'], False)
        failure = outcome['ipc_request']['reply_write_failure']
        self.assertTrue(failure['restoration_confirmed'])
        self.assertEqual(failure['error'], 'injected reply write failure')
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 8)),
                         bytes.fromhex('4000550000000000'))
        self.assertEqual(list(ts.kernel_written[0x80:0x88]), [0] * 8)
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        now = fingerprint(kernel, runner, session)
        self.assertEqual(now['counters'], before['counters'])
        self.assertEqual(now['architecture'], before['architecture'])
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([0]))

    def test_partial_reply_write_is_recovered(self):
        kernel, runner, session = make_runner()
        assert kernel.thread_state is not None
        ts = kernel.thread_state
        _run, _pending = staged_pending(runner)
        before = fingerprint(kernel, runner, session)
        real_write = Uc.mem_write

        def partial(uc, address, payload):
            real_write(uc, address, payload[:4])
            raise RuntimeError('injected partial reply write')

        with mock.patch.object(boot, 'write_reply_verified', side_effect=partial):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'], 'apt_screen_capture_transaction_rolled_back')
        failure = outcome['ipc_request']['reply_write_failure']
        self.assertTrue(failure['restoration_confirmed'])
        self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 8)),
                         bytes.fromhex('4000550000000000'))
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        self.assertEqual(fingerprint(kernel, runner, session)['counters'], before['counters'])

    def test_hidden_cp15_damage_is_restored_and_leaves_the_guard_untrusted(self):
        kernel, runner, session = make_runner()
        _run, _pending = staged_pending(runner)
        before = fingerprint(kernel, runner, session)
        manager = kernel.thread_manager
        assert manager is not None

        def damage(name):
            if name == 'model_field':
                runner.uc.cpr_write(15, 0, 13, 0, 3, 0, False, 0xDEAD0000)
                runner.uc.cpr_write(15, 0, 1, 0, 2, 0, False, 0)
                raise RuntimeError('model stage secretly changed CP15')

        with mock.patch.object(boot, '_checkpoint', side_effect=damage):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_screen_capture_transaction_rolled_back')
        self.assertTrue(outcome['restoration_confirmed'])
        self.assertTrue(outcome['context_restore_attempted'])
        now = fingerprint(kernel, runner, session)
        self.assertEqual(now['architecture'], before['architecture'])
        generation, guard = now['exclusive']
        self.assertEqual(generation, before['exclusive'][0] + 1)
        self.assertFalse(guard['trusted'])
        self.assertIn('context restore attempted', guard['reason'])
        for key in ('module', 'masks', 'memory', 'handles', 'manager', 'calls', 'bindings'):
            self.assertEqual(now[key], before[key], key)

    def test_unconfirmed_rollback_reports_none_not_false(self):
        kernel, runner, _session = make_runner()
        assert kernel.thread_state is not None
        _run, _pending = staged_pending(runner)
        real_write = Uc.mem_write
        real_read = Uc.mem_read

        def broken_write(uc, write_address, payload):
            Uc.mem_write = real_write
            real_write(uc, write_address, payload[:4])
            Uc.mem_write = mock.Mock(side_effect=UcError(7))
            Uc.mem_read = mock.Mock(side_effect=UcError(7))
            raise RuntimeError('injected reply write failure')

        with mock.patch.object(boot, 'write_reply_verified', side_effect=broken_write):
            try:
                outcome = boot.apply_transition(runner, runner.uc)
            finally:
                Uc.mem_write = real_write
                Uc.mem_read = real_read
        self.assertEqual(outcome['reason'],
                         'apt_screen_capture_transaction_rollback_failed')
        self.assertIsNone(outcome['reply_sent'])
        self.assertIsNone(outcome['transaction_committed'])
        failure = outcome['ipc_request']['reply_write_failure']
        self.assertFalse(failure['restoration_confirmed'])
        self.assertIn('reply restoration', ' '.join(failure['restore_errors']))
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)

    def test_architecture_readback_fault_is_a_bounded_unconfirmed_rollback(self):
        _kernel, runner, _session = make_runner()
        _run, _pending = staged_pending(runner)
        real = boot.architecture_snapshot
        calls = []

        def flaky(uc):
            calls.append(1)
            if len(calls) >= 4:
                raise RuntimeError('injected permanent architecture read fault ' + '漢' * 200)
            return real(uc)

        with mock.patch.object(boot, 'architecture_snapshot', side_effect=flaky):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_screen_capture_transaction_rollback_failed')
        self.assertIsNone(outcome['reply_sent'])
        self.assertIsNone(outcome['transaction_committed'])
        self.assertLessEqual(record_bound.json_text_bytes(outcome['error']), 400)
        json.dumps(outcome)
        self.assertEqual(getattr(runner, 'apt_screen_capture_calls', []), [])

    def test_final_record_cap_is_enforced_before_commit(self):
        kernel, runner, _session = make_runner()
        _run, _pending = staged_pending(runner)
        with mock.patch.object(record_bound, 'MAX_RECORD_BYTES', 1024):
            outcome = boot.apply_transition(runner, runner.uc)
        self.assertEqual(outcome['reason'],
                         'apt_screen_capture_transaction_rolled_back')
        self.assertIs(outcome['transaction_committed'], False)
        self.assertIn('64KiB', outcome['error'])
        self.assertEqual(getattr(runner, 'apt_screen_capture_calls', []), [])
        self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
        assert kernel.thread_state is not None
        self.assertEqual(list(kernel.thread_state.kernel_written[0x80:0x88]), [0] * 8)

    def test_unicode_error_metadata_stays_bounded(self):
        kernel, runner, _session = make_runner()

        def fail_identity(*args, **kwargs):
            raise RuntimeError('漢' * 600)

        with mock.patch.object(boot, '_verify_binding', side_effect=fail_identity):
            run = runner.run()
        self.assertEqual(run['stop_category'],
                         'apt_screen_capture_observer_identity_mismatch')
        self.assertIs(run['stop_detail']['transaction_committed'], True)
        call = record_of(run)
        observer = call['observers'][0]
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
        self.assertTrue(run['stop_detail']['identity_failure_recorded'])
        self.assertLessEqual(record_bound.json_text_bytes(observer['identity_failure']), 400)
        self.assertLess(record_bound.record_bytes(call) + record_bound.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)
        self.assertEqual(backend_of(kernel).screen_capture_post_permission, 0)
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([0]))


class StrongBindingTests(unittest.TestCase):
    def _pending_and_clone(self, variant):
        kernel, runner, session = make_runner()
        manager = kernel.thread_manager
        assert manager is not None and kernel.thread_state is not None
        if variant == 'peer_context':
            # A real BLOCKED-peer slot: a second ThreadState with its own TLS slot
            # and a saved context. The SVC request binds that ACTUAL context.
            primary = kernel.thread_state
            peer = k3.ThreadState(primary.page_start + 0x200, 2, 1)
            manager.threads[peer.thread_id] = peer
            manager.status[peer.thread_id] = 'WaitSynchAny'
            manager.priorities[peer.thread_id] = 47
            manager.nominal_priorities[peer.thread_id] = 47
            manager.contexts[peer.thread_id] = object()
        run, pending = staged_pending(runner)
        assert run['stop_category'] == 'apt_screen_capture_failclosed'
        plan = pending['plan']
        if variant == 'kernel':
            runner.kernel = copy.copy(kernel)
        elif variant == 'namespace':
            kernel.handles = copy.copy(kernel.handles)
        elif variant == 'backend':
            plan.transport.server_backend = copy.copy(backend_of(kernel))
            plan.backend.screen_capture_policy = 'set-zero'
        elif variant == 'session':
            plan.session = copy.copy(session)
        elif variant == 'peer_context':
            # Same-VALUED replacement: a different object at the same map key.
            manager.contexts[2] = object()
        elif variant == 'manager_map':
            manager.status = dict(manager.status)
        elif variant == 'slot':
            clone = k3.ThreadState(kernel.thread_state.slot_base,
                                   kernel.thread_state.thread_id,
                                   kernel.thread_state.slot_index)
            manager.threads[clone.thread_id] = clone
        else:  # pragma: no cover - test table
            raise AssertionError(variant)
        return kernel, runner, session, pending, run

    def test_same_valued_clones_are_refused_as_stale_plan(self):
        for variant in ('kernel', 'namespace', 'backend', 'session', 'peer_context',
                        'manager_map', 'slot'):
            with self.subTest(variant=variant):
                kernel, runner, _session, _pending, _run = self._pending_and_clone(variant)
                assert kernel.thread_state is not None
                ts = kernel.thread_state
                outcome = boot.apply_transition(runner, runner.uc)
                self.assertFalse(outcome['ok'], (variant, outcome))
                self.assertEqual(outcome['reason'], 'stale_plan', (variant, outcome))
                self.assertIs(outcome['transaction_committed'], False)
                self.assertIs(outcome['reply_sent'], False)
                self.assertIsNone(backend_of(kernel).screen_capture_post_permission)
                self.assertEqual(bytes(runner.uc.mem_read(ts.slot_base + 0x80, 8)),
                                 bytes.fromhex('4000550000000000'))
                self.assertEqual(list(ts.kernel_written[0x80:0x88]), [0] * 8)
                self.assertIs(ts.initialized[0x80], 1)
                self.assertEqual(getattr(runner, 'apt_screen_capture_calls', []), [])


class ObserverTests(unittest.TestCase):
    def test_first_hook_alone_never_claims_execution(self):
        _kernel, runner, _session = make_runner()
        _run, _pending = staged_pending(runner)
        runner.stopped = False
        runner.stop_category = None
        runner.stop_detail = {}
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertTrue(outcome['ok'], outcome)
        call = outcome['record']
        observer = call['observers'][0]
        self.assertEqual(observer['instructions'], [])
        self.assertEqual(observer['reads'], [])
        # The first real code hook (the executed ARM bx lr) proves presence only.
        boot.observe(runner, runner.uc, RETURN_PC, 4)
        self.assertEqual(len(observer['instructions']), 1)
        self.assertEqual(observer['instructions'][0]['raw_hex'], '1eff2fe1')
        self.assertEqual(observer['instructions'][0]['frozen_lr'], CALLER_PC | 1)
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
        self.assertFalse(runner.stopped)
        json.dumps(call)

    def test_observer_capacity_refusal_is_bounded_and_committed(self):
        kernel, runner, _session = make_runner()
        real = boot.observe
        state = {'done': False, 'latched': None}

        def shrink(runner_arg, uc, pc, size):
            if not state['done']:
                state['done'] = True
                call = runner_arg.apt_screen_capture_calls[-1]
                state['latched'] = record_bound.record_bytes(call)
                patcher = mock.patch.object(record_bound, 'MAX_RECORD_BYTES',
                                            state['latched']
                                            + record_bound.OBSERVER_HEADROOM_BYTES + 1)
                patcher.start()
                state['patcher'] = patcher
            return real(runner_arg, uc, pc, size)

        try:
            with mock.patch.object(boot, 'observe', side_effect=shrink):
                run = runner.run()
        finally:
            if 'patcher' in state:
                state['patcher'].stop()
        self.assertEqual(run['stop_category'],
                         'apt_screen_capture_observer_record_capacity')
        self.assertIs(run['stop_detail']['transaction_committed'], True)
        call = record_of(run)
        observer = call['observers'][0]
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'],
                         'incomplete_not_witnessed')
        refusal = observer['capacity_refusal']
        self.assertFalse(refusal['appended'])
        self.assertGreater(refusal['projected_bytes_with_append'], state['latched'])
        self.assertEqual(backend_of(kernel).screen_capture_post_permission, 0)

    def test_observer_identity_loss_is_a_committed_terminal_stop(self):
        kernel, runner, _session = make_runner()
        real = boot.observe
        state = {'done': False}

        def mutate(runner_arg, uc, pc, size):
            if not state['done']:
                state['done'] = True
                runner_arg.kernel.thread_manager.current_id = 0xDEAD
            return real(runner_arg, uc, pc, size)

        with mock.patch.object(boot, 'observe', side_effect=mutate):
            run = runner.run()
        self.assertEqual(run['stop_category'],
                         'apt_screen_capture_observer_identity_mismatch')
        self.assertIs(run['stop_detail']['transaction_committed'], True)
        observer = record_of(run)['observers'][0]
        self.assertEqual(observer['native_execution_witness'], 'incomplete_not_witnessed')
        # No rollback was invented: the module keeps the committed value.
        self.assertEqual(backend_of(kernel).screen_capture_post_permission, 0)
        assert kernel.thread_state is not None
        self.assertEqual(bytes(runner.uc.mem_read(kernel.thread_state.slot_base + 0x80, 8)),
                         bytes.fromhex('4000550000000000'))


class NativeProofGapTests(unittest.TestCase):
    """The four narrow native-proof gaps: status/frozen-final, actual bytes,
    strictly increasing hook counters, and real structural negatives."""

    def _committed(self):
        kernel, runner, _session = make_runner()
        _run, _pending = staged_pending(runner)
        outcome = boot.apply_transition(runner, runner.uc)
        self.assertTrue(outcome['ok'], outcome)
        # The injected pause stopped the runner; clear it for the manual hooks.
        runner.stopped = False
        runner.stop_category = None
        runner.stop_detail = {}
        return kernel, runner, outcome['record']

    def test_ready_status_before_the_first_hook_is_a_committed_stop(self):
        kernel, runner, record = self._committed()
        manager = kernel.thread_manager
        assert manager is not None
        manager.status[record['owner_thread_id']] = 'Ready'
        boot.observe(runner, runner.uc, RETURN_PC, 4)
        self.assertTrue(runner.stopped)
        self.assertEqual(runner.stop_category,
                         'apt_screen_capture_observer_identity_mismatch')
        detail = runner.stop_detail
        self.assertIs(detail['transaction_committed'], True)
        self.assertIn('primary_not_running', detail['error'])
        observer = record['observers'][0]
        self.assertEqual(observer['instructions'], [])
        self.assertEqual(observer['reads'], [])
        self.assertFalse(observer['native_guest_executed_by_owner'])
        self.assertEqual(observer['native_execution_witness'],
                         'incomplete_not_witnessed')
        # The committed facts are not rolled back or deleted.
        self.assertEqual(backend_of(kernel).screen_capture_post_permission, 0)
        manager = kernel.thread_manager
        assert manager is not None
        self.assertEqual(manager.status[record['owner_thread_id']], 'Ready')

    def test_hidden_gpr_and_cp15_damage_before_the_first_hook_cannot_claim(self):
        for variant in ('gpr', 'tpidrurw'):
            with self.subTest(variant=variant):
                _kernel, runner, record = self._committed()
                if variant == 'gpr':
                    runner.uc.reg_write(arm.UC_ARM_REG_R7, 0xBAD)
                else:
                    runner.uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xBAD)
                boot.observe(runner, runner.uc, RETURN_PC, 4)
                self.assertEqual(runner.stop_category,
                                 'apt_screen_capture_observer_identity_mismatch')
                detail = runner.stop_detail
                self.assertIs(detail['transaction_committed'], True)
                self.assertIn('first_hook_architecture_differs_from_committed_final',
                              detail['error'])
                observer = record['observers'][0]
                self.assertEqual(observer['instructions'], [])
                self.assertEqual(observer['reads'], [])
                self.assertEqual(observer['native_execution_witness'],
                                 'incomplete_not_witnessed')
                self.assertFalse(observer['native_guest_executed_by_owner'])

    def test_stack_or_reply_bytes_changed_in_the_return_window_stop_truthfully(self):
        cases = {
            'stack': (STACK_LOAD_PC, bytes.fromhex('0298')),
            'reply': (REPLY_READ_PC, bytes.fromhex('4168')),
        }
        for name, (address, replacement) in cases.items():
            with self.subTest(name=name):
                _kernel, runner, _session = make_runner()
                real_observe = boot.observe
                state = {'done': False}

                def tamper(inner_runner, uc, pc, size, address=address,
                           replacement=replacement, state=state,
                           real_observe=real_observe):
                    calls = getattr(inner_runner, 'apt_screen_capture_calls', ())
                    if not state['done'] and calls and not calls[-1]['observers'][0]['instructions']:
                        state['done'] = True
                        uc.mem_write(address, replacement)
                    return real_observe(inner_runner, uc, pc, size)

                with mock.patch.object(boot, 'observe', side_effect=tamper):
                    run = runner.run()
                self.assertEqual(run['stop_category'],
                                 'apt_screen_capture_observer_identity_mismatch')
                self.assertIs(run['stop_detail']['transaction_committed'], True)
                self.assertIn('bytes_changed', run['stop_detail']['error'])
                observer = record_of(run)['observers'][0]
                self.assertEqual(observer['native_execution_witness'],
                                 'incomplete_not_witnessed')
                self.assertFalse(observer['native_guest_executed_by_owner'])
                kinds = [read['kind'] for read in observer['reads']]
                if name == 'reply':
                    # The stack load really executed and closed; the changed reply
                    # opcode is never executed and no reply completion is invented.
                    self.assertEqual(kinds, ['stack_load'])
                    self.assertTrue(observer['reads'][0]['destination_holds_the_read_value'])
                else:
                    self.assertEqual(kinds, [])
                self.assertNotIn('reply_load', kinds)

    def test_duplicate_or_nonincreasing_hook_counter_does_not_advance(self):
        for variant in ('duplicate', 'decreasing'):
            with self.subTest(variant=variant):
                _kernel, runner, record = self._committed()
                count = runner.count
                boot.observe(runner, runner.uc, RETURN_PC, 4)
                observer = record['observers'][0]
                self.assertEqual(len(observer['instructions']), 1)
                runner.count = count if variant == 'duplicate' else count - 1
                boot.observe(runner, runner.uc, CALLER_PC, 2)
                self.assertEqual(runner.stop_category,
                                 'apt_screen_capture_observer_identity_mismatch')
                self.assertIs(runner.stop_detail['transaction_committed'], True)
                self.assertIn('code_hook_counter_not_increasing',
                              runner.stop_detail['error'])
                self.assertEqual(len(observer['instructions']), 1)
                self.assertEqual(observer['reads'], [])
                self.assertEqual(observer['native_execution_witness'],
                                 'incomplete_not_witnessed')

    def test_alternate_typed_stack_and_reply_loads_record_the_actual_bytes(self):
        _kernel, runner, _session = make_runner(stack_load=0x9A01, reply_load=0x6850)
        run = runner.run()
        self.assertEqual(run['stop_category'], 'svc_unhandled')
        call = record_of(run)
        observer = call['observers'][0]
        self.assertEqual(observer['native_execution_witness'],
                         'next_readback_confirmed')
        self.assertEqual([entry['kind'] for entry in observer['instructions']],
                         ['svc_return', 'bx_target', 'blt', 'blt_not_taken',
                          'reply_load'])
        self.assertEqual(observer['instructions'][3]['raw_hex'], '019a')
        self.assertEqual(observer['instructions'][3]['frozen_raw_hex'], '019a')
        self.assertEqual(observer['instructions'][4]['raw_hex'], '5068')
        reads = {read['kind']: read for read in observer['reads']}
        self.assertEqual(reads['stack_load']['instruction_bytes'], '019a')
        self.assertEqual(reads['stack_load']['frozen_instruction_bytes'], '019a')
        self.assertEqual(reads['stack_load']['destination_register'], 'r2')
        self.assertTrue(reads['stack_load']['destination_holds_the_read_value'])
        self.assertEqual(reads['reply_load']['instruction_bytes'], '5068')
        self.assertEqual(reads['reply_load']['destination_register'], 'r0')
        self.assertTrue(reads['reply_load']['destination_holds_the_read_value'])
        self.assertEqual(bytes(runner.uc.mem_read(SENTINEL_ADDR, 1)), bytes([SENTINEL_VALUE]))


class ScreenCaptureCliTests(unittest.TestCase):
    """Real ``code_boot.main`` with a test-only fixture hook (no original game)."""

    def run_cli(self, root: Path) -> dict:
        exh = build_exheader()
        (root / 'code').write_bytes(build_body(0))
        (root / 'exheader').write_bytes(exh)
        (root / 'crs').write_bytes(build_crs())
        args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
                '--crs', str(root / 'crs'), '--out', str(root / 'out'),
                '--kernel', 'minimal-srv-connect', '--process-context', 'ctr-exheader',
                '--thread-context', 'kernel-tls', '--cpu', 'arm11mpcore',
                '--fp-context', 'kernel-enabled-vfp',
                '--srv-protocol', 'app-notifications', '--service-handles', 'apt-a',
                '--apt-lock', 'get-lock-attr0',
                '--threading', 'create-preempt-core0',
                '--system-profile', 'old3ds-exheader',
                '--resource-limits', 'application-commit',
                '--apt-screen-capture', 'set-zero', '--max-instructions', '600']
        captured: dict = {}

        class FixtureRunner(code_boot.Runner):
            def setup(self):
                super().setup()
                kernel = self.kernel
                assert kernel is not None and kernel.handles is not None
                # Test-only fixture: create the REAL APT:A client session through the
                # kernel's own API (no fabricated Initialize success, no PID bind).
                from test_apt_lock import apt_session as open_session
                session = open_session(kernel)
                handle = session.handle
                body = build_body(handle)
                self.uc.mem_write(TEXT, body)
                captured['handle'] = handle

        out, err = io.StringIO(), io.StringIO()
        with (mock.patch.object(code_boot, 'Runner', FixtureRunner),
              contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
            code = code_boot.main(args)
        report_path = root / 'out/report.json'
        report = json.loads(report_path.read_text()) if report_path.is_file() else None
        return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
                'report': report, 'handle': captured.get('handle')}

    def test_whole_cli_run_commits_the_transaction(self):
        with tempfile.TemporaryDirectory() as td:
            result = self.run_cli(Path(td))
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        self.assertIsNotNone(result['handle'])
        section = report['apt_screen_capture']
        self.assertEqual(section['policy'], 'set-zero')
        self.assertEqual(section['module_field']['value'], '0x0')
        call, = section['calls']
        self.assertEqual(call['module_field']['after'], '0x0')
        observer = call['observers'][0]
        self.assertEqual(observer['native_execution_witness'], 'next_readback_confirmed')
        self.assertEqual([entry['kind'] for entry in observer['instructions']],
                         ['svc_return', 'bx_target', 'blt', 'blt_not_taken', 'reply_load'])
        self.assertTrue(all(read['destination_holds_the_read_value'] for read in observer['reads']))
        self.assertEqual(call['bound_pid_after'], '0xffffffff')
        self.assertEqual(call['transport_result'], 0)
        self.assertEqual(call['service_result'], 0)
        self.assertEqual(report['execution']['stop_category'], 'svc_unhandled')
        self.assertEqual(report['execution']['stop_detail']['svc_immediate'], 0x7F)
        self.assertIn('apt-screen-capture', result['stdout'])
        self.assertIn('native_witness=next_readback_confirmed', result['stdout'])
        json.dumps(report)
        self.assertLess(record_bound.record_bytes(call) + record_bound.OBSERVER_HEADROOM_BYTES,
                        64 * 1024)


if __name__ == '__main__':
    unittest.main()
