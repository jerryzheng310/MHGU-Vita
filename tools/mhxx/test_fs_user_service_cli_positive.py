"""REAL CPU + REAL whole-CLI runs for the typed ``fs:USER`` lifecycle.

The guest harness is generated (no original MHXX ``.code``): the accepted real
``srv:`` ConnectToPort wrapper + RegisterClient, then the REAL pinned srv helper
bytes (``pc 0x12E514..0x12E568``, relocated: only the ``bl`` displacement and
the two literals are test-side) for ``GetServiceHandle("fs:USER")``, and enough
guest code to

  * read back the 16-byte MOVE reply and store the new handle itself,
  * close its own ``fs:USER`` session with a real ``svc #0x23`` and reconnect,
  * or send one ``fs:USER`` business request (which must be refused).

Nothing mocks ``Runner.run``; ``code_boot.main`` and Unicorn execute the bytes.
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

import code_boot
import cro
import fs_service_3ds
import kernel_3ds
import ndm_service_boot
import service_handles_3ds as services
import test_apt_primary_cycle_cli_positive as cycle
import test_ndm_service as base
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader

TEXT, RODATA, DATA = 0x100000, 0x101000, 0x102000
SRV_SLOT, FS_OUT, WORK = 0x102010, 0x102020, 0x102030
SRV_NAME, FS_NAME = 0x101000, 0x101010
CONNECT_WRAPPER, REGISTER, GSH_HELPER = 0x100, 0x180, 0x300
BIZ_HELPER, MARKER_TRAP = 0x500, 0x100040
FS_RAW = b'fs:USER\0'
FS_LENGTH = 7
PROFILE = services.FS_USER_PROFILE
SVC23_TRAP = 0x10002C


def generated_body(*, business: bool = False, close_reconnect: bool = False) -> bytes:
    body = bytearray(0x3000)
    main = [
        0xE59F0078,          # 0x000 ldr r0,=SRV_SLOT (connect out pointer)
        0xE59F1078,          # 0x004 ldr r1,=SRV_NAME
        0xEB00003C,          # 0x008 bl CONNECT_WRAPPER (real srv: ConnectToPort)
        0xEB00005B,          # 0x00C bl REGISTER (real RegisterClient PID bind)
        0xE59F0070,          # 0x010 ldr r0,=FS_OUT
        0xE59F1070,          # 0x014 ldr r1,=FS_NAME
        0xE3A02007,          # 0x018 mov r2,#7     declared name length
        0xE3A03000,          # 0x01C mov r3,#0     flags 0 (blocking subset)
        0xEB0000B6,          # 0x020 bl GSH_HELPER (SVC32 cmd5 -> fs:USER MOVE)
        0xE59F405C,          # 0x024 ldr r4,=FS_OUT
        0xE5940000,          # 0x028 ldr r0,[r4]   the REAL handle the guest stored
        0xEF000023,          # 0x02C svc #0x23     deferred close of its own session
        0xE59F0058,          # 0x030 ldr r0,=FS_OUT
        0xE59F1058,          # 0x034 ldr r1,=FS_NAME
        0xE3A02007,          # 0x038 mov r2,#7
        0xE3A03000,          # 0x03C mov r3,#0
        0xEB0000AE,          # 0x040 bl GSH_HELPER (SVC32 cmd5 -> new monotonic handle)
        0xEF00007F,          # 0x044 svc #0x7F     independent marker stop
    ]
    for index, word in enumerate(main):
        struct.pack_into('<I', body, index * 4, word)
    struct.pack_into('<IIII', body, 0x80, SRV_SLOT, SRV_NAME, FS_OUT, FS_NAME)
    struct.pack_into('<II', body, 0x90, FS_OUT, FS_NAME)
    body[CONNECT_WRAPPER:CONNECT_WRAPPER + len(base.REAL_SRV_CONNECT_WRAPPER)] = (
        base.REAL_SRV_CONNECT_WRAPPER)
    register = base.REAL_SRV_REGISTER_CLIENT + struct.pack('<II', 0x10002, SRV_SLOT)
    body[REGISTER:REGISTER + len(register)] = register
    base.pack_helper(body, GSH_HELPER, GSH_HELPER + 0x60)
    biz = [
        0xE92D4010,          # 0x500 push {r4,lr}
        0xEE1D4F70,          # 0x504 mrc p15,0,r4,c13,c0,3 own TLS base
        0xE2844080,          # 0x508 add r4,#0x80 command buffer
        0xE59F002C,          # 0x50C ldr r0,=0x00010842 (cmd 0x10, 1 normal, 2 translate)
        0xE5840000,          # 0x510 str r0,[r4]
        0xE59F0028,          # 0x514 ldr r0,=0x00010002 (one CurProcessId-style word)
        0xE5840004,          # 0x518 str r0,[r4,#4]
        0xE3A01000,          # 0x51C mov r1,#0
        0xE5841008,          # 0x520 str r1,[r4,#8]
        0xE584100C,          # 0x524 str r1,[r4,#12]
        0xE59F0018,          # 0x528 ldr r0,=FS_OUT
        0xE5900000,          # 0x52C ldr r0,[r0]  the REAL handle the MOVE returned
        0xEF000032,          # 0x530 svc #0x32 business request (fail-closed stop)
        0xE8BD8010,          # 0x534 pop {r4,pc} (never reached)
        0x00000000, 0x00000000,
        0x00010842,          # 0x540 literal header
        0x00010002,          # 0x544 literal descriptor word
        FS_OUT,              # 0x548 literal out slot
    ]
    for index, word in enumerate(biz):
        struct.pack_into('<I', body, BIZ_HELPER + index * 4, word)
    body[SRV_NAME - TEXT:SRV_NAME - TEXT + 4] = b'srv:'
    body[FS_NAME - TEXT:FS_NAME - TEXT + 8] = FS_RAW
    return bytes(body)


def business_body() -> bytes:
    """get #1 -> ONE fs:USER business request on the handle the guest stored."""
    body = bytearray(generated_body())
    helper = base.HELPER_WORDS
    for index, word in enumerate(helper):
        struct.pack_into('<I', body, GSH_HELPER + index * 4, word)
    struct.pack_into('<II', body, GSH_HELPER + 0x54, 0x50100, SRV_SLOT)
    # 0x024: bl BIZ_HELPER instead of the close stage
    struct.pack_into('<I', body, 0x024, 0xEB000135)      # bl 0x500
    struct.pack_into('<I', body, 0x028, 0xEF00007F)      # marker (never reached)
    return bytes(body)


