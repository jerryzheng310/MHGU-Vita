"""Real whole-CLI run: accepted primary-cycle guest + one REAL ``ndm:u`` MOVE.

The guest harness is the accepted ``test_apt_primary_cycle_cli_positive`` body
(real generated guest, real ``Kernel3DS``/``ThreadManager``/Unicorn runner and
``code_boot.main``; no original MHXX ``.code`` and no mock of the run).  This
test only APPENDS one stage after the accepted chain:

    ... primary/no-waiter cycle -> Thumb stub -> ARM NDM stage:
        srv: GetServiceHandle("ndm:u", raw tail 00ffff, len 5, flags 0)
        -> real 16B MOVE reply (0x50042, 0, 0x10, new handle)
        -> the guest itself reads reply word 1 (Result) and word 3 (handle)
           and stores both,
        -> a new command buffer with an NDM business request on that handle
        -> fail-closed stop: no reply, no Result, no daemon state.

The only test-side pre-seed (disclosed) is the accepted one plus ONE real
``srv:`` ClientSession handle exposed to the guest in a data slot, created
through the kernel's own ``ConnectToPort`` model and bound by RegisterClient.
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

import code_boot
import test_apt_primary_cycle_cli_positive as base
from test_code_boot import REAL_EXHEADER_KERNEL_CAPS, make_crs, make_exheader
from test_service_handles import EXHEADER
from test_srv_notification import connect as connect_srv

TEXT, RODATA, DATA = base.TEXT, base.RODATA, base.DATA
NDM_NAME = RODATA + 0x30        # 'ndm:u' + ignored 00ffff
SRV_SLOT = DATA + 0x10C         # real srv: client session handle (pre-seed)
RESULT_SLOT = DATA + 0x110      # guest store of the SM Result word
NDM_SLOT = DATA + 0x114         # guest store of the new ndm:u handle
NDM_OUT = DATA + 0x118          # the caller out pointer (r0 at helper entry)
SUPERSET = 'apt-a-and-ndm-u'

#: The REAL helper, relocated byte for byte from the pinned image
#: (``pc 0x12E514..0x12E568``): prologue, TLS base, header 0x50100, the real
#: 8-byte name writer call at 0x12E5E0, strd of length/flags, the srv session
#: handle indirection, ``svc #0x32`` and the real tail
#: ``ands/bmi/ldr reply_word3/str outptr/ldr reply_word1/pop``.  Only two things
#: are test-side: the PC-relative ``bl`` target (relocated name writer) and the
#: literal at +0x58 (points at the data slot that holds the real session handle).
NDM_ARM = TEXT + 0x600
GSH_TRAP = NDM_ARM + 0x38          # the real svc #0x32
NAME_WRITER = TEXT + 0x660         # real 0x12E5E0 bytes (relocated)
STAGE_B = TEXT + 0x680             # second out: NDM business request (our bytes)
HELPER_WORDS = [
    0xE92D41F0,          # +0x00 real 0x12E514 push {r4,r5,r6,r7,r8,lr}
    0xE1A05000,          # +0x04 mov r5, r0   (caller out pointer)
    0xE1A06002,          # +0x08 mov r6, r2   (name length)
    0xE1A07003,          # +0x0C mov r7, r3   (flags)
    0xEE1D4F70,          # +0x10 mrc p15,0,r4,c13,c0,3
    0xE59F0038,          # +0x14 ldr r0,[pc,#0x38] -> +0x54 = 0x00050100
    0xE2844080,          # +0x18 add r4,#0x80
    0xE2842004,          # +0x1C add r2,r4,#4
    0xE5840000,          # +0x20 str r0,[r4]
    0xE1A00002,          # +0x24 mov r0,r2
    0xEB00000C,          # +0x28 bl NAME_WRITER (real bl, relocated displacement)
    0xE59F0024,          # +0x2C ldr r0,[pc,#0x24] -> +0x54+4 = SRV_SLOT address
    0xE1C460FC,          # +0x30 strd r6,r7,[r4,#0xC]
    0xE5900000,          # +0x34 ldr r0,[r0]  the real srv session handle
    0xEF000032,          # +0x38 svc #0x32    GSH trap (deferred transaction)
    0xE2101102,          # +0x3C ands r1,r0,#0x80000000
    0x4A000002,          # +0x40 bmi +0x50
    0xE594000C,          # +0x44 ldr r0,[r4,#0xC]  reply word 3 = new handle
    0xE5850000,          # +0x48 str r0,[r5]       guest stores it itself
    0xE5940004,          # +0x4C ldr r0,[r4,#4]    reply word 1 = service Result
    0xE8BD81F0,          # +0x50 pop {r4,r5,r6,r7,r8,pc}
]
NAME_WRITER_WORDS = [
    0xE5912000,          # ldr r2,[r1]
    0xE5913004,          # ldr r3,[r1,#4]
    0xE5802000,          # str r2,[r0]
    0xE5803004,          # str r3,[r0,#4]
    0xE12FFF1E,          # bx lr
]
MARKER_TRAP = TEXT + 0x35C       # independent marker stop (Thumb svc #0x7F)
BIZ_TRAP = TEXT + 0x6B0          # SVC32 NDM business request (fail-closed)
SETUP = TEXT + 0x350             # Thumb argument setup for the REAL helper
STAGE_B_WORDS = [
    0xE92D4010,          # +0x00 push {r4,lr}
    0xEE1D4F70,          # +0x04 mrc p15,0,r4,c13,c0,3
    0xE2844080,          # +0x08 add r4,#0x80
    0xE59F002C,          # +0x0C ldr r0,=0x00010042 (literal at +0x40)
    0xE5840000,          # +0x10 str r0,[r4]
    0xE59F0028,          # +0x14 ldr r0,=0x00010002 (literal at +0x44)
    0xE5840004,          # +0x18 str r0,[r4,#4]
    0xE3A00000,          # +0x1C mov r0,#0
    0xE5840008,          # +0x20 str r0,[r4,#8]
    0xE584000C,          # +0x24 str r0,[r4,#12]
    0xE59F0018,          # +0x28 ldr r0,=NDM_SLOT (literal at +0x48)
    0xE5900000,          # +0x2C ldr r0,[r0]  the REAL handle the helper stored
    0xEF000032,          # +0x30 svc #0x32    BIZ trap (must fail closed)
    0xE8BD8010,          # +0x34 pop {r4,pc} (never reached)
]
def generated_body(*, business: bool = False) -> bytes:
    """The accepted Group guest plus the REAL relocated srv helper.

    ``business=False`` stops at the independent Thumb marker (``svc #0x7F``);
    ``business=True`` chains the helper's real return into a second out that
    sends one NDM business request on the handle the guest itself stored.
    """
    body = bytearray(base.generated_body())
    body[NDM_NAME - TEXT:NDM_NAME - TEXT + 8] = b'ndm:u\0\xff\xff'
    for index, word in enumerate(HELPER_WORDS):
        struct.pack_into('<I', body, NDM_ARM - TEXT + index * 4, word)
    # Only these two words are test-side: the relocated literal pointer (the real
    # helper would load a firmware global) and the relocated `bl` displacement.
    struct.pack_into('<II', body, NDM_ARM - TEXT + 0x54, 0x00050100, SRV_SLOT)
    for index, word in enumerate(NAME_WRITER_WORDS):
        struct.pack_into('<I', body, NAME_WRITER - TEXT + index * 4, word)
    for index, word in enumerate(STAGE_B_WORDS):
        struct.pack_into('<I', body, STAGE_B - TEXT + index * 4, word)
    struct.pack_into('<III', body, STAGE_B - TEXT + 0x40, 0x00010042, 0x00010002, NDM_OUT)
    # The accepted stub's SC_HELPER literal moves from 0x31C to 0x338 so that the
    # post-cycle trampoline can live at 0x316 (test-side only).
    struct.pack_into('<H', body, 0x2FA, 0x4D0F)     # ldr r5,[pc,#0x3C] -> 0x338
    struct.pack_into('<I', body, 0x338, base.SC_HELPER)
    struct.pack_into('<H', body, 0x316, 0x4D06)     # ldr r5,[pc,#6 words] -> 0x330
    struct.pack_into('<H', body, 0x318, 0x47A8)     # blx r5 (Thumb SETUP)
    struct.pack_into('<I', body, 0x330, SETUP | 1)   # Thumb entry (bit0 selects Thumb)
    # Thumb SETUP: the real helper's documented arguments, then call it.
    struct.pack_into('<H', body, SETUP - TEXT + 0x00, 0x4806)   # ldr r0,[pc,#6 words]
    struct.pack_into('<H', body, SETUP - TEXT + 0x02, 0x4907)   # ldr r1,[pc,#7 words]
    struct.pack_into('<H', body, SETUP - TEXT + 0x04, 0x2205)   # movs r2,#5
    struct.pack_into('<H', body, SETUP - TEXT + 0x06, 0x2300)   # movs r3,#0
    struct.pack_into('<H', body, SETUP - TEXT + 0x08, 0x4D06)   # ldr r5,[pc,#6 words]
    struct.pack_into('<H', body, SETUP - TEXT + 0x0A, 0x47A8)   # blx r5 (ARM helper)
    if business:
        struct.pack_into('<H', body, 0x35C, 0x4D06)  # ldr r5,[pc,#6 words] -> 0x378
        struct.pack_into('<H', body, 0x35E, 0x47A8)  # blx r5 (stage B)
        struct.pack_into('<H', body, 0x360, 0xDF7F)  # marker (never reached)
    else:
        struct.pack_into('<H', body, 0x35C, 0xDF7F)  # independent marker stop
    struct.pack_into('<IIII', body, SETUP - TEXT + 0x1C, NDM_OUT, NDM_NAME, NDM_ARM, STAGE_B)
    return bytes(body)


class NdmPreseedRunner(base.PreseedRunner):
    """Disclosed fixture: accepted pre-seed + ONE real bound srv: session."""

    def setup(self):
        super().setup()
        kernel = self.kernel
        assert kernel is not None and kernel.handles is not None
        srv = connect_srv(kernel)
        self.srv_session = srv
        self.uc.mem_write(SRV_SLOT, struct.pack('<I', srv.handle))


def _peer_fault(manager, kind: str) -> str:
    """Replace/tamper ONE real peer root; returns what was done (for the record)."""
    import copy as copy_module

    single = [tid for tid, wait in manager.waits.items()
              if not getattr(wait, 'backings', None)]
    group = [tid for tid, wait in manager.waits.items()
             if getattr(wait, 'backings', None)]
    if kind == 'peer_ctx_clone':
        if not single:
            return 'no_single_peer'
        tid = single[0]
        manager.contexts[tid] = copy_module.copy(manager.contexts[tid])
        return f'contexts[{tid}] replaced by an equal clone; wait.context untouched'
    if not group:
        return 'no_group_peer'
    tid = group[0]
    wait = manager.waits[tid]
    backing = wait.backings[1] if len(wait.backings) > 1 else wait.backings[0]
    table = manager.backing_waiters.get(backing)
    if table is None:
        return 'no_reverse_table'
    if kind == 'peer_waiters_copy':
        manager.backing_waiters[backing] = dict(table)
        return 'backing_waiters[b] replaced by an equal dict copy; backing unchanged'
    if kind == 'peer_foreign_wait':
        table[tid] = copy_module.copy(wait)
        return 'inner dict member replaced by an equal-value foreign WaitState'
    if kind == 'peer_member_deleted':
        table.pop(tid, None)
        return 'inner dict member deleted for the group waiter'
    if kind == 'peer_wrong_index':
        manager.backing_waiters[wait.backings[0]] = dict(table)
        return 'inner table re-registered under the wrong member backing'
    return 'unknown_peer_fault'


def run_cli(root: Path, *, service_handles: str = SUPERSET,
            srv_protocol: str = 'app-notifications', business: bool = False,
            fault: str | None = None, stage: str | None = None) -> dict:
    exh = bytearray(make_exheader(text=(TEXT, 1, 0x1000), rodata=(RODATA, 1, 0x40),
                                 data=(DATA, 1, 0x1000), bss=0x60,
                                 kernel_caps=REAL_EXHEADER_KERNEL_CAPS))
    exh[0x20E], exh[0x20F] = 0x34, 0x30
    struct.pack_into('<Q', exh, 0x200, 0x4000000000001)
    exh[0x250:0x360] = EXHEADER.read_bytes()[0x250:0x360]
    (root / 'code').write_bytes(generated_body(business=business))
    (root / 'exheader').write_bytes(bytes(exh))
    (root / 'crs').write_bytes(make_crs([(TEXT, 0x1000, 0), (RODATA, 0x40, 1),
                                        (DATA, 0x1060, 2)], bss_size=0x60))
    flags = list(base.BASE_FLAGS)
    flags[flags.index('--service-handles') + 1] = service_handles
    flags[flags.index('--srv-protocol') + 1] = srv_protocol
    args = ['--code', str(root / 'code'), '--exheader', str(root / 'exheader'),
            '--crs', str(root / 'crs'), '--out', str(root / 'out')] + flags
    out, err = io.StringIO(), io.StringIO()
    captured: dict = {}

    class Capturing(NdmPreseedRunner):
        def setup(self):
            super().setup()
            captured['runner'] = self
            captured['manager'] = self.kernel.thread_manager if self.kernel else None

    import ndm_service_boot as _ndm_boot
    applied: dict = {'fault': None, 'stage': None}

    def checkpoint(name: str) -> None:
        if fault is not None and stage == name:
            manager = captured.get('manager') or getattr(captured.get('runner'), 'kernel', None)
            manager = getattr(manager, 'thread_manager', manager)
            if manager is not None:
                applied['fault'] = _peer_fault(manager, fault)
                applied['stage'] = name

    with (mock.patch.object(code_boot, 'Runner', Capturing),
          mock.patch.object(_ndm_boot, '_checkpoint', side_effect=checkpoint),
          contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)):
        code = code_boot.main(args)
    report_path, trace_path = root / 'out/report.json', root / 'out/trace.json'
    return {'exit': code, 'stdout': out.getvalue(), 'stderr': err.getvalue(),
            'report': json.loads(report_path.read_text()) if report_path.is_file() else None,
            'trace': json.loads(trace_path.read_text()) if trace_path.is_file() else None,
            'trace_sha256': (hashlib.sha256(trace_path.read_bytes()).hexdigest()
                             if trace_path.is_file() else None),
            'runner': captured.get('runner'), 'peer_fault': applied}


class NdmCliPositiveTests(unittest.TestCase):
    def test_real_cli_ndm_move_store_readback_then_marker_stop(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            result = run_cli(root)
            report = result['report']
            assert report is not None
            runner = result['runner']
            assert runner is not None
            code = (root / 'code').read_bytes()
            crs = (root / 'crs').read_bytes()
            code_sha = hashlib.sha256(code).hexdigest()
            crs_sha = hashlib.sha256(crs).hexdigest()
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        # 1) the accepted guest chain still ran (primary cycle + screen 0 + block)
        self.assertEqual(report['apt_screen_capture']['module_field']['commits'], 2)
        self.assertEqual(report['wait_n_block']['transactions'][0]['child']['thread_id'], 3)
        kinds = [t.get('kind') for t in report['mutex_release']['transactions']]
        self.assertEqual(kinds, [None, 'mutex_owner_release_no_waiter',
                                 base.cycle_model.KIND, base.cycle_model.KIND])
        self.assertEqual([op['admission']['mode']
                          for op in report['apt_mutex_reacquire']['operations']],
                         ['legacy63_released_idle', 'primary48_stale_priority',
                          'primary48_stale_priority'])
        # 2) the REAL ndm:u registration happened (lifecycle only)
        service = next(s for s in report['service_handles']['registered_services']
                       if s['service_name'] == 'ndm:u')
        transport = service['transport']
        self.assertEqual(transport['max_sessions'], 6)
        self.assertEqual(transport['active_sessions'], 1)
        self.assertEqual(transport['total_connections'], 1)
        self.assertEqual(transport['server_backend']['type'], 'NdmUserBackend')
        self.assertEqual(transport['server_backend']['commands_implemented'], [])
        self.assertFalse(transport['server_backend']['daemon_state']['initialized'])
        # 3) ONE deferred stopped-engine transaction, driven by the real CPU
        txn, = report['ndm_service']['transactions']
        handle = txn['handle']
        self.assertEqual(txn['kind'], 'ndm_get_service_handle')
        self.assertTrue(txn['committed'])
        self.assertEqual(txn['counters']['active'], [0, 1])
        self.assertEqual(txn['counters']['total'], [0, 1])
        self.assertTrue(txn['counters']['completion_charged_once'])
        self.assertTrue(txn['boundary']['exact_expected_post'])
        self.assertTrue(txn['boundary']['checks']['post_is_expected'])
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
        self.assertFalse(txn['pair']['ndm_session_pid_binding_created'])
        # 4) native truth: the REAL 0x12E514 helper bytes and the guest's own
        #    store/read-back of the handle, then a marker stop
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
        self.assertEqual(store['outptr'], NDM_OUT)
        self.assertEqual(store['value_being_stored'], handle)
        self.assertTrue(store['fresh_readback_at_next_hook']['matches_new_handle'])
        self.assertEqual(observer['instructions'][5]['reply_word1'], 0)
        self.assertFalse(observer['instructions'][5]['pop_execution_claimed'])
        self.assertEqual(observer['instructions'][6]['pc'], MARKER_TRAP)
        self.assertEqual(observer['instructions'][6]['caller_lr_from_guest_stack'], MARKER_TRAP | 1)
        saved = observer['instructions'][6]['saved_registers_on_guest_stack']
        self.assertEqual(saved['lr'], MARKER_TRAP | 1)
        self.assertTrue(saved['readable'])
        self.assertEqual(struct.unpack('<I', bytes(runner.uc.mem_read(NDM_OUT, 4)))[0], handle)
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'svc_unhandled')
        self.assertEqual(execution['stop_detail']['pc'], MARKER_TRAP)
        self.assertEqual(execution['stop_detail']['svc_immediate'], 0x7F)
        # 5) the printer reports the NDM operations without APT fields
        stdout = result['stdout']
        self.assertIn('sm-service ndm:u registered', stdout)
        self.assertIn('ndm:u deferred', stdout)
        self.assertIn('daemon_state_initialized=False', stdout)
        self.assertNotIn('obtained_service', stdout)
        self.assertIsNotNone(result['trace_sha256'])
        self.assertEqual(len(code_sha), 64)
        self.assertEqual(len(crs_sha), 64)
        json.dumps(report)

    def test_real_cli_second_out_sends_ndm_business_rpc_failclosed(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), business=True)
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        txn, = report['ndm_service']['transactions']
        handle = txn['handle']
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(execution['stop_detail']['pc'], BIZ_TRAP)
        self.assertEqual(execution['stop_detail']['service_name'], 'ndm:u')
        self.assertEqual(execution['stop_detail']['reason'], 'ndm_command_unimplemented')
        self.assertFalse(execution['stop_detail']['reply_sent'])
        # the business request went out on the handle the GUEST stored
        self.assertEqual(execution['stop_detail']['session_handle_r0'], handle)
        failure = execution['stop_detail']['ipc_request']['service_failure']
        self.assertTrue(failure['no_error_reply_fabricated'])
        self.assertEqual(failure['implemented_commands'], [])
        backend = next(s for s in report['service_handles']['registered_services']
                       if s['service_name'] == 'ndm:u')['transport']['server_backend']
        self.assertEqual((backend['requests_received'], backend['refused_requests'],
                          backend['replies_sent']), (1, 1, 0))
        self.assertIsNone(backend['daemon_state']['fields'])
        stdout = result['stdout']
        self.assertIn('ndm:u business RPC refused', stdout)
        self.assertIn('ndm:u deferred', stdout)

    def test_old_apt_a_profile_refuses_the_same_ndm_request(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), service_handles='apt-a')
        self.assertEqual(result['stderr'], '')
        self.assertEqual(result['exit'], code_boot.EXIT_EXPECTED_STOP)
        report = result['report']
        assert report is not None
        execution = report['execution']
        self.assertEqual(execution['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(execution['stop_detail']['pc'], GSH_TRAP)
        self.assertEqual(execution['stop_detail']['reason'], 'unsupported_service_backend')
        self.assertFalse(execution['stop_detail']['reply_sent'])
        self.assertEqual(report.get('ndm_service'), None)
        self.assertEqual([s['service_name'] for s in report['service_handles']['registered_services']],
                         ['APT:A'])
        self.assertNotIn('sm-service ndm:u registered', result['stdout'])

    def test_superset_profile_missing_dependency_exits_2_without_a_report(self):
        with tempfile.TemporaryDirectory() as td:
            result = run_cli(Path(td), srv_protocol='register-client')
        self.assertEqual(result['exit'], code_boot.EXIT_TOOL_ERROR)
        self.assertIsNone(result['report'])
        self.assertIn('--srv-protocol', result['stderr'])


if __name__ == '__main__':
    unittest.main()