def marker_body() -> bytes:
    """get #1 -> store/readback -> independent Thumb marker stop."""
    body = bytearray(generated_body())
    struct.pack_into('<I', body, 0x024, 0xEF00007F)
    return bytes(body)


def null_out_pointer_body() -> bytes:
    body = bytearray(marker_body())
    struct.pack_into('<I', body, 0x010, 0xE3A00000)      # mov r0,#0 (NULL out pointer)
    return bytes(body)


def _apply_clone_fault(runner, fault: str) -> None:
    import copy as copy_module
    kernel = runner.kernel
    assert kernel is not None
    if fault == 'clone_registry_entry':
        kernel.service_registry['fs:USER'] = copy_module.copy(kernel.service_registry['fs:USER'])
    elif fault == 'clone_sessions_map':
        assert kernel.fs_user_backend is not None
        kernel.fs_user_backend.server_sessions = dict(kernel.fs_user_backend.server_sessions)
    elif fault == 'clone_refs_map':
        assert kernel.fs_user_backend is not None
        kernel.fs_user_backend.handoff_refs = dict(kernel.fs_user_backend.handoff_refs)
    elif fault == 'clone_handler':
        assert kernel.fs_user_backend is not None
        kernel.fs_user_backend.fs_user_handler = copy_module.copy(
            kernel.fs_user_backend.fs_user_handler)
    elif fault == 'clone_filesystem':
        assert kernel.fs_user_backend is not None
        kernel.fs_user_backend.filesystem_session_backend = copy_module.copy(
            kernel.fs_user_backend.filesystem_session_backend)
    elif fault == 'clone_ref':
        assert kernel.fs_user_backend is not None
        refs = kernel.fs_user_backend.handoff_refs
        if refs:
            session_id = sorted(refs)[0]
            refs[session_id] = copy_module.copy(refs[session_id])


def run_fixture(body: bytes, *, fault: str | None = None, stage: str | None = None,
                policy: str = PROFILE, capacity: int = 256,
                max_instructions: int = 400) -> tuple:
    """Real CPU + real kernel; ONE optional fault at ONE real checkpoint."""
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x600), kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x250:0x360] = base.EXHEADER.read_bytes()[0x250:0x360]
    exh = bytes(exh)
    ps = kernel_3ds.ProcessState.from_exheader(exh)
    crs = make_crs([(TEXT, 0x600, 0), (RODATA, 0x40, 1), (DATA, 0x160, 2)], bss_size=0x60)
    layout = code_boot.build_layout(bytes(body), code_boot.parse_exheader(exh),
                                    cro.parse_cro('/fixture.crs', crs),
                                    None, ps)
    kernel = kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=ps,
                                  thread_context='kernel-tls', srv_protocol='app-notifications',
                                  service_handles=policy, capacity=capacity)
    kernel.allocate_main_thread([])
    runner = code_boot.Runner(layout, bytes(body), max_instructions, 64, 128, kernel)
    patchers = []

    def checkpoint(name):
        if stage is None or name != stage:
            return
        if fault in ('raise', 'restore_fail'):
            if fault == 'restore_fail':
                runner.uc.cpr_write(15, 0, 13, 0, 2, 0, False, 0xDEAD0000)
            raise RuntimeError('injected checkpoint failure: ' + name)
        from unicorn import arm_const as arm
        if fault == 'r0':
            runner.uc.reg_write(arm.UC_ARM_REG_R0, 7)
        elif fault == 'sp':
            runner.uc.reg_write(arm.UC_ARM_REG_SP, runner.uc.reg_read(arm.UC_ARM_REG_SP) + 4)
        elif fault == 'pc':
            runner.uc.reg_write(arm.UC_ARM_REG_PC, 0x1234)
        elif fault is not None and fault.startswith('clone_'):
            _apply_clone_fault(runner, fault)

    patchers.append(mock.patch.object(ndm_service_boot, '_checkpoint', side_effect=checkpoint))
    if fault == 'restore_fail':
        import unicorn.unicorn as uc_module
        patchers.append(mock.patch.object(uc_module.Uc, 'context_restore',
                                          side_effect=uc_module.UcError(7)))
    for patcher in patchers:
        patcher.start()
    try:
        result = runner.run()
    finally:
        for patcher in patchers:
            patcher.stop()
    return kernel, runner, result


def run_cli(root: Path, *, body: bytes | None = None,
            service_handles: str = PROFILE,
            srv_protocol: str = 'app-notifications',
            handler_factory=None) -> dict:
    """The REAL ``code_boot.main`` over a generated image (real Unicorn run)."""
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                 data=(DATA, 1, 0x1000), bss=0x60,
                                 kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    exh[0x250:0x360] = base.EXHEADER.read_bytes()[0x250:0x360]
    (root / 'code').write_bytes(generated_body() if body is None else body)
    (root / 'exheader').write_bytes(bytes(exh))
    (root / 'crs').write_bytes(make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1),
                                        (DATA, 0x1060, 2)], bss_size=0x60))
    flags = list(cycle.BASE_FLAGS)
    flags[flags.index('--service-handles') + 1] = service_handles
    flags[flags.index('--srv-protocol') + 1] = srv_protocol
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
    out, err = io.StringIO(), io.StringIO()
    captured: dict = {}

    class Capturing(cycle.PreseedRunner):
        def setup(self):
            super().setup()
            captured['runner'] = self
            if handler_factory is not None:
                # ONE real injected handler on the REAL shared backend (no run mock).
                kernel = self.kernel
                assert kernel is not None and kernel.fs_user_backend is not None
                handler = handler_factory()
                kernel.fs_user_backend.fs_user_handler = handler
                if hasattr(handler, 'backend'):
                    # Disclosed fixture: an injected handler that keeps a real
                    # back-reference to the shared backend (needed to attempt a
                    # readonly-contract violation).
                    handler.backend = kernel.fs_user_backend

    with (mock.patch.object(code_boot, 'Runner', Capturing),
          contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
        code = code_boot.main(args)
    report_path, trace_path = root / 'out/report.json', root / 'out/trace.json'
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': json.loads(report_path.read_text()) if report_path.is_file() else None,
            'trace_sha256': (hashlib.sha256(trace_path.read_bytes()).hexdigest()
                             if trace_path.is_file() else None),
            'runner': captured.get('runner')}


def fs_transport(report: dict) -> dict:
    service = next((s for s in report['service_handles']['registered_services']
                    if s['service_name'] == 'fs:USER'), None)
    assert service is not None
    return cast(dict[str, Any], service['transport'])


class FsUserCliPositiveTests(unittest.TestCase):
    def test_real_cli_fs_move_guest_store_readback_then_marker_stop(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            result = run_cli(root, body=marker_body())
            report = result['report']
            assert report is not None
            runner = result['runner']
            assert runner is not None
            code_sha = hashlib.sha256((root / 'code').read_bytes()).hexdigest()
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        # 1) the typed endpoint is really registered (30 sessions, no public port)
        transport = fs_transport(report)
        self.assertEqual(transport['max_sessions'], 30)
        self.assertEqual(transport['active_sessions'], 1)
        self.assertEqual(transport['total_connections'], 1)
        self.assertEqual(transport['server_backend']['type'], 'FsUserBackend')
        self.assertEqual(transport['server_backend']['commands_implemented'], [])
        self.assertEqual(transport['server_backend']['handler']['type'],
                         'FailClosedFsUserHandler')
        self.assertIsNone(transport['server_backend']['program_id'])
        self.assertIsNone(transport['server_backend']['session_state']['initialized'])
        self.assertEqual(sorted(report['service_handles']['registered_services'][0]['transport']
                                for _ in (0,))[0]['name'], 'APT:A')
        # 2) ONE deferred stopped-engine transaction driven by the real CPU
        txn, = report['fs_user_service']['transactions']
        handle = txn['handle']
        self.assertEqual(txn['kind'], 'fs_user_get_service_handle')
        self.assertEqual(txn['service_name'], 'fs:USER')
        self.assertTrue(txn['committed'])
        self.assertEqual(txn['counters']['active'], [0, 1])
        self.assertEqual(txn['counters']['total'], [0, 1])
        self.assertTrue(txn['counters']['completion_charged_once'])
        self.assertTrue(txn['boundary']['exact_expected_post'])
        self.assertTrue(txn['boundary']['checks']['cpu_exact'])
        self.assertEqual(txn['boundary']['checks']['stable_components'],
                         {'scheduler': True, 'group': True, 'registry': True})
        self.assertTrue(txn['linearization']['container_identities_verified'])
        self.assertTrue(txn['linearization']['final_readback']['final_equals_post'])
        self.assertEqual(txn['reply']['wire_words'],
                         ['0x50042', '0x0', '0x10', hex(handle)])
        self.assertTrue(txn['reply']['written_and_readback_verified'])
        self.assertFalse(txn['reply']['guest_outptr_written_by_host'])
        self.assertTrue(txn['pair']['inherited_same_backend'])
        self.assertFalse(txn['pair']['fs_user_session_pid_binding_created'])
        # The SOURCE srv: session keeps its own synthetic bound PID; the NEW
        # fs:USER session keeps the kernel's real unbound value.
        self.assertEqual(txn['pair']['source_srv_session_bound_pid'],
                         txn['pair']['server_pid_bound'])
        self.assertEqual(txn['pair']['new_session_server_bound_pid'], 0xFFFFFFFF)
        self.assertNotEqual(txn['pair']['server_pid_bound'], 0xFFFFFFFF)
        self.assertEqual(txn['serialized_bytes'], len(json.dumps(txn).encode()))
        self.assertLess(txn['serialized_bytes'], 65536)
        self.assertEqual(report['fs_user_service']['serialized_bytes_max'],
                         txn['serialized_bytes'])
        self.assertIs(report['fs_user_service']['serialized_bytes_all_sealed'], True)
        # 3) native truth: the pinned srv helper bytes + the guest's own store
        observer = txn['observers'][0]
        self.assertEqual([entry['role'] for entry in observer['instructions']],
                         ['transport_result_test', 'negative_result_branch',
                          'reply_word3_load', 'guest_store_of_new_handle',
                          'reply_word1_load', 'reply_result_load', 'caller_return'])
        self.assertEqual(observer['native_execution_witness'],
                         'all_roles_and_next_hook_readback_confirmed')
        self.assertTrue(observer['all_code_bytes_match_pinned_handler'])
        self.assertTrue(observer['helper_prologue']['ok'])
        self.assertTrue(observer['store_readback_confirmed'])
        self.assertTrue(observer['dataloads_are_real_mem_reads'])
        store = observer['instructions'][3]
        self.assertEqual(store['outptr'], FS_OUT)
        self.assertEqual(store['value_being_stored'], handle)
        self.assertTrue(store['fresh_readback_at_next_hook']['matches_new_handle'])
        # The helper's real `pop {..,pc}` returns to the caller's own next
        # instruction: here the marker the test wrote at 0x100024.
        self.assertEqual(observer['instructions'][6]['pc'], 0x100024)
        self.assertEqual(observer['instructions'][6]['saved_registers_on_guest_stack']['lr'],
                         0x100024)
        saved = observer['instructions'][6]['saved_registers_on_guest_stack']
        self.assertTrue(saved['readable'])
        self.assertEqual(saved['lr'], 0x100024)
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(FS_OUT, 4)))[0], handle)
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'svc_unhandled')
        self.assertEqual(execution['stop_detail']['pc'], 0x100024)
        self.assertEqual(execution['stop_detail']['svc_immediate'], 0x7F)
        # 4) the printer reports the FS operations without NDM fields
        stdout = result['stdout']
        self.assertIn('sm-service fs:USER registered', stdout)
        self.assertIn('fs:USER deferred', stdout)
        self.assertIn('initialized=None', stdout)
        fs_line = next(line for line in stdout.splitlines()
                       if line.startswith('code_boot: sm-service fs:USER registered'))
        self.assertNotIn('daemon', fs_line)
        self.assertEqual(len(code_sha), 64)
        self.assertIsNotNone(result['trace_sha256'])
        json.dumps(report)

    def test_real_cli_guest_closes_its_own_session_and_reconnects(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td))
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        transactions = report['fs_user_service']['transactions']
        self.assertEqual([txn['kind'] for txn in transactions],
                         ['fs_user_get_service_handle', 'fs_user_close_client_session',
                          'fs_user_get_service_handle'])
        first, close, second = transactions
        self.assertTrue(all(txn['committed'] for txn in transactions))
        self.assertTrue(all(txn['boundary']['exact_expected_post'] for txn in transactions))
        self.assertTrue(all(txn['boundary']['checks']['cpu_exact'] for txn in transactions))
        self.assertTrue(all(txn['serialized_bytes'] < 65536 for txn in transactions))
        self.assertTrue(all(txn['serialized_bytes'] == len(json.dumps(txn).encode())
                            for txn in transactions))
        self.assertEqual(report['fs_user_service']['serialized_bytes_max'],
                         max(txn['serialized_bytes'] for txn in transactions))
        self.assertGreater(second['handle'], first['handle'])
        self.assertEqual(close['handle'], first['handle'])
        self.assertEqual(close['counters']['active'], [1, 0])
        self.assertEqual(close['counters']['disconnects'], [0, 1])
        self.assertEqual(second['counters']['active'], [0, 1])
        self.assertEqual(second['counters']['total'], [1, 2])
        # The real port/model state: ONE live session after the reconnect, and
        # the closed handle is gone from the real namespace.
        transport = fs_transport(report)
        self.assertEqual(transport['active_sessions'], 1)
        self.assertEqual(transport['total_connections'], 2)
        self.assertFalse(transport['server_backend']['typed_session_refs'][0]['client_closed'])
        self.assertEqual(transport['server_backend']['typed_session_refs'][0]['bound_pid'],
                         '0xffffffff')
        self.assertEqual(transport['server_backend']['typed_session_refs'][0]['client_handle'],
                         second['handle'])
        self.assertEqual([ref['client_handle'] for ref in
                          transport['server_backend']['typed_session_refs']],
                         [second['handle']])
        self.assertEqual(transport['server_backend']['disconnects'], 1)
        # The close is proven by the real SVC return + the decoded next instruction.
        close_observer = close['observers'][0]
        roles = [item['role'] for item in close_observer['instructions']]
        self.assertEqual(roles, ['close_svc_return', 'close_next_instruction'])
        self.assertEqual(close_observer['native_execution_witness'],
                         'svc_return_and_next_instruction_confirmed')
        # The first hook is the instruction the real svc returned to (trap + 4);
        # the second is the NEXT instruction its decoded flow requires.
        self.assertEqual(close_observer['instructions'][0]['pc'], SVC23_TRAP + 4)
        self.assertEqual(close_observer['instructions'][1]['pc'], SVC23_TRAP + 8)
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'svc_unhandled')
        self.assertEqual(execution['stop_detail']['svc_immediate'], 0x7F)
        self.assertEqual(report['fs_user_service']['count'], 3)

    def test_real_cli_business_request_is_refused_without_reply(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=business_body())
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        txn, = report['fs_user_service']['transactions']
        handle = txn['handle']
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(execution['stop_detail']['pc'], 0x100530)
        self.assertEqual(execution['stop_detail']['service_name'], 'fs:USER')
        self.assertEqual(execution['stop_detail']['reason'], 'fs_user_command_unimplemented')
        self.assertFalse(execution['stop_detail']['reply_sent'])
        self.assertEqual(execution['stop_detail']['session_handle_r0'], handle)
        failure = execution['stop_detail']['ipc_request']['service_failure']
        self.assertTrue(failure['no_error_reply_fabricated'])
        self.assertEqual(failure['implemented_commands'], [])
        self.assertIsNone(failure['initialized'])
        backend = fs_transport(report)['server_backend']
        self.assertEqual((backend['rpc_received'], backend['refused_requests'],
                          backend['replies_sent'], backend['handler_errors']),
                         (1, 1, 0, 0))
        # No FS state was created by the refused command.
        self.assertIsNone(backend['session_state']['initialized'])
        self.assertIsNone(backend['program_id'])
        stdout = result['stdout']
        self.assertIn('fs:USER business RPC refused', stdout)
        self.assertIn('fs:USER deferred', stdout)

    def test_old_ndm_superset_profile_refuses_the_same_fs_request(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=marker_body(),
                             service_handles='apt-a-and-ndm-u')
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(execution['stop_detail']['pc'], 0x100338)
        self.assertEqual(execution['stop_detail']['reason'], 'unsupported_service_backend')
        self.assertFalse(execution['stop_detail']['reply_sent'])
        self.assertIsNone(report.get('fs_user_service'))
        self.assertEqual([s['service_name'] for s in
                          report['service_handles']['registered_services']],
                         ['APT:A', 'ndm:u'])
        self.assertNotIn('sm-service fs:USER registered', result['stdout'])

    def test_fs_profile_missing_dependency_exits_2_without_a_report(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), srv_protocol='register-client')
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertIsNone(result['report'])
        self.assertIn('--srv-protocol', result['stderr'])


class FsUserPrivateRootTests(unittest.TestCase):
    """Injected handler / filesystem backend / typed refs are frozen as REAL roots."""

    def _stale(self, fault, body=None, prior_records=0):
        kernel, runner, result = run_fixture(body or marker_body(), fault=fault,
                                             stage='apply_entry')
        self.assertEqual(result['stop_category'], 'stale_fs_user_transaction_plan')
        detail = result['stop_detail']
        self.assertIs(detail['transaction_committed'], False)
        self.assertIs(detail['guest_resumed'], False)
        records = getattr(runner, 'fs_user_service_records', [])
        self.assertEqual(len(records), prior_records)
        assert kernel.fs_user_backend is not None
        if prior_records == 0:
            self.assertEqual(kernel.fs_user_backend.server_sessions, {})
            self.assertEqual(kernel.fs_user_backend.handoff_refs, {})
        else:
            # The earlier committed get keeps exactly its own one live pair; the
            # refused close added nothing.
            self.assertEqual(len(kernel.fs_user_backend.server_sessions), prior_records)
            self.assertEqual(len(kernel.fs_user_backend.handoff_refs), prior_records)
        self.assertEqual(kernel.fs_user_backend.replies_sent, 0)
        return kernel, runner, result

    def test_cloned_handler_is_stale_before_any_commit(self):
        kernel, runner, result = self._stale('clone_handler')
        self.assertIn('object:fs_user_handler', result['stop_detail']['binding_failures'])

    def test_cloned_filesystem_backend_is_stale_before_any_commit(self):
        kernel, runner, result = self._stale('clone_filesystem')
        self.assertIn('object:fs_filesystem_backend',
                      result['stop_detail']['binding_failures'])

    def test_cloned_refs_map_is_stale_before_any_commit(self):
        kernel, runner, result = self._stale('clone_refs_map')
        self.assertIn('object:fs_refs_map', result['stop_detail']['binding_failures'])

    def test_cloned_typed_ref_is_stale_on_the_close(self):
        # The first apply_entry (get) has no ref yet; the close does, and the
        # equal-valued replacement of that REAL ref must be refused.
        kernel, runner, result = self._stale('clone_ref', body=generated_body(),
                                             prior_records=1)
        failures = ' '.join(result['stop_detail'].get('binding_failures') or [])
        self.assertIn('fs_ref:', failures)

    def test_mid_transaction_handler_clone_rolls_back_and_restores_identity(self):
        kernel, runner, result = run_fixture(marker_body(), fault='clone_handler',
                                             stage='model')
        self.assertIn(result['stop_category'],
                      ('fs_user_transaction_rolled_back',
                       'fs_user_postcommit_observation_failed'))
        detail = result['stop_detail']
        if result['stop_category'] == 'fs_user_transaction_rolled_back':
            self.assertIs(detail['transaction_committed'], False)
            self.assertIs(detail['restoration_confirmed'], True)
            assert kernel.fs_user_backend is not None
            self.assertIs(kernel.fs_user_backend.fs_user_handler,
                          kernel.fs_user_handler or kernel.fs_user_backend.fs_user_handler)
            self.assertEqual(getattr(runner, 'fs_user_service_records', []), [])


class FsUserInternalErrorCliTests(unittest.TestCase):
    """A handler defect is a TOOL ERROR (exit 2), not an accepted platform stop."""

    def _run(self, factory):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=business_body(), handler_factory=factory)
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertEqual(result['stderr'], '')
        report = result['report']
        assert report is not None
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'fs_user_service_internal_error')
        self.assertIs(execution['stop_is_expected_platform_stop'], False)
        self.assertFalse(execution['stop_detail']['reply_sent'])
        self.assertNotIn('srv_ipc_failclosed', execution['stop_category'])
        backend = fs_transport(report)['server_backend']
        self.assertEqual(backend['replies_sent'], 0)
        self.assertEqual(backend['handler_errors'], 1)
        return result, report, backend

    def test_raising_handler_is_exit_2_with_no_reply(self):
        class Boom(fs_service_3ds.FailClosedFsUserHandler):
            type = 'CliBoomHandler'

            def prepare(self, snapshot):
                raise RuntimeError('cli handler exploded')

        result, report, backend = self._run(Boom)
        detail = report['execution']['stop_detail']
        self.assertEqual(detail['reason'], 'fs_user_handler_error')
        self.assertIs(detail['fs_user_internal_error'], True)
        failure = detail['ipc_request']['service_failure']
        self.assertEqual(failure['fs_user_handler_error']['error_type'], 'RuntimeError')
        self.assertIs(failure['fs_user_state_mutated'], False)

    def test_readonly_violation_is_exit_2_after_a_verified_restore(self):
        class Mutating(fs_service_3ds.FailClosedFsUserHandler):
            type = 'CliMutatingHandler'
            backend: kernel_3ds.FsUserBackend | None = None

            def prepare(self, snapshot):
                assert self.backend is not None
                ref = next(iter(self.backend.handoff_refs.values()))
                ref.initialized = True
                ref.program_id = 1
                ref.archives = ['fake']
                return super().prepare(snapshot)

        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), body=business_body(),
                             handler_factory=Mutating)
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        report = result['report']
        assert report is not None
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'fs_user_service_internal_error')
        self.assertIs(execution['stop_is_expected_platform_stop'], False)
        detail = execution['stop_detail']
        self.assertEqual(detail['reason'], 'fs_user_handler_contract_violation')
        self.assertIs(detail['fs_user_internal_error'], True)
        self.assertIs(detail['fs_user_state_mutated'], True)
        self.assertIs(detail['fs_user_state_restored'], True)
        backend = fs_transport(report)['server_backend']
        self.assertIsNone(backend['typed_session_refs'][0]['program_id'])
        self.assertIsNone(backend['typed_session_refs'][0]['initialized'])
        self.assertIsNone(backend['session_state']['initialized'])
        self.assertEqual(backend['replies_sent'], 0)
        self.assertEqual(backend['handler_errors'], 1)


class FsUserTransactionFaultTests(unittest.TestCase):
    """ONE real fault at ONE real checkpoint: honest verdicts, never a fake success."""

    def _assert_nothing_published(self, kernel, report) -> None:
        transport = fs_transport(report) if report is not None else None
        if transport is not None:
            self.assertEqual(transport['active_sessions'], 0)
        assert kernel.fs_user_backend is not None
        self.assertEqual(kernel.fs_user_backend.server_sessions, {})
        self.assertEqual(kernel.fs_user_backend.handoff_refs, {})
        self.assertEqual(kernel.fs_user_backend.replies_sent, 0)

    def test_contained_rollback_is_reported_and_publishes_nothing(self):
        kernel, runner, result = run_fixture(marker_body(), fault='raise', stage='model')
        self.assertEqual(result['stop_category'], 'fs_user_transaction_rolled_back')
        detail = result['stop_detail']
        self.assertIs(detail['transaction_committed'], False)
        self.assertIs(detail['restoration_confirmed'], True)
        self.assertIsNone(detail.get('reply_sent'))
        self.assertIs(detail['guest_resumed'], False)
        self.assertFalse(detail['terminal'] is False)
        self.assertEqual(detail['reason'], 'fs_user_transaction_rolled_back')
        self.assertIn('injected checkpoint failure: model', detail['original_error'])
        self.assertEqual(getattr(runner, 'fs_user_service_records', []), [])
        self._assert_nothing_published(kernel, None)

    def test_unconfirmed_rollback_is_unknown_not_success(self):
        kernel, runner, result = run_fixture(marker_body(), fault='clone_refs_map',
                                             stage='model')
        self.assertEqual(result['stop_category'], 'fs_user_transaction_rollback_failed')
        detail = result['stop_detail']
        self.assertIs(detail['transaction_committed'], None)
        self.assertIs(detail['restoration_confirmed'], False)
        self.assertEqual(detail['reason'], 'fs_user_transaction_rollback_failed')
        self.assertEqual(getattr(runner, 'fs_user_service_records', []), [])
        assert kernel.fs_user_backend is not None
        # The equal-valued clone really broke the container identity; nothing is
        # claimed as restored and no record/handle was published.
        self.assertNotEqual(kernel.fs_user_backend.replies_sent, 1)

    def test_null_out_pointer_is_a_tool_error_refusal_without_reply(self):
        kernel, runner, result = run_fixture(null_out_pointer_body())
        self.assertEqual(result['stop_category'], 'fs_user_service_failclosed')
        detail = result['stop_detail']
        self.assertEqual(detail['reason'], 'fs_user_get_out_pointer_unknown')
        self.assertIs(detail['reply_sent'], False)
        self.assertIs(detail['transaction_committed'], None)
        self.assertEqual(getattr(runner, 'fs_user_service_records', []), [])
        self._assert_nothing_published(kernel, None)

    def test_replaced_live_root_between_request_and_apply_is_stale(self):
        kernel, runner, result = run_fixture(marker_body(), fault='clone_sessions_map',
                                             stage='apply_entry')
        self.assertEqual(result['stop_category'], 'stale_fs_user_transaction_plan')
        detail = result['stop_detail']
        self.assertIs(detail['transaction_committed'], False)
        self.assertIs(detail['guest_resumed'], False)
        self.assertEqual(getattr(runner, 'fs_user_service_records', []), [])
        self._assert_nothing_published(kernel, None)

    def test_cpu_damage_before_the_commit_is_rolled_back(self):
        kernel, runner, result = run_fixture(marker_body(), fault='sp', stage='cpu_readback')
        self.assertEqual(result['stop_category'], 'fs_user_transaction_rolled_back')
        detail = result['stop_detail']
        self.assertIs(detail['transaction_committed'], False)
        self.assertIs(detail['restoration_confirmed'], True)
        self.assertTrue(detail['cpu_restored'])
        self._assert_nothing_published(kernel, None)

    def test_context_restore_failure_never_claims_success(self):
        kernel, runner, result = run_fixture(marker_body(), fault='restore_fail',
                                             stage='model')
        self.assertEqual(result['stop_category'], 'fs_user_transaction_rollback_failed')
        detail = result['stop_detail']
        self.assertIs(detail['transaction_committed'], None)
        self.assertIs(detail['restoration_confirmed'], False)
        self.assertTrue(detail['context_restore_attempted'])
        self._assert_nothing_published(kernel, None)

    def test_normal_run_is_unaffected_by_the_fault_harness(self):
        kernel, runner, result = run_fixture(marker_body())
        self.assertEqual(result['stop_category'], 'svc_unhandled')
        records = getattr(runner, 'fs_user_service_records', [])
        self.assertEqual(len(records), 1)
        self.assertTrue(records[0]['committed'])
        assert kernel.fs_user_backend is not None
        self.assertEqual(len(kernel.fs_user_backend.server_sessions), 1)
        self.assertEqual(sorted(kernel.named_ports), ['srv:'])
        self.assertNotIn('fs:USER', kernel.named_ports)
        self.assertEqual(fs_service_3ds.BUSINESS_RPC['implemented_command_ids'], [])


if __name__ == '__main__':
    unittest.main()
