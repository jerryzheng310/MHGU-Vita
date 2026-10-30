"""Unit tests for code_boot.py — SYNTHETIC inputs only.

These tests exercise the loader validation and the fail-closed Unicorn hooks
on tiny fabricated exheader/code/static.crs triples built in memory. They are
regression checks for the validators; they are NOT the original-image
execution result (that is a separate run of the CLI on the real files,
reported under docs/evidence/runtime/code-boot/).

The BSS-clear payload reuses the original entry function's instruction bytes
verbatim (extracted from the real image), so the synthetic BSS-write evidence
is a literal clone of the original code.
"""
import struct
import sys
import unittest
from pathlib import Path

import capstone

sys.path.insert(0, str(Path(__file__).resolve().parent))

import code_boot
import cro
import kernel_3ds
import system_3ds
from code_boot import LoaderError, build_layout, parse_exheader

SYN_TEXT = (0x100000, 1, 0x80)
SYN_RODATA = (0x101000, 1, 0x40)
SYN_DATA = (0x102000, 1, 0x100)
SYN_BSS = 0x60
SYN_STACK = 0x10000
SYN_BSS_START = 0x102100
SYN_BSS_END = 0x102160


def make_exheader(text=SYN_TEXT, rodata=SYN_RODATA, data=SYN_DATA,
                  bss=SYN_BSS, stack=SYN_STACK, name=b'synchtest',
                  kernel_caps=None) -> bytes:
    b = bytearray(0x400)
    b[0:len(name)] = name
    struct.pack_into('<3I', b, 0x10, *text)
    struct.pack_into('<I', b, 0x1C, stack)
    struct.pack_into('<3I', b, 0x20, *rodata)
    struct.pack_into('<3I', b, 0x30, *data)
    struct.pack_into('<I', b, 0x3C, bss)
    if kernel_caps is not None:
        assert len(kernel_caps) == 28
        struct.pack_into('<28I', b, 0x370, *kernel_caps)
    return bytes(b)


def make_crs(segments, filesize=None, bss_size=0, name=b'synchtest') -> bytes:
    """Build a minimal valid CRO0 (same contract as tools/mhxx/cro.py).

    cro.parse_cro requires the file to be at least 0x80 + 0x138 = 0x1B8 bytes
    (CRO_HASH_SIZE + CRO_HEADER_SIZE), so the tail is zero-padded and the
    FileSize header field records the padded length.
    """
    name_off = 0x138
    name_pad = (len(name) + 3) & ~3
    seg_off = name_off + name_pad
    n = len(segments)
    total = max(seg_off + 12 * n, 0x1B8)
    hdr = [0] * 46
    hdr[0] = struct.unpack('<I', b'CRO0')[0]
    hdr[4] = total
    hdr[5] = bss_size
    hdr[16] = name_off
    hdr[17] = len(name)
    hdr[18] = seg_off
    hdr[19] = n
    b = bytearray(0x80)
    b += struct.pack('<46I', *hdr)
    assert len(b) == name_off, (len(b), name_off)
    b += name + b'\x00' * (name_pad - len(name))
    for vaddr, size, kind in segments:
        b += struct.pack('<3I', vaddr, size, kind)
    b += b'\x00' * (total - len(b))
    assert len(b) == total, (len(b), total)
    return bytes(b)


def synth_code(payload: bytes) -> bytes:
    """0x3000-byte image: text region @0, rodata region @0x1000, data region @0x2000."""
    buf = bytearray(0x3000)
    buf[0:len(payload)] = payload
    return bytes(buf)


def synth_triple(payload: bytes, **kw) -> tuple[bytes, bytes, bytes]:
    return synth_code(payload), make_exheader(**kw), make_crs(
        [(0x100000, 0x80, 0), (0x101000, 0x40, 1),
         (0x102000, SYN_DATA[2] + SYN_BSS, 2)],
        bss_size=SYN_BSS)


def ARM(w: int) -> bytes:
    return w.to_bytes(4, 'little')

# ARM instruction words assembled with arm-vita-eabi-as and verified with
# objdump/capstone -- NOT hand-guessed. The earlier hand-written encodings
# were wrong: 0xE49F0002 is the post-index `ldr r0,[pc],#2` (which writes
# back to PC and skips the next instruction), and 0xEAF00000 is a huge-
# offset branch, not a self-loop. These constants are the corrected bytes.
SELF_LOOP = 0xeafffffe                      # `b .`  (infinite self-branch)
UNMAPPED_READ = (0xE3A00020, 0xE1A00800,   # mov r0,#0x20; lsl r0,r0,#16  -> 0x200000
                 0xE5900000, 0xE12FFF1E)    # ldr r0,[r0] (unmapped read); bx lr
RODATA_WRITE = (0xE3010010, 0xE1A00400,     # movw r0,#0x1010; lsl r0,r0,#8 -> 0x101000
                0xE5800000, 0xE12FFF1E)     # str r0,[r0] (rodata write); bx lr

# Assembler-generated fixtures for the added regression tests
# (arm-vita-eabi-as + objcopy, verified with capstone -- not hand-guessed):
MODE_STUB = (0xE3010000, 0xE1A00400, 0xE2800051, 0xE12FFF30, SELF_LOOP)
# mov r0,#0x100; lsl r0,r0,#8; add r0,r0,#0x51; blx r0 (->0x100051 thumb); b .
MODE_THUMB_OFFSET = 0x50                    # the thumb stub sits at 0x100050
MODE_THUMB_BX_LR = 0x4770                   # `bx lr` in thumb (2 bytes)
COND_FALSE_SVC = 0x0F000005                 # `svceq #5`: EQ is false while Z=0
LASTBYTE = (0xE301100F, 0xE1A01401, 0xE38110FF, 0xE5D10000, SELF_LOOP)
# build r1=0x100FFF (last byte of the text page); ldrb r0,[r1]; b .

# The original entry BSS-clear function, verbatim from the real image
# (vaddr 0x100024: ldr r0,[pc,#0x14]; ldr r1,[pc,#0x14]; mov r2,#0;
#  cmp r0,r1; strlo r2,[r0],#4; blo -8; bx lr), followed by the two BSS
# literals. Reused byte-for-byte so the synthetic test is a literal clone of
# the original function (only the literal values differ).
REAL_CLEAR_INSTR = bytes.fromhex(
    '14009fe514109fe50020a0e3010050e104208034fcffff3a1eff2fe1')


def clear_function(bss_start: int, bss_end: int) -> bytes:
    return REAL_CLEAR_INSTR + ARM(bss_start) + ARM(bss_end)


def entry_payload(bss_start: int, bss_end: int, fn_base: int = 0x100010) -> bytes:
    """Entry: bl fn_base; b .; padding; clear function + literals."""
    text_base = 0x100000
    bl_off = (fn_base - text_base - 8) // 4
    fn_off = fn_base - text_base
    return (ARM(0xEB000000 + bl_off) + ARM(SELF_LOOP)
            + b'\x00' * (fn_off - 8) + clear_function(bss_start, bss_end))


class LoaderValidationTests(unittest.TestCase):
    """Loader rejects corrupted hash/layout; accepts the valid synthetic triple."""

    def _load(self, payload, **kw):
        code, exh, crs = synth_triple(payload, **kw)
        return build_layout(code, parse_exheader(exh),
                            cro.parse_cro('/synth.crs', crs), None)

    def test_accepts_valid_synthetic(self):
        lay = self._load(ARM(0xEAF00000))
        self.assertEqual(lay['bss']['start'], SYN_BSS_START)
        self.assertEqual(lay['bss']['end'], SYN_BSS_END)
        self.assertEqual(lay['stack']['start'], 0x103000)

    def test_rejects_wrong_expected_hash(self):
        code, exh, crs = synth_triple(ARM(0xEAF00000))
        with self.assertRaises(LoaderError):
            build_layout(code, parse_exheader(exh),
                         cro.parse_cro('/synth.crs', crs), 'ab' * 32)

    def test_rejects_bad_exheader_size(self):
        code, exh, crs = synth_triple(ARM(0xEAF00000))
        with self.assertRaises(LoaderError):
            parse_exheader(exh[:-16])  # truncated exheader
        with self.assertRaises(LoaderError):
            build_layout(code, parse_exheader(exh + b'\x00' * 16),
                         cro.parse_cro('/synth.crs', crs), None)

    def test_rejects_segment_overlap(self):
        # data placed at the text address: breaks contiguous region tiling.
        with self.assertRaises(LoaderError):
            self._load(ARM(0xEAF00000), data=(0x100000, 1, 0x100))

    def test_rejects_bad_page_span(self):
        # text size larger than its page count allows.
        with self.assertRaises(LoaderError):
            self._load(ARM(0xEAF00000), text=(0x100000, 1, 0x2000))

    def test_rejects_nonminimal_page_count(self):
        # size 0x80 with 2 pages: the exheader must not over-declare pages.
        with self.assertRaises(LoaderError):
            self._load(ARM(0xEAF00000), text=(0x100000, 2, 0x80),
                       rodata=(0x102000, 1, 0x40), data=(0x103000, 1, 0x100))

    def test_rejects_crs_bss_mismatch(self):
        code, exh, _ = synth_triple(ARM(0xEAF00000))
        bad_crs = make_crs([(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                            (0x102000, 0x100, 2)])  # data seg without BSS tail
        with self.assertRaises(LoaderError):
            build_layout(code, parse_exheader(exh),
                         cro.parse_cro('/synth.crs', bad_crs), None)


class FailClosedHookTests(unittest.TestCase):
    """Synthetic execution: each platform boundary stops, registers preserved."""

    def _run(self, payload, max_instructions=200, **kw):
        code, exh, crs = synth_triple(payload, **kw)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64)
        return runner.run()

    def test_svc_stops_first_registers_unchanged(self):
        payload = ARM(0xE3A00001) + ARM(0xEF000013) + ARM(0xE12FFF1E)
        r = self._run(payload)
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['instruction_count'], 2)
        self.assertEqual(r['registers_at_stop']['r0'], 1)
        self.assertEqual(r['pc_at_stop'], 0x100004)
        self.assertEqual(r['stop_detail']['op_str'], '#0x13')
        # Launch state asserted from the actual engine reads, not a constant:
        # USER mode (0x10), ARM (T=0), and the SP survives CPSR setup.
        cfg = r['initial_configured']
        self.assertEqual(cfg['mode'], 0x10)
        self.assertEqual(cfg['t_bit'], 0)
        first = r['first_instruction_observed']
        self.assertEqual(first['mode'], 0x10)
        self.assertEqual(first['t_bit'], 0)
        self.assertEqual(first['sp'], cfg['sp'])
        self.assertEqual(cfg['sp'], 0x113000)  # synthetic stack end
        self.assertEqual(r['mode_at_stop'], 'arm')

    def test_cp15_mrrc_stops(self):
        # The real game's coprocessor instruction (mrrc p1, #0xe, pc, r0, c3).
        payload = bytes.fromhex('e3f150ec') + ARM(0xE12FFF1E)
        r = self._run(payload)
        self.assertEqual(r['stop_category'], 'cp15_coproc_access')
        self.assertEqual(r['instruction_count'], 1)
        self.assertEqual(r['pc_at_stop'], 0x100000)

    def test_unmapped_read_stops(self):
        # mov/lsl build 0x200000 (unmapped) in r0; ldr r0,[r0] derefs it.
        payload = b''.join(ARM(w) for w in UNMAPPED_READ)
        r = self._run(payload)
        self.assertEqual(r['stop_category'], 'unmapped_access')
        self.assertEqual(r['stop_detail']['addr'], 0x200000)
        self.assertEqual(r['pc_at_stop'], 0x100008)

    def test_write_to_rodata_stops(self):
        # movw/lsl build 0x101000 (rodata) in r0; str r0,[r0] writes it.
        payload = b''.join(ARM(w) for w in RODATA_WRITE)
        r = self._run(payload)
        self.assertEqual(r['stop_category'], 'permission_violation')

    def test_budget_stop(self):
        r = self._run(ARM(SELF_LOOP), max_instructions=100)
        self.assertEqual(r['stop_category'], 'stopped_budget')
        self.assertEqual(r['instruction_count'], 100)

    def test_ring_and_events_bounded(self):
        # (a) Boundedness: the entry self-loop emits far more events than the
        #     cap, so the ring and the event list must stay bounded. The early
        #     call/return events are legitimately evicted by the loop -- that is
        #     the intended bounded-ring behavior, not a defect.
        r = self._run(entry_payload(SYN_BSS_START, SYN_BSS_END), max_instructions=600)
        self.assertEqual(r['stop_category'], 'stopped_budget')
        self.assertEqual(len(r['trace_ring_decoded']), 16)   # ring capped
        self.assertLessEqual(len(r['events']), 64)           # event list capped
        self.assertGreater(len(r['events']), 0)              # events are recorded
        # (b) Call/return tracking: a small non-looping bl -> bx lr payload keeps
        #     the early events in the bounded list. bl sets LR to the return
        #     address, so bx lr is correctly inferred as a return.
        small = (ARM(0xEB000002) + ARM(0) + ARM(0) + ARM(0)
                 + ARM(0xE12FFF1E))
        r2 = self._run(small, max_instructions=20)
        kinds = [e['kind'] for e in r2['events']]
        self.assertIn('call', kinds)
        self.assertIn('return_inferred', kinds)


class ModeAndInitialStateTests(unittest.TestCase):
    """Regression: real T-bit/mode tracking, host-synthesized USER initial
    state, conditional-gated SVC, and no false page-boundary faults."""

    def _run(self, payload, max_instructions=200, **kw):
        code, exh, crs = synth_triple(payload, **kw)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64)
        return runner.run()

    def test_user_mode_initial_banked_sp_not_lost(self):
        r = self._run(ARM(SELF_LOOP), 50)
        cfg = r['initial_configured']
        first = r['first_instruction_observed']
        self.assertEqual(cfg['mode'], 0x10)          # USER, not SVC (0x13)
        self.assertEqual(cfg['t_bit'], 0)            # ARM, not Thumb
        self.assertEqual(cfg['sp'], 0x113000)        # synthetic stack end
        # The SP written after the CPSR mode switch must be what the first
        # executed instruction actually sees (no banked-SP loss).
        self.assertEqual(first['sp'], cfg['sp'])
        self.assertEqual(first['cpsr'], cfg['cpsr'])
        self.assertEqual(first['t_bit'], 0)

    def test_conditional_false_svc_does_not_stop(self):
        # svceq #5 is false while Z=0, so it must not be reported as a
        # boundary; execution continues into the self-loop until budget.
        payload = ARM(COND_FALSE_SVC) + ARM(SELF_LOOP)
        r = self._run(payload, 40)
        self.assertEqual(r['stop_category'], 'stopped_budget')
        self.assertEqual(r['instruction_count'], 40)

    def test_arm_thumb_arm_mode_tracking(self):
        # ARM blx to a thumb stub at 0x100050, which bx lr's back to the ARM
        # self-loop. The real T bit must be observed at each hook and recorded
        # in the trace. A large ring keeps the single thumb entry from being
        # evicted by the self-loop, so the trace itself shows the T bit flip.
        payload = (b''.join(ARM(w) for w in MODE_STUB)
                   + b'\x00' * (MODE_THUMB_OFFSET - 4 * len(MODE_STUB))
                   + MODE_THUMB_BX_LR.to_bytes(2, 'little'))
        code, exh, crs = synth_triple(payload)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, 60, 128, 128)
        r = runner.run()
        self.assertEqual(r['mode_transitions'], 2)   # ARM->thumb->ARM observed
        thumb_entries = [e for e in r['trace_ring_decoded']
                         if e['t_bit'] == 1 and e['pc'] == 0x100050]
        self.assertTrue(thumb_entries)               # the trace shows the T bit
        self.assertEqual(thumb_entries[0]['mnemonic'], 'bx')
        self.assertEqual(thumb_entries[0]['mode'], 'thumb')
        self.assertEqual(r['mode_at_stop'], 'arm')   # back in ARM at the loop

    def test_read_last_byte_of_page_no_false_positive(self):
        # A 1-byte ldrb of the very last byte of the text page (0x100FFF) is a
        # legitimate in-region access; it must not be reported as unmapped.
        r = self._run(b''.join(ARM(w) for w in LASTBYTE), 40)
        self.assertNotEqual(r['stop_category'], 'unmapped_access')
        self.assertEqual(r['stop_category'], 'stopped_budget')


class BssClearHookTests(unittest.TestCase):
    """The verbatim BSS-clear clone: hook must attribute exactly the guest stores."""

    def test_bss_clear_stats_match_exheader_range(self):
        r = self._run_payload(entry_payload(SYN_BSS_START, SYN_BSS_END))
        b = r['bss_write_stats']
        self.assertEqual(b['write_count'], 24)                # 0x60 bytes / 4
        self.assertEqual(b['min_write_addr'], SYN_BSS_START)
        self.assertEqual(b['max_write_end'], SYN_BSS_END)
        self.assertEqual(b['zero_bytes_written'], 0x60)
        self.assertEqual(b['nonzero_bytes_written'], 0)
        self.assertEqual(b['covered_bytes'], 0x60)
        self.assertTrue(b['coverage_matches_exheader_range'])
        self.assertEqual(r['segment_write_bytes']['bss'], 0x60)
        # The 0x200 padding bytes of the data page after BSS must stay untouched.
        self.assertEqual(r['segment_write_bytes']['data'], 0)

    def _run_payload(self, payload, max_instructions=600):
        code, exh, crs = synth_triple(payload)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64)
        return runner.run()


class Svc21WrapperAbiTests(unittest.TestCase):
    """The verbatim original CreateAddressArbiter wrapper runs through the
    in-scope HLE. The HLE sets R0=Result and R1=Handle in the register file,
    but the ORIGINAL guest wrapper performs the store through the output
    pointer -- the HLE never writes the outptr itself. Regression fixture built
    from the real wrapper bytes (extracted from the original .code at 0x12b110
    and verified byte-for-byte)."""

    # Original wrapper at 0x12b110, verbatim (verified against the real .code):
    #   0x12b110 str r0,[sp,#-4]!   push the caller's output pointer
    #   0x12b114 svc #0x21          (no kernel input)
    #   0x12b118 ldr r2,[sp]        r2 = the output pointer the wrapper saved
    #   0x12b11c str r1,[r2]        the GUEST stores the handle through outptr
    #   0x12b120 add sp,#4
    #   0x12b124 bx lr
    WRAPPER = bytes.fromhex(
        '04002de5'   # str r0, [sp, #-4]!
        '210000ef'   # svc #0x21
        '00209de5'   # ldr r2, [sp]
        '001082e5'   # str r1, [r2]
        '04d08de2'   # add sp, #4
        '1eff2fe1')  # bx lr

    WRAPPER_PC = 0x100040          # where the wrapper sits in the synthetic text page
    CALLER_PC = 0x100000           # entry = text base
    BL_PC = 0x100004               # the bl instruction is the 2nd word of the caller
    OUTPTR = 0x102010              # a data-segment address the caller passes as r0

    def _payload(self):
        # Caller at 0x100000 (the entry): ldr r0,[pc,#8] loads the literal at
        # 0x100010 (the outptr); bl the wrapper; then loop. The bl offset is
        # computed relative to the bl instruction's own PC (0x100004), so it
        # lands on the wrapper's FIRST instruction (str r0,[sp,#-4]!), not the
        # svc. The literal and the wrapper are placed so the bl reaches 0x100040.
        bl_off = (self.WRAPPER_PC - self.BL_PC - 8) // 4
        caller = (ARM(0xE59F0008)                  # ldr r0, [pc, #8] -> [0x100010]
                  + ARM(0xEB000000 + bl_off)        # bl wrapper
                  + ARM(SELF_LOOP)                  # b .
                  + ARM(0)                          # pad
                  + ARM(self.OUTPTR)                # literal: the outptr
                  + b'\x00' * (0x40 - 5 * 4))      # pad up to offset 0x40
        return caller + self.WRAPPER

    def _run(self, max_instructions=200):
        code, exh, crs = synth_triple(self._payload())
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64,
                                   kernel_3ds.Kernel3DS('minimal-arbiter'))
        return runner.run()

    def test_wrapper_store_through_is_guest_not_hle(self):
        r = self._run()
        # The svc was HANDLED (not a platform stop); the caller then loops
        # until the instruction budget is exhausted.
        self.assertEqual(r['stop_category'], 'stopped_budget')
        self.assertEqual(len(r['handled_svcs']), 1)
        hs = r['handled_svcs'][0]
        self.assertEqual(hs['svc_number'], '0x21')
        self.assertEqual(hs['result'], 0)
        handle = hs['handle']
        self.assertEqual(handle, 1)
        # The HLE set R0=Result and R1=Handle in the register file at the svc.
        self.assertEqual(hs['registers_after']['r0'], 0)
        self.assertEqual(hs['registers_after']['r1'], handle)
        # The outptr store-through was performed by the ORIGINAL guest wrapper:
        # the only write of `handle` to the outptr comes from the wrapper's
        # `str r1,[r2]` at WRAPPER_PC+12 -- not from any HLE memory write.
        obs = {o['address']: o for o in r['guest_store_observations']}
        self.assertIn(self.OUTPTR, obs)
        self.assertTrue(obs[self.OUTPTR]['store_observed'])
        ms = obs[self.OUTPTR]['matching_store']
        self.assertEqual(ms['value'], handle)
        self.assertEqual(ms['pc'], self.WRAPPER_PC + 12)
        # The static global (0xd41058) is not mapped in the synthetic image, so
        # its store is honestly reported as not observed (no host write fakes it).
        self.assertIn(code_boot.GLOBAL_ARBITER_HANDLE_ADDR, obs)
        self.assertFalse(obs[code_boot.GLOBAL_ARBITER_HANDLE_ADDR]['store_observed'])


# The original TPIDRURO reader function, verbatim instruction bytes from the
# real .code at 0x12ab7c (report-verified):
#   700f1dee  mrc p15,#0,r0,c13,c0,#3   (TPIDRURO)
#   04109fe5  ldr r1,[pc,#4]
#   040081e5  str r0,[r1,#4]
#   1eff2fe1  bx lr
REAL_MRC_FUNC_INSTR = bytes.fromhex('700f1dee04109fe5040081e51eff2fe1')
REAL_MRC_LITERAL = 0x00d3f574  # the real literal-pool word at 0x12ab8c

# Assembler-generated coprocessor fixtures (arm-none-eabi-as, verified with
# capstone) -- each is a distinct transfer the whitelist must still stop:
FX_MCR_SAME_REG = bytes.fromhex('700f0dee')   # mcr p15,#0,r0,c13,c0,#3 (write)
FX_MRC_OPC2_2 = bytes.fromhex('500f1dee')     # mrc p15,#0,r0,c13,c0,#2
FX_MRC_P14 = bytes.fromhex('700e1dee')        # mrc p14,#0,r0,c13,c0,#3
FX_MRRC = bytes.fromhex('0d0f51ec')           # mrrc p15,#0,r0,r1,c13
FX_TLS_UNINIT_READ = (bytes.fromhex('700f1dee'),
                      bytes.fromhex('101090e5'),  # ldr r1,[r0,#0x10]
                      ARM(SELF_LOOP))
FX_TLS_WRITE_THEN_READ = (bytes.fromhex('700f1dee'),
                          bytes.fromhex('100080e5'),  # str r0,[r0,#0x10]
                          bytes.fromhex('101090e5'),  # ldr r1,[r0,#0x10]
                          ARM(SELF_LOOP))
FX_TLS_SLOT1_READ = (bytes.fromhex('700f1dee'),
                     bytes.fromhex('001290e5'),  # ldr r1,[r0,#0x200]
                     ARM(SELF_LOOP))
FX_TLS_SLOT1_WRITE = (bytes.fromhex('700f1dee'),
                      bytes.fromhex('000280e5'),  # str r0,[r0,#0x200]
                      ARM(SELF_LOOP))
# A 4-byte read at slot0+0x1fe: 2 bytes are the last bytes of the main
# thread's slot, 2 bytes are slot 1 (mapped with the page, never allocated).
# `ldr r1,[r0,#0x1fe]` == fe1190e5, arm-none-eabi-as + capstone verified.
FX_TLS_SPLIT_SLOT_END = (bytes.fromhex('700f1dee'),
                         bytes.fromhex('fe1190e5'),
                         ARM(SELF_LOOP))
# A 4-byte read starting 2 bytes BELOW the mapped TLS page; the same bytes
# also cross into slot 0. This is a real engine unmapped fault, not a TLS
# classification: the page starts at the slot base.
FX_TLS_BELOW_PAGE_READ = (bytes.fromhex('700f1dee'),
                          bytes.fromhex('021010e5'),  # ldr r1,[r0,#-2]
                          ARM(SELF_LOOP))


class ThreadContextMrcTests(unittest.TestCase):
    """kernel-tls: the ORIGINAL mrc p15,#0,r0,c13,c0,#3 executes on the CPU.

    The whitelist matches the decoded CP15 operands (cop/opc1/CRn/CRm/opc2),
    never the PC, and never writes R0: the engine's register file after the
    MRC is what the assertions read. TLS slot bytes count as initialized only
    where the guest actually stored them; anything else stops."""

    TLS_BASE = kernel_3ds.TLS_DEFAULT_PAGE_BASE  # 0x1ff82000, free in the synthetic layout

    def _kernel(self):
        k = kernel_3ds.Kernel3DS('minimal-arbiter', thread_context='kernel-tls')
        k.allocate_main_thread([])  # no overlap with the synthetic layout
        return k

    def _run(self, payload, kernel, max_instructions=200):
        code, exh, crs = synth_triple(payload)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64, kernel)
        return runner, runner.run()

    def test_baseline_without_thread_context_stops_at_mrc(self):
        # No thread context: the same real MRC byte is a fail-closed stop,
        # exactly as in the pre-TLS baseline (regression guard).
        k = kernel_3ds.Kernel3DS('minimal-arbiter')
        payload = REAL_MRC_FUNC_INSTR + ARM(REAL_MRC_LITERAL)
        _, r = self._run(payload, k)
        self.assertEqual(r['stop_category'], 'cp15_coproc_access')
        self.assertEqual(r['stop_detail']['pc'], 0x100000)
        self.assertEqual(r['stop_detail']['bytes'], '700f1dee')
        self.assertIsNone(r['thread_context'])

    def test_mrc_executes_natively_and_guest_stores_tls_base(self):
        # Caller at 0x100000: bl the function at 0x100020; loop. The function
        # is the real 0x12ab7c function with its literal-pool word pointing at
        # 0x10200c, so the ORIGINAL `str r0,[r1,#4]` lands on 0x102010 in the
        # synthetic data segment. The instruction bytes are verbatim.
        fn_off = 0x20
        # ARM `bl` is PC-relative to the instruction address + 8, so the
        # encoded offset for a target at 0x100000+fn_off is (fn_off-8)/4.
        bl_off = (fn_off - 8) // 4
        caller = (ARM(0xEB000000 + bl_off) + ARM(SELF_LOOP)
                  + b'\x00' * (fn_off - 8)
                  + REAL_MRC_FUNC_INSTR
                  + ARM(0x10200c))  # patched literal: store lands on 0x102010
        k = self._kernel()
        runner, r = self._run(caller, k)
        # The function ran past the MRC and returned; the caller loops.
        self.assertEqual(r['stop_category'], 'stopped_budget')
        tc = r['thread_context']
        self.assertIsNotNone(tc)
        self.assertEqual(tc['slot_base'], self.TLS_BASE)
        # CP15 readback at setup equals the value we programmed.
        cp = tc['cpreg_setup_readback']
        self.assertEqual(cp['written'], self.TLS_BASE)
        self.assertEqual(cp['readback'], self.TLS_BASE)
        self.assertTrue(cp['readback_matches_written'])
        # The ORIGINAL MRC executed on the CPU: R0 read back from the register
        # file at the following instruction equals the TLS base. Neither the
        # host wrote R0 nor was the instruction skipped.
        me = tc['mrc_native_execution']
        self.assertIsNotNone(me)
        self.assertEqual(me['mrc_pc'], 0x100020)
        self.assertEqual(me['r0_after'], self.TLS_BASE)
        self.assertTrue(me['r0_matches_tls_base'])
        self.assertEqual(me['destination_register'], 'r0')
        self.assertEqual(me['value_after'], self.TLS_BASE)
        self.assertEqual(me['fields']['crn'], 13)
        self.assertEqual(me['fields']['opc2'], 3)
        self.assertEqual(me['fields']['opc1'], 0)
        # The bit-field decode and Capstone's rendered operands agree.
        self.assertEqual(me['capstone_operands']['rd'], me['fields']['rd'])
        self.assertEqual(me['capstone_operands']['op_str'], 'p15, #0, r0, c13, c0, #3')
        # The guest's own `str r0,[r1,#4]` stored that CPU-produced value: the
        # patched literal makes the store land at 0x102010 in the synthetic
        # data segment. That address is not one of the original image's static
        # watched globals (the synthetic layout has no 0xd3f578), so the
        # observation is taken from the VM's own memory after the run plus the
        # engine's data-segment write accounting -- the host never writes guest
        # memory, so only the guest's str can have produced this value.
        stored = struct.unpack('<I', bytes(runner.uc.mem_read(0x102010, 4)))[0]
        self.assertEqual(stored, self.TLS_BASE)
        self.assertGreaterEqual(r['segment_write_bytes']['data'], 4)
        # No fabricated watch entry for the real-image global.
        self.assertNotIn(code_boot.TLS_BASE_GLOBAL_ADDR,
                         [o['address'] for o in r['guest_store_observations']])
        # No TLS byte was read, so the slot mask is still empty.
        self.assertEqual(tc['initialized_bytes'], 0)

    def test_other_coprocs_still_stop_with_thread_context(self):
        for label, ins in (('mcr same register', FX_MCR_SAME_REG),
                            ('mrc opc2=2', FX_MRC_OPC2_2),
                            ('mrc p14', FX_MRC_P14),
                            ('mrrc', FX_MRRC)):
            with self.subTest(instruction=label):
                k = self._kernel()
                _, r = self._run(ins + ARM(0), k)
                self.assertEqual(r['stop_category'], 'cp15_coproc_access')
                self.assertEqual(r['stop_detail']['pc'], 0x100000)
                self.assertIsNone(r['thread_context']['mrc_native_execution'])

    def test_uninitialized_tls_read_stops(self):
        # MRC (whitelisted, executes) then the CPU reads TLS+0x10, which the
        # guest never wrote: engine zeros are not initialized content.
        k = self._kernel()
        _, r = self._run(b''.join(FX_TLS_UNINIT_READ), k)
        self.assertEqual(r['stop_category'], 'tls_uninitialized_read')
        d = r['stop_detail']
        self.assertEqual(d['addr'], self.TLS_BASE + 0x10)
        self.assertEqual(d['size'], 4)
        self.assertEqual(d['tls_offset'], 0x10)

    def test_guest_written_tls_field_is_readable(self):
        # MRC, then the guest stores the TLS base at TLS+0x10 and reads it
        # back: the read covers only guest-written bytes, so it must NOT stop.
        k = self._kernel()
        _, r = self._run(b''.join(FX_TLS_WRITE_THEN_READ), k, 40)
        self.assertEqual(r['stop_category'], 'stopped_budget')
        tc = r['thread_context']
        self.assertEqual(tc['initialized_bytes'], 4)
        self.assertEqual(tc['initialized_range_bytes'], [['0x10', '0x14']])
        # The read-back value in R1 is what the CPU fetched from the
        # guest-written TLS bytes -- equal to the TLS base the guest stored.
        self.assertEqual(r['registers_at_stop']['r1'], self.TLS_BASE)

    def test_unallocated_slot_read_stops(self):
        # TLS+0x200 is slot 1 of the page: mapped, but never allocated to the
        # main thread. The page being mapped does not license it.
        k = self._kernel()
        _, r = self._run(b''.join(FX_TLS_SLOT1_READ), k)
        self.assertEqual(r['stop_category'], 'tls_unallocated_slot_read')
        self.assertEqual(r['stop_detail']['addr'], self.TLS_BASE + 0x200)

    def test_unallocated_slot_write_stops(self):
        k = self._kernel()
        _, r = self._run(b''.join(FX_TLS_SLOT1_WRITE), k)
        self.assertEqual(r['stop_category'], 'tls_unallocated_slot_write')
        self.assertEqual(r['stop_detail']['addr'], self.TLS_BASE + 0x200)

    def test_cross_slot_access_stops(self):
        # A 4-byte read straddling the slot END (slot0+0x1fe..slot0+0x202)
        # touches slot 1: stop, not a silent zero-read. The ldr bytes are
        # assembler-generated (arm-none-eabi-as `ldr r1,[r0,#0x1fe]`) and
        # verified with capstone -- not a hand-guessed encoding.
        k = self._kernel()
        _, r = self._run(b''.join(FX_TLS_SPLIT_SLOT_END), k)
        self.assertEqual(r['stop_category'], 'tls_unallocated_slot_read')
        self.assertEqual(r['stop_detail']['addr'], self.TLS_BASE + 0x1fe)
        self.assertEqual(r['stop_detail']['size'], 4)

    def test_read_below_page_is_a_real_unmapped_fault(self):
        # slot0-2 .. slot0+2 crosses the START of the mapped TLS page. The
        # first two bytes are unmapped guest memory, so the engine's own fault
        # hook reports it; the host does not reclassify it as a TLS read.
        k = self._kernel()
        _, r = self._run(b''.join(FX_TLS_BELOW_PAGE_READ), k)
        self.assertEqual(r['stop_category'], 'unmapped_access')
        self.assertEqual(r['stop_detail']['kind'], 'read')
        self.assertEqual(r['stop_detail']['addr'], self.TLS_BASE - 2)


# Original .code bytes at vaddr 0x12d660..0x12d668 (file_off 0x2d660,
# verified in the read-only reference report and the query-memory evidence):
#   0304a0e3  mov r0, #0x03000000
#   100ae1ee  vmsr fpscr, r0
#   1eff2fe1  bx lr
# The synthetic payload keeps these original words verbatim and replaces the
# final `bx lr` (which would return to the host LR=0) with an assembler-
# generated self-loop so the run has a bounded continuation.
ORIGINAL_MOV_FPSCR_R0 = bytes.fromhex('0304a0e3')
ORIGINAL_VMSR_FPSCR = bytes.fromhex('100ae1ee')
ORIGINAL_FP_TAIL_BX_LR = bytes.fromhex('1eff2fe1')
FP_VMSR_PAYLOAD = ORIGINAL_MOV_FPSCR_R0 + ORIGINAL_VMSR_FPSCR + ARM(SELF_LOOP)


class FpContextTests(unittest.TestCase):
    """Explicit ARM11 CPU model + opt-in FP launch policy.

    The fixture is the ORIGINAL .code sequence at 0x12d660 (mov r0,#0x03000000;
    vmsr fpscr,r0; bx lr), byte-for-byte. The tests prove the FPSCR change is
    produced by the CPU executing the guest's own mov/vmsr: FPSCR is read from
    the engine before and after, the host never writes it, and with the policy
    off the same original instruction still fails closed."""

    def _kernel(self, fp_context: str) -> kernel_3ds.Kernel3DS:
        k = kernel_3ds.Kernel3DS('minimal-arbiter', thread_context='kernel-tls',
                                 fp_context=fp_context)
        k.allocate_main_thread([])
        return k

    def _run(self, fp_context='none', cpu='arm11mpcore', max_instructions=100):
        code, exh, crs = synth_triple(FP_VMSR_PAYLOAD)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64,
                                  self._kernel(fp_context), cpu=cpu,
                                  fp_context=fp_context)
        return runner, runner.run()

    def test_fixture_is_the_original_vmsr_sequence(self):
        self.assertEqual(FP_VMSR_PAYLOAD[:8],
                         ORIGINAL_MOV_FPSCR_R0 + ORIGINAL_VMSR_FPSCR)
        self.assertEqual(len(ORIGINAL_MOV_FPSCR_R0 + ORIGINAL_VMSR_FPSCR
                             + ORIGINAL_FP_TAIL_BX_LR), 12)

    def test_cpu_model_is_the_actual_engine_readback(self):
        runner, r = self._run(cpu='arm11mpcore')
        cm = r['cpu_model']
        self.assertEqual(cm['requested'], 'arm11mpcore')
        self.assertEqual(cm['actual_model_id'], code_boot.CPU_MODELS['arm11mpcore'])
        self.assertEqual(cm['actual_model_name'], 'ARM11MPCore')
        self.assertTrue(cm['matches_request'])
        self.assertEqual(runner.uc.ctl_get_cpu_model(), cm['actual_model_id'])
        # FPSID is the ARM11MPCore VFPv2 id the engine reports, not the A15's.
        self.assertEqual(r['fp_context']['before']['fpsid'], 0x410120b4)

    def test_default_cpu_is_recorded_as_the_legacy_engine_model(self):
        # The old path is unchanged: unicorn-default still means the engine
        # default, recorded from the actual readback (Cortex-A15 on Unicorn 2.1.4).
        _, r = self._run(cpu='unicorn-default')
        cm = r['cpu_model']
        self.assertEqual(cm['requested'], 'unicorn-default')
        self.assertIsNone(cm['requested_model_id'])
        self.assertEqual(cm['actual_model_id'], 17)
        self.assertEqual(cm['actual_model_name'], 'Cortex-A15')

    def test_fp_context_off_still_blocks_the_original_vmsr(self):
        runner, r = self._run(fp_context='none')
        self.assertEqual(r['stop_category'], 'unsupported_platform_instruction')
        d = r['stop_detail']
        self.assertEqual(d['pc'], 0x100004)
        self.assertEqual(d['bytes'], '100ae1ee')
        self.assertEqual(d['mnemonic'], 'vmsr')
        self.assertEqual(d['op_str'], 'fpscr, r0')
        self.assertEqual(r['registers_at_stop']['r0'], 0x03000000)
        # No FP policy and no VMSR execution claim.
        self.assertFalse(r['fp_context']['applied'])
        self.assertIsNone(r['vmsr_native_execution'])
        self.assertIsNone(r['thread_context']['vmsr_native_execution'])
        # The original bytes are still exactly what the file mapped.
        self.assertEqual(bytes(runner.uc.mem_read(0x100000, 12)), FP_VMSR_PAYLOAD)

    def test_fp_context_readbacks_cpacr_and_fpexc(self):
        _, r = self._run(fp_context='kernel-enabled-vfp')
        fp = r['fp_context']
        self.assertTrue(fp['applied'])
        self.assertEqual(fp['policy'], 'kernel-enabled-vfp')
        checks = fp['checks']
        self.assertTrue(checks['cpacr_cp10_cp11_full_access'])
        self.assertTrue(checks['cpacr_other_bits_preserved'])
        self.assertTrue(checks['cpacr_write_retained_in_full'])
        self.assertTrue(checks['fpexc_en_set'])
        self.assertTrue(checks['fpexc_other_bits_preserved'])
        self.assertTrue(checks['fpscr_unchanged_by_setup'])
        before, after = fp['before'], fp['after']
        self.assertEqual(after['cpacr'] & code_boot.CPACR_CP10_CP11_MASK,
                         code_boot.CPACR_CP10_CP11_FULL)
        # Every other CPACR bit is untouched (ARM11MPCore resets bit31/30 set).
        self.assertEqual(after['cpacr'] & ~code_boot.CPACR_CP10_CP11_MASK,
                         before['cpacr'] & ~code_boot.CPACR_CP10_CP11_MASK)
        self.assertTrue(after['fpexc'] & code_boot.FPEXC_EN)
        self.assertEqual(after['fpexc'] & ~code_boot.FPEXC_EN,
                         before['fpexc'] & ~code_boot.FPEXC_EN)
        # FPSCR was left at the engine reset value (zero here), not pre-written.
        self.assertEqual(before['fpscr'], 0)
        self.assertEqual(after['fpscr'], 0)
        self.assertFalse(fp['fpscr_prewritten_by_host'])
        # The policy is also recorded on the guest thread.
        tc = r['thread_context']
        self.assertEqual(tc['fp_context']['policy'], 'kernel-enabled-vfp')
        self.assertEqual(tc['cpu_model']['actual_model_id'], 6)

    def test_original_vmsr_executes_and_changes_fpscr_natively(self):
        _, r = self._run(fp_context='kernel-enabled-vfp')
        v = r['vmsr_native_execution']
        self.assertIsNotNone(v)
        self.assertTrue(v['executed_natively'])
        self.assertTrue(v['observed_at_next_pc'])
        self.assertEqual(v['pc'], 0x100004)
        self.assertEqual(v['bytes'], '100ae1ee')
        self.assertEqual(v['fpscr_before_vmsr'], 0)
        # 0x03000000 = FZ(bit24)|DN(bit25), the value the guest's own mov built.
        self.assertEqual(v['fpscr_after_next_hook'], 0x03000000)
        self.assertEqual(v['r0_value_from_guest_mov'], 0x03000000)
        self.assertTrue(v['fpscr_changed'])
        self.assertTrue(v['fpscr_equals_guest_r0'])
        self.assertTrue(v['r0_preserved_by_vmsr'])
        self.assertTrue(v['produced_by_original_guest_vmsr'])
        # The guest's self-loop then ran to the budget: the VMSR did not block.
        self.assertEqual(r['stop_category'], 'stopped_budget')
        self.assertEqual(r['thread_context']['vmsr_native_execution']['pc'], 0x100004)

    def test_invalid_cpu_choice_rejected(self):
        code, exh, crs = synth_triple(FP_VMSR_PAYLOAD)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        with self.assertRaises(ValueError):
            code_boot.Runner(lay, code, 10, 8, 16, self._kernel('none'), cpu='bogus')


class SvcImmediateParsingTests(unittest.TestCase):
    """The SVC number must survive as an integer from Capstone's operand.

    Real case: the .code's `svc #2` at 0x12b12c (bytes 020000ef) is rendered
    '#2' by Capstone, so the old '#0x'-only text parser produced None and the
    stop could not even be labeled. Both the decimal and the hex (wrapper)
    forms must be recovered from CS_OP_IMM."""

    def _insn(self, raw_hex: str):
        md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
        md.detail = True
        return next(md.disasm(bytes.fromhex(raw_hex), 0x100000))

    def test_decimal_svc_immediate(self):
        ins = self._insn('020000ef')  # the real .code bytes at 0x12b12c
        self.assertEqual(ins.op_str, '#2')
        self.assertEqual(code_boot._svc_immediate(ins), 2)

    def test_hex_svc_immediate(self):
        ins = self._insn('210000ef')  # the original arbiter wrapper's svc
        self.assertEqual(ins.op_str, '#0x21')
        self.assertEqual(code_boot._svc_immediate(ins), 0x21)

    def test_text_fallback_accepts_decimal_and_hex(self):
        self.assertEqual(code_boot._svc_number_from_text('#2'), 2)
        self.assertEqual(code_boot._svc_number_from_text('#0x21'), 0x21)
        self.assertIsNone(code_boot._svc_number_from_text('not-a-number'))

    def test_annotation_labels_both_forms(self):
        ann = code_boot._svc_annotation('svc_unhandled',
                                        {'op_str': '#2', 'svc_immediate': 2})
        self.assertEqual(ann['svc_number'], '0x2')
        self.assertEqual(ann['name'], 'QueryMemory')
        # Even without the recorded integer, the text fallback parses '#2'.
        ann = code_boot._svc_annotation('svc_unhandled', {'op_str': '#2'})
        self.assertEqual(ann['name'], 'QueryMemory')
        self.assertEqual(code_boot._svc_annotation('svc_unhandled',
                                                   {'op_str': '#0x21'})['name'],
                         'CreateAddressArbiter')

    def test_svc2_stop_detail_carries_the_immediate(self):
        # `svc #2` in minimal-arbiter mode is still a fail-closed stop, but the
        # stopped scene now carries the decoded number instead of None.
        payload = bytes.fromhex('020000ef') + ARM(SELF_LOOP)
        code, exh, crs = synth_triple(payload)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, 10, 8, 16,
                                  kernel_3ds.Kernel3DS('minimal-arbiter'))
        r = runner.run()
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['stop_detail']['svc_immediate'], 2)
        self.assertEqual(r['handled_svcs'], [])
        self.assertEqual(r['memory_queries'], [])
        self.assertEqual(
            code_boot._svc_annotation('svc_unhandled', r['stop_detail'])['name'],
            'QueryMemory')


class QueryMemoryWrapperAbiTests(unittest.TestCase):
    """The verbatim original QueryMemory wrapper runs through the in-scope HLE.

    The HLE sets R0-R5 (the kernel's six register outputs) and writes NO guest
    memory; the ORIGINAL wrapper instructions then perform the five stores
    into the caller's MemInfo/PageInfo buffers. Fixture bytes are the real
    .code bytes at 0x12b128-0x12b154 (verified byte-for-byte)."""

    # Original wrapper at 0x12b128, verbatim (extracted from the real .code):
    #   push {r0,r1,r4,r5,r6}
    #   svc #2
    #   ldr r6,[sp]        str r1,[r6]      str r2,[r6,#4]
    #   str r3,[r6,#8]     str r4,[r6,#0xc]
    #   ldr r6,[sp,#4]     str r5,[r6]
    #   add sp,#8          pop {r4,r5,r6}   bx lr
    WRAPPER = bytes.fromhex(
        '73002de9' '020000ef' '00609de5' '001086e5' '042086e5' '083086e5'
        '0c4086e5' '04609de5' '005086e5' '08d08de2' '7000bde8' '1eff2fe1')

    WRAPPER_PC = 0x100040
    MEMINFO = 0x102000
    PAGEINFO = 0x102010
    # The five store instructions of the wrapper, in order.
    STORE_PCS = (0x10004C, 0x100050, 0x100054, 0x100058, 0x100060)
    PREFILL = 0xAA

    def _payload(self, query_addr: int) -> bytes:
        caller = (ARM(0xE59F0018)     # ldr r0,[pc,#0x18] -> 0x100020 (MemInfo)
                  + ARM(0xE59F1018)   # ldr r1,[pc,#0x18] -> 0x100024 (PageInfo)
                  + ARM(0xE59F2018)   # ldr r2,[pc,#0x18] -> 0x100028 (address)
                  + ARM(0xEB00000B)   # bl 0x100040 (the wrapper)
                  + ARM(SELF_LOOP)
                  + b'\x00' * 12
                  + ARM(self.MEMINFO) + ARM(self.PAGEINFO) + ARM(query_addr)
                  + b'\x00' * (0x40 - 0x2C))
        return caller + self.WRAPPER

    def _triple(self, payload: bytes) -> tuple[bytes, bytes, bytes]:
        # bss spans a whole extra page so data and BSS are two adjacent
        # RW/Private mappings that the VMA model must merge into one VMA.
        data_size = SYN_DATA[2]
        bss = 0x1000
        exh = make_exheader(data=(0x102000, 1, data_size), bss=bss)
        crs = make_crs([(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                        (0x102000, data_size + bss, 2)], bss_size=bss)
        code = bytearray(synth_code(payload))
        # Prefill the two output buffers: an HLE-side write would show up as a
        # non-prefill value in the recorded pre-svc snapshot.
        code[0x2000:0x2000 + 20] = bytes([self.PREFILL]) * 20
        return bytes(code), exh, crs

    def _run(self, query_addr: int, kernel_mode: str = 'minimal-memory-query',
             thread_context: str = 'none', max_instructions: int = 200):
        code, exh, crs = self._triple(self._payload(query_addr))
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        kernel = kernel_3ds.Kernel3DS(kernel_mode, thread_context=thread_context)
        if thread_context == 'kernel-tls':
            kernel.allocate_main_thread([])
        runner = code_boot.Runner(lay, code, max_instructions, 32, 64, kernel)
        return runner, runner.run()

    def _query(self, r) -> dict:
        self.assertEqual(len(r['memory_queries']), 1)
        return r['memory_queries'][0]

    def test_free_gap_query_through_the_original_wrapper(self):
        _, r = self._run(0x200000)  # above the stack: a free gap
        self.assertEqual(r['stop_category'], 'stopped_budget')
        q = self._query(r)
        self.assertEqual(q['svc_number'], '0x2')
        self.assertEqual(q['pc'], self.WRAPPER_PC + 4)
        self.assertEqual(q['opcode'], '020000ef')
        # The address is the guest's R2 (not the caller's R0/R1 out pointers).
        self.assertEqual(q['registers_before']['r2'], 0x200000)
        self.assertEqual(q['query_address_r2'], 0x200000)
        self.assertEqual(q['meminfo_outptr_r0'], self.MEMINFO)
        self.assertEqual(q['pageinfo_outptr_r1'], self.PAGEINFO)
        # Free gap: permission 0, state Free(0), merged extent of the whole gap.
        # The stack is [0x104000, 0x114000), so the gap starts at 0x114000.
        stack_end = 0x114000
        self.assertEqual(q['meminfo'], {'base_address': stack_end,
                                        'size': kernel_3ds.VMMANAGER_MAX_ADDRESS - stack_end,
                                        'permission': 0,
                                        'state': kernel_3ds.MEMSTATE_FREE})
        self.assertEqual(q['pageinfo'], {'flags': 0})
        self.assertTrue(q['matched_vma']['is_free_gap'])
        # HLE register outputs R0-R5 == Result, base, size, perm, state, flags.
        after = q['registers_after']
        self.assertEqual(after['r0'], 0)
        self.assertEqual(after['r1'], stack_end)
        self.assertEqual(after['r2'], kernel_3ds.VMMANAGER_MAX_ADDRESS - stack_end)
        self.assertEqual(after['r3'], 0)
        self.assertEqual(after['r4'], 0)
        self.assertEqual(after['r5'], 0)
        # The HLE wrote no guest memory: the buffers still hold the prefill at
        # the svc, and the ONLY data writes are the wrapper's five stores.
        self.assertEqual(q['meminfo_before_at_svc'], [0xAAAAAAAA] * 4)
        self.assertEqual(q['pageinfo_before_at_svc'], [0xAAAAAAAA])
        self.assertEqual(r['segment_write_bytes']['data'], 20)
        # All five wrapper stores are real guest stores at the wrapper's own
        # store instructions, not host writes.
        self.assertEqual(len(q['wrapper_stores']), 5)
        self.assertTrue(q['wrapper_stores_all_observed'])
        self.assertEqual(tuple(s['matching_store']['pc'] for s in q['wrapper_stores']),
                         self.STORE_PCS)
        self.assertEqual([s['matching_store']['value'] for s in q['wrapper_stores']],
                         [stack_end, kernel_3ds.VMMANAGER_MAX_ADDRESS - stack_end, 0, 0, 0])
        # Read back from guest memory immediately after the fifth wrapper store.
        snap = q['readback_after_wrapper_stores']
        self.assertEqual(snap['meminfo'],
                         [stack_end, kernel_3ds.VMMANAGER_MAX_ADDRESS - stack_end, 0, 0])
        self.assertEqual(snap['pageinfo'], [0])
        self.assertTrue(q['readback_matches_returned'])

    def test_rodata_and_text_are_separate_vmas(self):
        _, r = self._run(0x101500)  # inside rodata
        q = self._query(r)
        self.assertEqual(q['meminfo'], {'base_address': 0x101000, 'size': 0x1000,
                                        'permission': 1,
                                        'state': kernel_3ds.MEMSTATE_CODE})

    def test_data_and_bss_merge_into_one_vma(self):
        _, r = self._run(0x102500)
        q = self._query(r)
        self.assertEqual(q['meminfo'], {'base_address': 0x102000, 'size': 0x2000,
                                        'permission': 3,
                                        'state': kernel_3ds.MEMSTATE_PRIVATE})
        self.assertEqual(q['matched_vma']['origins'], [
            'data: host Unicorn mapping 0x102000+0x1000',
            'bss: host Unicorn mapping 0x103000+0x1000'])

    def test_stack_reports_locked_state(self):
        _, r = self._run(0x104100)
        q = self._query(r)
        self.assertEqual(q['meminfo'], {'base_address': 0x104000, 'size': 0x10000,
                                        'permission': 3,
                                        'state': kernel_3ds.MEMSTATE_LOCKED})

    def test_vma_model_is_built_from_the_real_engine_mappings(self):
        _, r = self._run(0x200000)
        mm = r['memory_map']
        self.assertIsNotNone(mm)
        self.assertEqual(mm['window'], kernel_3ds.VMMANAGER_MAX_ADDRESS)
        kinds = [reg['origin'].split(':')[0] for reg in mm['registered_regions']]
        self.assertEqual(kinds, ['text', 'rodata', 'data', 'bss', 'stack'])
        check = r['memory_map_engine_check']
        self.assertTrue(check['match'])
        self.assertEqual([reg['end'] for reg in check['registered_regions']],
                         [reg['end'] for reg in check['engine_regions']])
        # Every VMA tile is page-granular and the tiling covers the window.
        total = sum(int(v['size'], 16) for v in mm['vmas'])
        self.assertEqual(total, mm['window'])

    def test_tls_page_is_registered_with_its_proven_state(self):
        # kernel-tls also maps the TLS page: it is part of the model, with the
        # MemoryState the reference kernel maps a TLS page with (Locked).
        _, r = self._run(kernel_3ds.TLS_DEFAULT_PAGE_BASE + 0x800,
                         thread_context='kernel-tls')
        q = self._query(r)
        self.assertEqual(q['meminfo'],
                         {'base_address': kernel_3ds.TLS_DEFAULT_PAGE_BASE,
                          'size': kernel_3ds.TLS_PAGE_SIZE, 'permission': 3,
                          'state': kernel_3ds.MEMSTATE_LOCKED})
        kinds = [reg['origin'].split(':')[0]
                 for reg in r['memory_map']['registered_regions']]
        self.assertIn('tls_page', kinds)

    def test_svc02_still_stops_without_the_query_mode(self):
        # Regression guard: minimal-arbiter must NOT answer SVC 0x02, and the
        # guest buffers keep the prefill (the HLE never ran).
        runner, r = self._run(0x200000, kernel_mode='minimal-arbiter')
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['stop_detail']['pc'], self.WRAPPER_PC + 4)
        self.assertEqual(r['stop_detail']['svc_immediate'], 2)
        self.assertEqual(r['memory_queries'], [])
        self.assertIsNone(r['memory_map'])
        # Runner holds the VM: read the untouched buffer straight from it.
        self.assertEqual(bytes(runner.uc.mem_read(self.MEMINFO, 16)), b'\xaa' * 16)

    def test_out_of_window_query_stops_failclosed(self):
        runner, r = self._run(kernel_3ds.VMMANAGER_MAX_ADDRESS)
        self.assertEqual(r['stop_category'], 'memory_query_failclosed')
        d = r['stop_detail']
        self.assertEqual(d['reason'], 'out_of_window')
        self.assertEqual(d['svc_input_r2'], kernel_3ds.VMMANAGER_MAX_ADDRESS)
        self.assertEqual(d['pc'], self.WRAPPER_PC + 4)
        self.assertEqual(r['memory_queries'], [])
        # Nothing was written: no guessed answer reached the guest buffers.
        self.assertEqual(bytes(runner.uc.mem_read(self.MEMINFO, 16)), b'\xaa' * 16)
        self.assertEqual(r['segment_write_bytes']['data'], 0)


# Thumb-32 BL fixture generated with arm-none-eabi-as / ld at 0x100000 and
# verified with objdump and capstone -- NOT hand-guessed opcodes:
#   0x100000  e59f0010  ldr  r0,[pc,#16]      (-> 0x100018 = 0x0010000d)
#   0x100004  e12fff30  blx  r0               (switch to Thumb at 0x10000c)
#   0x100008  eafffffe  b    .
#   0x10000c  4674      mov  r4, lr          (Thumb-16)
#   0x10000e  f000 f802 bl   0x100016        <- Thumb-32, 4 bytes
#   0x100012  46a6      mov  lr, r4          (Thumb-16)
#   0x100014  4770      bx   lr
#   0x100016  4770      bx   lr
#   0x100018  0010000d  (literal: 0x10000c | 1)
THUMB32_BL_FIXTURE = bytes.fromhex(
    '10009fe530ff2fe1feffffea744600f002f8a646704770470d001000')


class ThumbFetchTests(unittest.TestCase):
    """The instruction fetch uses the engine's own instruction size.

    A Thumb-32 BL is 4 bytes in the engine's code hook; the hook must read and
    decode all four bytes rather than disassembling the first 2 bytes and
    guessing. A Thumb-16 instruction at the last 2 bytes of a mapped page must
    still be fetched and executed legally."""

    def _run(self, payload: bytes, max_instructions: int = 40):
        code, exh, crs = synth_triple(payload)
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None)
        runner = code_boot.Runner(lay, code, max_instructions, 64, 64, None)
        return runner, runner.run()

    def test_thumb32_bl_executes_from_the_engine_size(self):
        _, r = self._run(THUMB32_BL_FIXTURE)
        self.assertEqual(r['stop_category'], 'stopped_budget')
        self.assertGreaterEqual(r['mode_transitions'], 2)
        thumb32 = [rec for rec in r['trace_ring_decoded']
                   if rec['mode'] == 'thumb' and rec['size'] == 4]
        self.assertTrue(thumb32)
        self.assertEqual(thumb32[0]['bytes'], '00f002f8')
        self.assertEqual(thumb32[0]['mnemonic'], 'bl')
        self.assertEqual(thumb32[0]['op_str'], '#0x100016')

    def test_thumb16_at_the_last_bytes_of_a_page_is_legal(self):
        # ARM caller: ldr r0,=0x100FFF (Thumb 0x100FFE); blx r0; b .
        payload = (ARM(0xE59F0008) + ARM(0xE12FFF30) + ARM(SELF_LOOP)
                   + ARM(0) + ARM(0x00100FFF))
        buf = bytearray(0x1000)
        buf[:len(payload)] = payload
        buf[0xFFE:0x1000] = bytes.fromhex('7047')  # `bx lr` at the page tail
        _, r = self._run(bytes(buf))
        self.assertEqual(r['stop_category'], 'stopped_budget')
        tail = [rec for rec in r['trace_ring_decoded']
                if rec['mode'] == 'thumb' and rec['pc'] == 0x100FFE]
        self.assertTrue(tail)
        self.assertEqual(tail[0]['bytes'], '7047')
        self.assertEqual(tail[0]['size'], 2)
        self.assertEqual(tail[0]['mnemonic'], 'bx')



# The 28 ARM11 kernel-capability words of THIS title's REAL exheader
# (references/repacks/3ds_pack/decrypted/exheader.bin @0x370). Word[11] @0x39C
# = 0xFC00022E is the kernel-release-version descriptor; the 0xFFFFFFFF words
# are padding. Duplicated from test_kernel_3ds so each test module stands alone.
REAL_EXHEADER_KERNEL_CAPS = (
    0xF0FA9F4E, 0xF1FFBFFF, 0xF2003FE7, 0xFF81FF50, 0xFF81FF58, 0xFF81FF70,
    0xFF81FF78, 0xFF91F000, 0xFF91F600, 0xFF000101, 0xFE000200, 0xFC00022E,
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
)

# The original GetProcessInfo wrapper at 0x12c254, verbatim bytes from the real
# .code:
#   0x12c254 str r0,[sp,#-4]!   push the caller's output pointer
#   0x12c258 svc #0x2b          (R1=process handle, R2=info type in)
#   0x12c25c ldr r3,[sp]        r3 = the output pointer the wrapper saved
#   0x12c260 str r1,[r3]        the GUEST stores the low word
#   0x12c264 str r2,[r3,#4]     the GUEST stores the high word
#   0x12c268 add sp,#4
#   0x12c26c bx lr
REAL_GETPROCESSINFO_WRAPPER = bytes.fromhex(
    '04002de5' '2b0000ef' '00309de5' '001083e5' '042083e5' '04d08de2' '1eff2fe1')

# The original caller 0x12ba80..0x12babc, verbatim bytes from the real .code:
#   str lr,[sp,#-4]!   sub sp,#0xc   mov r2,#0x14   ldr r1,[r0]
#   mov r0,sp          bl 0x12c254   and r1,r0,#0x80000000   cmp r1,#0
#   blt <panic>        ldr r1,[pc,#0x10]   ldr r0,[sp]   str r0,[r1,#4]
#   add sp,#0xc        ldr pc,[sp],#4   + literals 0x00ca1ab4, 0x00d612d8
# The `bl` displacement (0x1EE) is exactly the real one, so when the caller is
# placed 0x7D4 bytes below the wrapper it reaches it unchanged; the literal
# 0x00d612d8 is the real one, so `str r0,[r1,#4]` stores to the real global
# 0x00d612dc. Only the data-segment base of this synthetic image differs.
REAL_GETPROCESSINFO_CALLER = bytes.fromhex(
    '04e02de5' '0cd04de2' '1420a0e3' '001090e5' '0d00a0e1' 'ee0100eb'
    '021100e2' '000051e3' 'fee006bb' '10109fe5' '00009de5' '040081e5'
    '0cd08de2' '04f09de4' 'b41aca00' 'd812d600')


class ProcessInfoWrapperAbiTests(unittest.TestCase):
    """The verbatim original GetProcessInfo wrapper/caller run through the
    in-scope HLE. The HLE sets R0/R1/R2 only and writes NO guest memory; the
    ORIGINAL wrapper stores the two words through its runtime outptr and the
    ORIGINAL caller stores the low word into the original global 0xd612dc.

    The synthetic image is placed so that the caller's real literal
    0x00d612d8 addresses mapped data (the text/rodata/data tiling is the
    loader's own rule), so this exercises the real global address and the real
    store instructions rather than patched stand-ins."""

    TEXT_BASE = 0xD50000
    LOOP_PC = TEXT_BASE + 0x20            # the caller's return target (`b .`)
    CALLER_PC = TEXT_BASE + 0x24          # after the 0x24-byte entry stub
    HANDLE_WORD_PC = CALLER_PC + 0x40     # the word the caller's ldr r1,[r0] reads
    WRAPPER_PC = CALLER_PC + 0x7D4        # the real caller->wrapper distance
    GLOBAL_ADDR = code_boot.GLOBAL_PROCESS_INFO_LINEAR_OFFSET_ADDR
    PREFILL = 0xAA

    def _payload(self, handle: int = 0xFFFF8001, info_type: int = 0x14) -> bytes:
        # Entry stub: the caller expects r0 to POINT at a word holding the
        # process handle (the real code loads it from rodata 0x00ca1ab4); lr
        # is aimed at a self-loop so the caller's return ends on the budget.
        entry = (ARM(0xE59F0010)          # ldr r0,[pc,#0x10] -> HANDLE_WORD_PC
                 + ARM(0xE59FE010)        # ldr lr,[pc,#0x10] -> LOOP_PC
                 + ARM(0xEA000005)        # b CALLER_PC
                 + ARM(0) + ARM(0) + ARM(0)
                 + ARM(self.HANDLE_WORD_PC)
                 + ARM(self.LOOP_PC)
                 + ARM(SELF_LOOP))        # caller returns here and spins
        caller = bytearray(REAL_GETPROCESSINFO_CALLER)
        if info_type != 0x14:
            # `mov r2,#0x14` at caller+0x08: same encoding, immediate changed.
            struct.pack_into('<I', caller, 8, 0xE3A02000 | info_type)
        gap = self.WRAPPER_PC - (self.CALLER_PC + len(caller) + 4)
        assert gap >= 0
        return (entry + bytes(caller) + ARM(handle) + b'\x00' * gap
                + REAL_GETPROCESSINFO_WRAPPER)

    def _triple(self, handle: int = 0xFFFF8001,
                info_type: int = 0x14) -> tuple[bytes, bytes, bytes]:
        payload = self._payload(handle, info_type)
        text = (self.TEXT_BASE, 16, 0x10000)   # 16 pages = minimal span
        rodata = (0xD60000, 1, 0x40)
        data = (0xD61000, 2, 0x2000)          # contains the real global 0xd612dc
        bss = 0x10
        code = bytearray(0x13000)             # up to the data page-region end
        code[0:len(payload)] = payload
        off = self.GLOBAL_ADDR - self.TEXT_BASE
        code[off:off + 4] = bytes([self.PREFILL]) * 4
        exh = make_exheader(text=text, rodata=rodata, data=data, bss=bss,
                            stack=0x10000, kernel_caps=REAL_EXHEADER_KERNEL_CAPS)
        crs = make_crs([(text[0], text[2], 0), (rodata[0], rodata[2], 1),
                        (data[0], data[2] + bss, 2)], bss_size=bss)
        return bytes(code), exh, crs

    def _run(self, handle: int = 0xFFFF8001, info_type: int = 0x14,
             max_instructions: int = 400):
        code, exh_blob, crs_blob = self._triple(handle, info_type)
        ps = kernel_3ds.ProcessState.from_exheader(exh_blob)
        lay = build_layout(code, parse_exheader(exh_blob),
                           cro.parse_cro('/synth.crs', crs_blob), None, ps)
        kernel = kernel_3ds.Kernel3DS('minimal-process-info', process_state=ps)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64, kernel)
        return runner, lay, runner.run()

    def test_type20_through_the_original_wrapper_and_caller(self):
        _, lay, r = self._run()
        # The ONLY stack is the canonical process-context stack: the old
        # host-synthesized placement above the last segment is not mapped.
        self.assertEqual(lay['stack']['start'], 0x0FFF0000)
        self.assertEqual(lay['stack']['end'], 0x10000000)
        self.assertNotEqual(lay['stack']['start'], lay['bss']['region_end'])
        self.assertIsNotNone(lay['process_context'])
        self.assertIn('process-context ctr-exheader', lay['stack']['source'])
        # The VMA model is rebuilt from THIS run's real mappings, and its stack
        # region is the canonical one.
        registered = {x['origin'].split(':')[0]: x
                      for x in r['memory_map']['registered_regions']}
        self.assertEqual(registered['stack']['base'], 0x0FFF0000)
        self.assertEqual(registered['stack']['size'], 0x10000)
        self.assertNotIn(lay['bss']['region_end'], [x['base'] for x in
                                                   r['memory_map']['registered_regions']])
        self.assertTrue(r['memory_map_engine_check']['match'])
        # The svc was HANDLED and the guest continued (the caller returns to
        # the entry loop, so the run ends on the instruction budget).
        self.assertEqual(r['stop_category'], 'stopped_budget')
        proc = r['process']
        self.assertEqual(len(proc['service_calls']), 1)
        c = proc['service_calls'][0]
        self.assertEqual(c['svc_number'], '0x2b')
        self.assertEqual(c['pc'], self.WRAPPER_PC + 4)
        self.assertEqual(c['opcode'], '2b0000ef')
        self.assertEqual(c['process_handle_r1'], 0xFFFF8001)
        self.assertEqual(c['info_type_r2'], 20)
        self.assertIn('GetProcessInfo', c['name'])
        # Runtime outptr: the wrapper pushed the caller's r0 (sp after sub).
        self.assertEqual(c['outptr_r0_at_svc'], 0x0FFFFFF0)
        self.assertEqual(c['sp_at_svc'], 0x0FFFFFEC)
        self.assertEqual(c['outptr_before_at_svc'], [0, 0])
        # HLE register outputs: R0=Result, R1=low, R2=high.
        self.assertEqual(c['result'], 0)
        self.assertEqual((c['low_word'], c['high_word']), (0xF0000000, 0))
        self.assertEqual(c['registers_after']['r0'], 0)
        self.assertEqual(c['registers_after']['r1'], 0xF0000000)
        self.assertEqual(c['registers_after']['r2'], 0)
        # The three real guest stores, at the original instructions.
        stores = proc['store_observations']
        self.assertEqual([(s['buffer'], s['field']) for s in stores],
                         [('wrapper_outptr', 'low_word'),
                          ('wrapper_outptr', 'high_word'),
                          ('caller_global', 'low_word')])
        self.assertTrue(all(s['store_observed'] for s in stores))
        self.assertEqual([s['matching_store']['pc'] for s in stores],
                         [self.WRAPPER_PC + 0xC, self.WRAPPER_PC + 0x10,
                          self.CALLER_PC + 0x2C])
        self.assertEqual([s['matching_store']['value'] for s in stores],
                         [0xF0000000, 0, 0xF0000000])
        # The original global the caller consumes: prefilled, then written by
        # the guest's own store and read back from the VM.
        g = proc['caller_global']
        self.assertEqual(g['address'], self.GLOBAL_ADDR)
        self.assertEqual(g['initial_static_value'], 0xAAAAAAAA)
        self.assertEqual(g['final_value'], 0xF0000000)
        self.assertTrue(g['final_equals_expected_low_word'])
        # No host write of guest memory: data receives exactly the caller's
        # 4-byte store, and the stack receives only the guest's 4 pushes/stores.
        self.assertEqual(r['segment_write_bytes']['data'], 4)
        self.assertEqual(r['segment_write_bytes']['stack'], 16)
        self.assertEqual(r['segment_write_bytes']['bss'], 0)

    def test_unknown_process_handle_stops_failclosed(self):
        runner, _lay, r = self._run(handle=1)  # an AddressArbiter handle, not a process
        self.assertEqual(r['stop_category'], 'process_info_failclosed')
        d = r['stop_detail']
        self.assertEqual(d['pc'], self.WRAPPER_PC + 4)
        self.assertEqual(d['bytes'], '2b0000ef')
        self.assertEqual(d['svc_immediate'], 0x2B)
        self.assertEqual(d['reason'], 'unknown_process_handle')
        self.assertEqual(d['process_handle_r1'], 1)
        self.assertEqual(d['info_type_r2'], 20)
        self.assertEqual(r['process']['service_calls'], [])
        self.assertEqual(r['process']['store_observations'], [])
        # Nothing was answered: the data global keeps its initial value and the
        # out buffer was never written by the HLE.
        self.assertEqual(r['segment_write_bytes']['data'], 0)
        self.assertEqual(r['process']['caller_global']['final_value'], 0xAAAAAAAA)
        self.assertEqual(bytes(runner.uc.mem_read(0x0FFFFFF0, 4)), b'\x00' * 4)

    def test_other_info_type_stops_failclosed(self):
        _, _lay, r = self._run(info_type=0x13)  # type 19, not implemented
        self.assertEqual(r['stop_category'], 'process_info_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'unsupported_type')
        self.assertEqual(r['stop_detail']['info_type_r2'], 19)
        self.assertEqual(r['process']['service_calls'], [])
        self.assertEqual(r['segment_write_bytes']['data'], 0)
        self.assertEqual(r['process']['caller_global']['final_value'], 0xAAAAAAAA)

    def test_layout_rejects_a_disagreeing_stack_size(self):
        code, exh_blob, crs_blob = self._triple()
        ps = kernel_3ds.ProcessState.from_exheader(exh_blob)
        bad = make_exheader(text=(self.TEXT_BASE, 16, 0x10000),
                            rodata=(0xD60000, 1, 0x40),
                            data=(0xD61000, 2, 0x2000), bss=0x10,
                            stack=0x2000,
                            kernel_caps=REAL_EXHEADER_KERNEL_CAPS)
        with self.assertRaises(LoaderError):
            build_layout(code, parse_exheader(bad),
                         cro.parse_cro('/synth.crs', crs_blob), None, ps)


# The verbatim original ConnectToPort wrapper from the real .code at 0x12def8
# (`str r0,[sp,#-4]!` / `svc #0x2d` / `ldr r2,[sp]` / `str r1,[r2]` /
# `add sp,#4` / `bx lr`, file_off 0x2def8) -- byte-for-byte:
REAL_SRV_CONNECT_WRAPPER = bytes.fromhex(
    '04002de5'    # str r0, [sp, #-4]!
    '2d0000ef'    # svc #0x2d
    '00209de5'    # ldr r2, [sp]
    '001082e5'    # str r1, [r2]
    '04d08de2'    # add sp, #4
    '1eff2fe1')   # bx lr

# The verbatim original srvRegisterClient sequence from the real .code at
# 0x12ac9c (the function the ConnectToPort caller at 0x2e5fbc enters):
#   push {r4,lr} / mrc p15,#0,r4,c13,c0,#3 / ldr r0,[pc,#0x24]
#   str r0,[r4,#0x80]! / mov r0,#0x20 / str r0,[r4,#4] / ldr r0,[pc,#0x18]
#   ldr r0,[r0] / svc #0x32 / and r1,r0,#0x80000000 / cmp r1,#0
#   ldrge r0,[r4,#4] / pop {r4,pc}
# followed by its two literal words (0x10002 = IPC header, 0xd41084 = the
# original srv-handle global). The second literal is patched to a synthetic
# data word in the fixture, exactly like the GetProcessInfo caller word.
REAL_SRV_REGISTER_CLIENT = bytes.fromhex(
    '10402de9' '704f1dee' '24009fe5' '8000a4e5' '2000a0e3' '040084e5'
    '18009fe5' '000090e5' '320000ef' '021100e2' '000051e3' '040094a5'
    '1080bde8')
REAL_SRV_IPC_HEADER = 0x10002          # cmd id 1, 0 normal, 2 translate words
REAL_SRV_IPC_HEADER_BYTES = '02000100'


def srv_process_state():
    """The ProcessState of a synthetic exheader carrying the REAL release
    descriptor (0xFC00022E at index 11), which the srv mode requires."""
    return kernel_3ds.ProcessState.from_exheader(
        make_exheader(kernel_caps=REAL_EXHEADER_KERNEL_CAPS))


class SrvConnectWrapperAbiTests(unittest.TestCase):
    """The verbatim original ConnectToPort wrapper runs through the in-scope
    HLE. The HLE sets R0=Result and R1=session handle in the register file and
    writes NO guest memory; the ORIGINAL wrapper's `str r1,[r2]` at
    wrapper_pc+12 stores the handle through the caller's runtime outptr, which
    is bound to a real ClientSession object."""

    TEXT_BASE = 0x100000
    WRAPPER_PC = 0x100040
    OUTPTR = 0x102010          # a data-segment word the caller passes in r0
    NAME_PC = 0x101000         # rodata

    def _payload(self, name_addr, name_bytes=b'srv:\x00', name_image_off=0x1000,
                 outptr=None):
        outptr = self.OUTPTR if outptr is None else outptr
        # `bl` is PC-relative to the instruction address + 8; the bl sits at
        # TEXT_BASE+0x08 and must land on the wrapper's FIRST instruction.
        bl_off = (self.WRAPPER_PC - (self.TEXT_BASE + 0x08) - 8) // 4
        # 0x100000 ldr r0,[pc,#0x10] -> literal at 0x100018 (outptr)
        # 0x100004 ldr r1,[pc,#0x10] -> literal at 0x10001c (name)
        # 0x100008 bl wrapper
        # 0x10000c b .
        caller = (ARM(0xE59F0010) + ARM(0xE59F1010) + ARM(0xEB000000 + bl_off)
                  + ARM(SELF_LOOP) + ARM(0) + ARM(0)
                  + ARM(outptr) + ARM(name_addr)
                  + b'\x00' * (0x40 - 0x20))
        buf = bytearray(caller + REAL_SRV_CONNECT_WRAPPER)
        # pad the payload out to the image offset that holds the name, so the
        # name lives at the requested vaddr inside rodata/data
        if name_image_off < 0x1000:
            raise AssertionError('name must not overlap the text page')
        body = bytearray(0x3000)
        body[0:len(buf)] = buf
        body[name_image_off:name_image_off + len(name_bytes)] = name_bytes
        return bytes(body)

    def _run(self, name_addr, name_bytes=b'srv:\x00', image_off=0x1000,
             kernel=None, max_instructions=200):
        code = self._payload(name_addr, name_bytes, image_off)
        exh = make_exheader(kernel_caps=REAL_EXHEADER_KERNEL_CAPS)
        crs = make_crs([(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                        (0x102000, 0x100 + SYN_BSS, 2)], bss_size=SYN_BSS)
        ps = srv_process_state()
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None, ps)
        if kernel is None:
            kernel = kernel_3ds.Kernel3DS('minimal-srv-connect', process_state=ps)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64, kernel)
        return kernel, runner, runner.run()

    def test_connect_through_the_original_wrapper(self):
        _kernel, _, r = self._run(self.NAME_PC)
        # The svc was HANDLED: the caller loops until the budget is exhausted.
        self.assertEqual(r['stop_category'], 'stopped_budget')
        srv = r['srv_connect']
        self.assertIsNotNone(srv)
        self.assertEqual(len(srv['connect_calls']), 1)
        call = srv['connect_calls'][0]
        handle = call['handle']
        self.assertEqual(call['result'], 0)
        self.assertEqual(call['port_name'], 'srv:')
        self.assertEqual(call['name_read']['bytes_hex'], '7372763a')
        self.assertEqual(call['name_read']['address'], hex(self.NAME_PC))
        self.assertTrue(call['name_read']['ascii_printable'])
        # The handle is bound to the real ClientSession object in the table.
        table = r['object_table']
        objs = {o['handle']: o for o in table['objects']}
        self.assertIn(handle, objs)
        self.assertEqual(objs[handle]['type'], 'ClientSession')
        self.assertEqual(objs[handle]['port_name'], 'srv:')
        self.assertEqual(objs[handle]['session_id'], call['session_id'])
        self.assertEqual(objs[handle]['server_session_id'],
                         call['server_session_id'])
        # Both ends of the pair are traceable and the port state is real.
        port = srv['named_ports'][0]
        pair = port['sessions'][0]
        self.assertEqual(pair['client']['handle'], handle)
        self.assertEqual(pair['server']['paired_client_session_id'],
                         call['session_id'])
        self.assertEqual(port['active_sessions'], 1)
        # The session was HANDED to the bound service object, so it is not
        # queued for a server-side accept (client_port.cpp:35-39).
        self.assertEqual(port['pending_session_ids'], [])
        self.assertTrue(pair['server']['handed_to_backend'])
        self.assertFalse(pair['server']['accepted'])
        self.assertFalse(pair['server']['pending_for_accept'])
        self.assertEqual(port['server_backend']['handed_server_session_ids'],
                         [call['server_session_id']])
        self.assertEqual(port['server_backend']['connected_client_session_ids'],
                         [call['session_id']])
        # The outptr store-through was performed by the ORIGINAL wrapper.
        obs = {o['address']: o for o in r['guest_store_observations']}
        self.assertTrue(obs[self.OUTPTR]['store_observed'])
        ms = obs[self.OUTPTR]['matching_store']
        self.assertEqual(ms['value'], handle)
        self.assertEqual(ms['pc'], self.WRAPPER_PC + 12)
        # The original global is not mapped in this synthetic image, so its
        # store is honestly reported as not observed (no host write fakes it).
        self.assertFalse(obs[code_boot.GLOBAL_SRV_SESSION_HANDLE_ADDR]
                         ['store_observed'])
        self.assertEqual(srv['caller_global']['final_value'], None)
        # The HLE wrote registers only: no guest memory write happened before
        # the wrapper's own store, and the report says so.
        self.assertEqual(
            objs[handle]['owner_process']['process_handle_pseudo_current'],
            '0xffff8001')

    def test_name_at_last_byte_of_a_mapped_page_is_legal(self):
        # Name "srv:\0" placed so the NUL is the LAST mapped byte (0x102FFF):
        # a 12-byte read would cross into the unmapped page at 0x103000.
        name_addr = 0x102FFB
        _kernel, _, r = self._run(name_addr, b'srv:\x00', image_off=0x2FFB)
        srv = r['srv_connect']
        self.assertEqual(len(srv['connect_calls']), 1)
        nr = srv['connect_calls'][0]['name_read']
        self.assertTrue(nr['ok'])
        self.assertEqual(nr['null_terminator_offset'], 4)
        self.assertEqual([b['address'] for b in nr['bytes_examined']],
                         [hex(0x102FFB), hex(0x102FFC), hex(0x102FFD),
                          hex(0x102FFE), hex(0x102FFF)])
        self.assertEqual(r['stop_category'], 'stopped_budget')

    def test_name_without_a_nul_in_12_bytes_fails_closed(self):
        _kernel, _, r = self._run(0x101000, b'A' * 12, image_off=0x1000)
        self.assertEqual(r['stop_category'], 'srv_connect_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'missing_port_name')
        nr = r['stop_detail']['name_validation']
        self.assertFalse(nr['ok'])
        self.assertEqual(nr['reason'], 'port_name_too_long')
        self.assertEqual(nr['bytes_hex'], b'A'.hex() * 12)
        # No session, no handle, no port state change.
        self.assertEqual(r['object_table']['open'], 0)
        self.assertEqual(r['srv_connect']['connect_calls'], [])
        self.assertEqual(r['srv_connect']['named_ports'][0]['active_sessions'], 0)

    def test_unmapped_name_pointer_fails_closed(self):
        _kernel, _, r = self._run(0x200000)
        self.assertEqual(r['stop_category'], 'srv_connect_failclosed')
        nr = r['stop_detail']['name_validation']
        self.assertEqual(nr['reason'], 'not_mapped_readable')
        self.assertEqual(nr['failing_byte_offset'], 0)
        self.assertEqual(r['object_table']['open'], 0)

    def test_unknown_port_name_is_refused_not_mapped_to_srv(self):
        # The real image's neighbouring string 'srv:pm' is NOT srv:.
        _kernel, _, r = self._run(0x101000, b'srv:pm\x00')
        self.assertEqual(r['stop_category'], 'srv_connect_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'unknown_named_port')
        self.assertEqual(r['stop_detail']['port_name'], 'srv:pm')
        self.assertEqual(r['stop_detail']['registered_ports'], ['srv:'])
        self.assertEqual(r['object_table']['open'], 0)
        self.assertEqual(r['srv_connect']['named_ports'][0]['active_sessions'], 0)

    def test_connect_stops_when_the_srv_mode_is_not_enabled(self):
        ps = srv_process_state()
        kernel = kernel_3ds.Kernel3DS('minimal-process-info', process_state=ps)
        _, _, r = self._run(self.NAME_PC, kernel=kernel)
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        self.assertEqual(r['stop_detail']['svc_immediate'], 0x2d)
        self.assertEqual(r['object_table']['open'], 0)
        self.assertIsNone(r['srv_connect'])


class SrvIpcBoundaryTests(unittest.TestCase):
    """After a real srv: connect, the ORIGINAL srvRegisterClient sequence runs
    (verbatim 0x12ac9c bytes) and reaches SVC 0x32 with the real session handle
    in R0 and the real IPC request at TLS+0x80. This host does NOT implement any
    srv: command: the request is captured (header bitfields + only the declared
    words the guest initialized) and the run stops without a reply."""

    TEXT_BASE = 0x100000
    CONNECT_WRAPPER_PC = 0x100040
    SVC32_PC = 0x100080
    NAME_PC = 0x101000
    OUTPTR = 0x102010
    TLS_BASE = kernel_3ds.TLS_DEFAULT_PAGE_BASE

    def _svc32_block(self, kind):
        if kind in ('connect_ipc_nohdr', 'ipc_unknown_handle'):
            # No command-buffer write at all: just svc #0x32 with the handle.
            return (ARM(0xE59F0008)      # ldr r0,[pc,#8] -> OUTPTR literal
                    + ARM(0xE5900000)    # ldr r0,[r0]
                    + ARM(0xEF000032)    # svc #0x32
                    + ARM(SELF_LOOP)
                    + ARM(self.OUTPTR))
        # The verbatim original 0x12ac9c sequence + its two literal words
        # (header 0x10002 and the srv-handle global, patched to synthetic data).
        return REAL_SRV_REGISTER_CLIENT + ARM(REAL_SRV_IPC_HEADER) + ARM(self.OUTPTR)

    def _payload(self, kind, handle_word=0):
        bl_connect = (self.CONNECT_WRAPPER_PC - (self.TEXT_BASE + 0x08) - 8) // 4
        bl_svc32 = (self.SVC32_PC - (self.TEXT_BASE + 0x10) - 8) // 4
        if kind == 'ipc_unknown_handle':
            bl_only = (self.SVC32_PC - self.TEXT_BASE - 8) // 4
            caller = (ARM(0xEB000000 + bl_only) + ARM(SELF_LOOP)
                      + b'\x00' * (0x40 - 8))
        else:
            caller = (ARM(0xE59F0010)            # ldr r0,[pc,#0x10] -> OUTPTR
                      + ARM(0xE59F1010)          # ldr r1,[pc,#0x10] -> NAME
                      + ARM(0xEB000000 + bl_connect)
                      + ARM(0xE1A05001)          # mov r5,r1  (session handle)
                      + ARM(0xEB000000 + bl_svc32)
                      + ARM(SELF_LOOP)
                      + ARM(self.OUTPTR) + ARM(self.NAME_PC))
        buf = bytearray(caller)
        buf += b'\x00' * (0x40 - len(buf))
        buf += REAL_SRV_CONNECT_WRAPPER
        buf += b'\x00' * (0x80 - len(buf))
        buf += self._svc32_block(kind)
        body = bytearray(0x3000)
        body[0:len(buf)] = buf
        body[0x1000:0x1005] = b'srv:\x00'          # rodata name at 0x101000
        body[self.OUTPTR - self.TEXT_BASE:
             self.OUTPTR - self.TEXT_BASE + 4] = handle_word.to_bytes(4, 'little')
        return bytes(body)

    def _run(self, kind='connect_ipc', handle_word=0, max_instructions=400):
        code = self._payload(kind, handle_word)
        exh = make_exheader(kernel_caps=REAL_EXHEADER_KERNEL_CAPS)
        crs = make_crs([(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                        (0x102000, 0x100 + SYN_BSS, 2)], bss_size=SYN_BSS)
        ps = srv_process_state()
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None, ps)
        kernel = kernel_3ds.Kernel3DS('minimal-srv-connect',
                                      thread_context='kernel-tls', process_state=ps)
        kernel.allocate_main_thread([])
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64, kernel)
        return kernel, runner, runner.run()

    def test_first_request_is_captured_and_not_replied(self):
        kernel, runner, r = self._run('connect_ipc')
        self.assertEqual(r['stop_category'], 'srv_ipc_unimplemented')
        d = r['stop_detail']
        self.assertEqual(d['pc'], self.SVC32_PC + 0x20)
        self.assertEqual(d['bytes'], '320000ef')
        # The real session handle the ConnectToPort HLE returned is in R0.
        self.assertEqual(d['session_handle_r0'], 1)
        self.assertEqual(r['registers_at_stop']['r0'], 1)
        # Header 0x10002: command id 1 (RegisterClient), 0 normal, 2 translate.
        hdr = d['header']
        self.assertEqual(hdr['value'], '0x10002')
        self.assertEqual(hdr['raw_hex'], REAL_SRV_IPC_HEADER_BYTES)
        self.assertEqual((hdr['command_id'], hdr['normal_params_words'],
                          hdr['translate_params_words']), (1, 0, 2))
        self.assertEqual(hdr['initialized_mask'], [1, 1, 1, 1])
        self.assertIn('ipc.h', hdr['bitfield_source'])
        self.assertTrue(d['declared_span']['within_limit'])
        # Declared payload: one translated descriptor word was guest-written
        # (0x20 = CallingPid); the pid word the kernel would supply was never
        # written by the guest and is reported UNKNOWN, not zero.
        self.assertEqual(d['normal_params']['captured_words'], 0)
        self.assertEqual(d['translate_params']['captured_words'], 1)
        self.assertEqual(d['translate_params']['words'][0]['value'], '0x20')
        self.assertEqual(d['translate_params']['stopped_at_word'], 1)
        self.assertEqual(d['translate_params']['reason'], 'uninitialized_bytes')
        self.assertEqual(d['translate_params']['unknown_words'], 1)
        # NOTHING was answered.
        self.assertFalse(d['reply_sent'])
        self.assertFalse(r['srv_connect']['ipc_reply_sent'])
        self.assertFalse(r['srv_connect']['ipc_implemented'])
        call = r['srv_connect']['connect_calls'][0]
        self.assertEqual(call['session']['requests_seen'], 0)  # connect-time
        live = call['session_at_run_end']
        self.assertEqual(live['requests_seen'], 1)
        self.assertEqual(live['replies_sent'], 0)
        self.assertFalse(live['closed'])
        # The capture record's own session view counts the request it describes.
        self.assertEqual(r['srv_connect']['ipc_request']['session']['requests_seen'], 1)
        self.assertEqual(r['srv_connect']['ipc_request']['session']['replies_sent'], 0)
        # The command buffer still holds the guest's own bytes: the host wrote
        # no reply, and the PID-word the guest never wrote is still unmasked.
        buf = self.TLS_BASE + 0x80
        self.assertEqual(bytes(runner.uc.mem_read(buf, 4)).hex(),
                         REAL_SRV_IPC_HEADER_BYTES)
        ts = kernel.thread_state
        assert ts is not None
        self.assertFalse(ts.is_initialized(buf + 0x8, 4))
        # The host never marked any TLS byte initialized by reading it.
        self.assertEqual(ts.initialized_bytes, 8)

    def test_unknown_session_handle_fails_closed_before_parsing(self):
        kernel, _runner, r = self._run('ipc_unknown_handle', handle_word=0x7777)
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'unknown_session_handle')
        self.assertEqual(r['stop_detail']['session_handle_r0'], 0x7777)
        look = r['srv_connect']['ipc_request']['session_lookup']
        self.assertFalse(look['found'])
        self.assertFalse(look['is_client_session'])
        self.assertNotIn('header', r['stop_detail'])
        ts = kernel.thread_state
        assert ts is not None
        self.assertEqual(ts.initialized_bytes, 0)

    def test_uninitialized_header_is_unknown_not_zero(self):
        kernel, _runner, r = self._run('connect_ipc_nohdr')
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'uninitialized_command_header')
        # The first byte is uninitialized; the rest of the header was not read.
        self.assertEqual(r['stop_detail']['ipc_request']['initialized_mask'],
                         [0, None, None, None])
        self.assertNotIn('header', r['stop_detail'])
        # No reply and no host-side initialization of the command buffer.
        ts = kernel.thread_state
        assert ts is not None
        self.assertEqual(ts.initialized_bytes, 0)
        self.assertFalse(r['srv_connect']['ipc_reply_sent'])

    def test_ipc_stop_is_not_the_host_tls_read_stop(self):
        # The command-buffer read is a HOST read (uc.mem_read does not fire the
        # guest hooks), so the explicit initialized-mask check -- not the CPU
        # read hook -- is what refuses an uninitialized header.
        _, _, r = self._run('connect_ipc_nohdr')
        self.assertNotEqual(r['stop_category'], 'tls_uninitialized_read')


class SrvRegisterClientIpcTests(unittest.TestCase):
    """--srv-protocol register-client answers srv: command 1 and nothing else.

    The fixture runs the VERBATIM original srvRegisterClient bytes from the real
    .code (0x12ac9c) after a real srv: connect, so the request in the TLS
    command buffer is the original guest's own store sequence. With the protocol
    opted in the request is ANSWERED in place: the reply 0x00010040/0 lands in
    the command buffer, the transport Result is R0=0, execution continues past
    the svc, and the ORIGINAL `ldrge r0,[r4,#4]` consumes the Service Result.
    """

    TEXT_BASE = 0x100000
    CONNECT_WRAPPER_PC = 0x100040
    IPC_PC = 0x100080
    SECOND_IPC_PC = 0x100100
    NAME_PC = 0x101000
    OUTPTR = 0x102010
    TLS_BASE = kernel_3ds.TLS_DEFAULT_PAGE_BASE

    # The verbatim register-client sequence with the reply-consumer instruction
    # (`ldrge r0,[r4,#4]`) at block offset 0x2c.
    CONSUMER_PC = IPC_PC + 0x2c

    def _ipc_block(self, kind):
        header = {'register_client': REAL_SRV_IPC_HEADER,
                  'extra_header_word': 0x10042,
                  'unsupported_command': 0x00050000}
        if kind in header:
            return (REAL_SRV_REGISTER_CLIENT + ARM(header[kind])
                    + ARM(self.OUTPTR))
        if kind == 'wrong_descriptor':
            patched = REAL_SRV_REGISTER_CLIENT.hex().replace('2000a0e3',
                                                             '2100a0e3')
            self.assertNotEqual(patched, REAL_SRV_REGISTER_CLIENT.hex())
            return bytes.fromhex(patched) + ARM(REAL_SRV_IPC_HEADER) + ARM(self.OUTPTR)
        if kind == 'deadbeef_placeholder':
            # push {r4,lr} / mrc p15,0,r4,c13,c0,3 / ldr r0,=0x10002 /
            # str r0,[r4,#0x80]! / mov r0,#0x20 / str r0,[r4,#4] /
            # ldr r0,=0xdeadbeef / str r0,[r4,#8] / ldr r0,=OUTPTR /
            # ldr r0,[r0] / svc #0x32 / and / cmp / ldrge r0,[r4,#4] /
            # pop {r4,pc} + literals
            return (ARM(0xE92D4010) + ARM(0xEE1D4F70) + ARM(0xE59F002C)
                    + ARM(0xE5A40080) + ARM(0xE3A00020) + ARM(0xE5840004)
                    + ARM(0xE59F0020) + ARM(0xE5840008) + ARM(0xE59F001C)
                    + ARM(0xE5900000) + ARM(0xEF000032) + ARM(0xE2111002 | 0)
                    + ARM(0xE3510000) + ARM(0xE5940004) + ARM(0xE8BD8010)
                    + ARM(REAL_SRV_IPC_HEADER) + ARM(0xDEADBEEF)
                    + ARM(self.OUTPTR))
        raise AssertionError(f'unknown fixture {kind!r}')

    def _second_block(self):
        # ldr r4,=TLS_BASE / ldr r0,=new header / str r0,[r4,#0x80] /
        # ldr r0,=OUTPTR / ldr r0,[r0] / svc #0x32 / b .
        return (ARM(0xE59F4014) + ARM(0xE59F0014) + ARM(0xE5840080)
                + ARM(0xE59F0010) + ARM(0xE5900000) + ARM(0xEF000032)
                + ARM(SELF_LOOP) + ARM(self.TLS_BASE) + ARM(0x00050000)
                + ARM(self.OUTPTR))

    def _payload(self, kind):
        bl_connect = (self.CONNECT_WRAPPER_PC - (self.TEXT_BASE + 0x08) - 8) // 4
        bl_ipc = (self.IPC_PC - (self.TEXT_BASE + 0x10) - 8) // 4
        if kind == 'second_request':
            bl_second = (self.SECOND_IPC_PC - (self.TEXT_BASE + 0x14) - 8) // 4
            caller = (ARM(0xE59F0014) + ARM(0xE59F1014)
                      + ARM(0xEB000000 + bl_connect) + ARM(0xE1A05001)
                      + ARM(0xEB000000 + bl_ipc) + ARM(0xEB000000 + bl_second)
                      + ARM(SELF_LOOP) + ARM(self.OUTPTR) + ARM(self.NAME_PC))
        else:
            caller = (ARM(0xE59F0010) + ARM(0xE59F1010)
                      + ARM(0xEB000000 + bl_connect) + ARM(0xE1A05001)
                      + ARM(0xEB000000 + bl_ipc) + ARM(SELF_LOOP)
                      + ARM(self.OUTPTR) + ARM(self.NAME_PC))
        buf = bytearray(caller)
        buf += b'\x00' * (0x40 - len(buf))
        buf += REAL_SRV_CONNECT_WRAPPER
        buf += b'\x00' * (0x80 - len(buf))
        buf += self._ipc_block('register_client' if kind == 'second_request' else kind)
        if kind == 'second_request':
            buf += b'\x00' * (0x100 - len(buf))
            buf += self._second_block()
        body = bytearray(0x3000)
        body[0:len(buf)] = buf
        body[0x1000:0x1005] = b'srv:\x00'
        return bytes(body)

    def _run(self, kind='register_client', srv_protocol='register-client',
             max_instructions=400):
        code = self._payload(kind)
        exh = make_exheader(kernel_caps=REAL_EXHEADER_KERNEL_CAPS)
        crs = make_crs([(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                        (0x102000, 0x100 + SYN_BSS, 2)], bss_size=SYN_BSS)
        ps = srv_process_state()
        lay = build_layout(code, parse_exheader(exh),
                           cro.parse_cro('/synth.crs', crs), None, ps)
        kw = {}
        if srv_protocol != 'none':
            kw['srv_protocol'] = srv_protocol
        kernel = kernel_3ds.Kernel3DS('minimal-srv-connect',
                                      thread_context='kernel-tls',
                                      process_state=ps, **kw)
        kernel.allocate_main_thread([])
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64, kernel)
        return kernel, runner, runner.run()

    def test_register_client_is_answered_and_the_client_reads_the_result(self):
        kernel, runner, r = self._run()
        # Answered in place: the guest continues past the svc and loops.
        self.assertEqual(r['stop_category'], 'stopped_budget')
        srv = r['srv_connect']
        self.assertEqual(srv['srv_protocol'], 'register-client')
        self.assertEqual(srv['implemented_commands'], [1])
        self.assertTrue(srv['ipc_implemented'])
        self.assertTrue(srv['ipc_reply_sent'])
        first = srv['first_completed_request']
        self.assertIsNotNone(first)
        self.assertTrue(first['reply_sent'])
        self.assertTrue(first['implemented'])
        # Reply: header 0x00010040 + service Result 0, 8 bytes, real memory.
        self.assertEqual(first['reply']['header'], '0x10040')
        self.assertEqual(first['reply']['service_result'], 0)
        self.assertEqual(first['reply']['wire_words'], ['0x10040', '0x0'])
        self.assertEqual(first['reply']['address'], hex(self.TLS_BASE + 0x80))
        self.assertEqual(first['reply']['byte_length'], 8)
        self.assertTrue(first['reply']['written_to_guest_memory'])
        self.assertEqual(first['reply']['kernel_written_bytes_marked'], 8)
        # The transport Result in R0 is a SEPARATE, register-only answer.
        self.assertEqual(first['transport_result'], 0)
        self.assertEqual(first['registers_after']['r0'], 0)
        # The server-side translated request carries the HOST process identity.
        self.assertEqual(first['translated_request']['words'],
                         ['0x10002', '0x20', '0x10'])
        self.assertFalse(first['translated_request']['written_to_client_memory'])
        self.assertEqual(first['bound_pid_before'], '0xffffffff')
        self.assertEqual(first['bound_pid_after'], '0x10')
        identity = kernel.process_identity
        assert identity is not None
        self.assertEqual(identity.pid, 0x10)
        self.assertEqual(first['pid_bindings'], 1)
        # The reply bytes are in REAL guest memory (the kernel wrote them).
        self.assertEqual(bytes(runner.uc.mem_read(self.TLS_BASE + 0x80, 8)).hex(),
                         '4000010000000000')
        # Provenance split: 8 guest bytes, 8 kernel-reply bytes, nothing else.
        ts = kernel.thread_state
        assert ts is not None
        self.assertEqual(ts.initialized_bytes, 8)
        self.assertEqual(ts.kernel_written_bytes, 8)
        # The reply overwrote exactly the two request words the guest wrote, so
        # the KNOWN union is those 8 bytes -- no TLS byte was pre-initialized
        # and the byte after the reply stays unknown.
        self.assertEqual(ts.known_bytes, 8)
        prov = first['tls_provenance']
        self.assertEqual(prov['before']['kernel_written_bytes'], 0)
        self.assertEqual(prov['before']['known_bytes'], 8)
        self.assertEqual(prov['after']['kernel_written_bytes'], 8)
        self.assertEqual(prov['after']['known_range_bytes'], [['0x80', '0x88']])
        self.assertEqual(ts.as_record()['kernel_written_range_bytes'],
                         [['0x80', '0x88']])
        # Both writers touched the same two words, but they are tracked apart:
        # the guest mask is its own request store, the kernel mask is the reply.
        self.assertTrue(ts.is_guest_written(self.TLS_BASE + 0x80, 8))
        self.assertFalse(ts.is_guest_written(self.TLS_BASE + 0x88, 4))
        self.assertTrue(ts.is_initialized(self.TLS_BASE + 0x80, 8))
        self.assertFalse(ts.is_initialized(self.TLS_BASE + 0x88, 4))
        # The client placeholder is UNKNOWN and was never written by the host.
        placeholder = srv['client_pid_placeholder']
        self.assertEqual(placeholder['address'], hex(self.TLS_BASE + 0x88))
        self.assertFalse(placeholder['guest_written'])
        self.assertFalse(placeholder['known'])
        self.assertIsNone(placeholder['value'])
        self.assertFalse(placeholder['written_by_host_kernel'])
        self.assertFalse(first['client_pid_placeholder_written_by_host'])
        self.assertTrue(first['client_pid_placeholder_still_unknown_after_reply'])
        # ... and the command buffer read at run end stops exactly there.
        end = srv['command_buffer_at_run_end']
        self.assertEqual(end['captured_hex'], '4000010000000000')
        self.assertEqual(end['first_unknown_offset'], 8)
        # The session reflects the binding (state, not a claim of privilege).
        server = srv['server_sessions'][0]
        self.assertEqual(server['bound_pid'], '0x10')
        self.assertEqual(server['owner_pid'], '0x10')
        self.assertEqual(server['pid_bindings'], 1)
        self.assertEqual(srv['process_identity']['pid'], '0x10')

    def test_the_original_caller_consumes_the_service_result(self):
        _kernel, _runner, r = self._run()
        srv = r['srv_connect']
        watches = srv['reply_read_observations']
        self.assertEqual(len(watches), 1)
        captures = watches[0]['captures']
        self.assertEqual(len(captures), 1)
        cap = captures[0]
        # The ORIGINAL `ldrge r0,[r4,#4]` read the Service Result word.
        self.assertEqual(cap['pc'], self.CONSUMER_PC)
        self.assertEqual(cap['address'], hex(self.TLS_BASE + 0x84))
        self.assertEqual(cap['word_index_in_reply'], 1)
        self.assertEqual(cap['value'], 0)
        self.assertEqual(cap['instruction']['mnemonic'], 'ldrge')
        self.assertEqual(cap['instruction']['op_str'], 'r0, [r4, #4]')
        self.assertEqual(cap['destination_register'], 'r0')
        self.assertTrue(cap['destination_holds_the_read_value'])
        self.assertEqual(cap['destination_value_after'], 0)
        self.assertEqual(cap['observed_closed_at'], 'next_instruction')
        self.assertEqual(cap['pc_at_close'], self.CONSUMER_PC + 4)
        self.assertIn('ORIGINAL guest', cap['producer'])

    def test_malicious_placeholder_is_ignored_by_the_translation(self):
        kernel, runner, r = self._run('deadbeef_placeholder')
        srv = r['srv_connect']
        first = srv['first_completed_request']
        self.assertTrue(first['reply_sent'])
        # The guest really did write its own (hostile) PID word ...
        self.assertEqual(bytes(runner.uc.mem_read(self.TLS_BASE + 0x88, 4)).hex(),
                         'efbeadde')
        ts = kernel.thread_state
        assert ts is not None
        self.assertTrue(ts.is_guest_written(self.TLS_BASE + 0x88, 4))
        self.assertEqual(ts.initialized_bytes, 12)
        self.assertEqual(ts.kernel_written_bytes, 8)
        # ... and the kernel's translated request still uses ITS OWN PID.
        self.assertEqual(first['client_placeholder']['observed_guest_value'],
                         '0xdeadbeef')
        self.assertFalse(first['client_placeholder']['consumed'])
        self.assertFalse(first['client_placeholder']['used_as_caller_pid'])
        self.assertEqual(first['translated_request']['words'],
                         ['0x10002', '0x20', '0x10'])
        self.assertEqual(first['bound_pid_after'], '0x10')

    def test_wrong_descriptor_stops_with_no_reply(self):
        kernel, runner, r = self._run('wrong_descriptor')
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        d = r['stop_detail']
        self.assertEqual(d['reason'], 'unverified_descriptor')
        self.assertFalse(d['reply_sent'])
        self.assertEqual(d['implemented_commands'], [1])
        self.assertEqual(d['server_session_bound_pid'], '0xffffffff')
        self.assertEqual(d['ipc_request']['decision']['descriptor']['value'], '0x21')
        ts = kernel.thread_state
        assert ts is not None
        self.assertEqual(ts.kernel_written_bytes, 0)
        self.assertEqual(bytes(runner.uc.mem_read(self.TLS_BASE + 0x80, 8)).hex(),
                         '0200010021000000')
        self.assertEqual(r['srv_connect']['ipc_requests_answered'], [])
        self.assertFalse(r['srv_connect']['ipc_implemented'])

    def test_header_with_an_extra_parameter_word_is_not_the_command(self):
        kernel, _runner, r = self._run('extra_header_word')
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        d = r['stop_detail']
        self.assertEqual(d['reason'], 'register_client_header_mismatch')
        self.assertFalse(d['reply_sent'])
        self.assertEqual(d['header']['value'], '0x10042')
        self.assertEqual(d['header']['normal_params_words'], 1)
        ts = kernel.thread_state
        assert ts is not None
        self.assertEqual(ts.kernel_written_bytes, 0)

    def test_another_command_stops_with_no_reply(self):
        kernel, _runner, r = self._run('unsupported_command')
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'unsupported_command')
        self.assertFalse(r['stop_detail']['reply_sent'])
        self.assertEqual(r['srv_connect']['ipc_requests_answered'], [])
        ts = kernel.thread_state
        assert ts is not None
        self.assertEqual(ts.kernel_written_bytes, 0)

    def test_second_request_after_a_completed_one_stops_without_a_reply(self):
        kernel, _runner, r = self._run('second_request')
        self.assertEqual(r['stop_category'], 'srv_ipc_failclosed')
        srv = r['srv_connect']
        first = srv['first_completed_request']
        self.assertTrue(first['reply_sent'])
        last = srv['last_unsupported_request']
        self.assertIsNotNone(last)
        self.assertFalse(last['reply_sent'])
        self.assertEqual(last['reason'], 'unsupported_command')
        self.assertEqual(last['header']['value'], '0x50000')
        self.assertEqual(last['session_handle_r0'], 1)
        stop = srv['unsupported_request_stop']
        self.assertEqual(stop['pc'], self.SECOND_IPC_PC + 0x14)
        self.assertEqual(stop['bytes'], '320000ef')
        self.assertEqual(stop['svc_immediate'], 0x32)
        self.assertEqual(stop['registers_at_stop'] if 'registers_at_stop' in stop else
                         r['registers_at_stop']['r0'], 1)
        # The next request's own bytes are recorded (the guest overwrote +0x80).
        self.assertEqual(r['srv_connect']['command_buffer_at_run_end']
                         ['captured_hex'][:8], '00000500')
        self.assertEqual(srv['implemented_commands'], [1])
        self.assertEqual(kernel.sync_requests_answered, 1)
        self.assertEqual(kernel.sync_requests_refused, 1)

    def test_protocol_off_keeps_the_previous_boundary(self):
        kernel, _runner, r = self._run('register_client', srv_protocol='none')
        self.assertEqual(r['stop_category'], 'srv_ipc_unimplemented')
        srv = r['srv_connect']
        self.assertEqual(srv['srv_protocol'], 'none')
        self.assertEqual(srv['implemented_commands'], [])
        self.assertFalse(srv['ipc_implemented'])
        self.assertFalse(srv['ipc_reply_sent'])
        self.assertEqual(srv['ipc_requests_answered'], [])
        ts = kernel.thread_state
        assert ts is not None
        self.assertEqual(ts.kernel_written_bytes, 0)
        self.assertEqual(ts.initialized_bytes, 8)


# The verbatim original GetThreadId wrapper from the real .code at 0x12d6b4
# (file_off 0x2d6b4) -- byte-for-byte:
#   0x12d6b4 str r0,[sp,#-4]!   push the caller's output pointer
#   0x12d6b8 svc #0x37          (R1 = thread handle in; R1 = thread id out)
#   0x12d6bc ldr r2,[sp]        r2 = the output pointer the wrapper saved
#   0x12d6c0 str r1,[r2]        the GUEST stores the id through that pointer
#   0x12d6c4 add sp,sp,#4
#   0x12d6c8 bx lr
REAL_GETTHREADID_WRAPPER = bytes.fromhex(
    '04002de5' '370000ef' '00209de5' '001082e5' '04d08de2' '1eff2fe1')

# The verbatim original L1 caller 0x12dd30..0x12dd54 (file_off 0x2dd30):
#   ldr r0,[pc,#0x1c] / push {r3,lr} / ldr r1,[r0] / mov r0,sp / bl 0x12d6b4
#   lsrs r1,r0,#0x1f / blne <panic> / ldr r0,[sp] / pop {r3,pc}
#   + the inline literal 0x00c65844 (the address of the rodata word 0xFFFF8000)
# Both `bl` displacements are the real ones, so a fixture that keeps the real
# relative layout reaches the wrapper and the caller unchanged. Only the
# inline literal is retargeted at the fixture's own rodata page, which holds
# the SAME real word bytes 00 80 ff ff (= 0xFFFF8000, the pseudo-current-thread
# handle the original `ldr r1,[r0]` loads); no instruction byte differs.
REAL_GETTHREADID_L1CALLER = bytes.fromhex(
    '1c009fe5' '08402de9' '001090e5' '0d00a0e1' '5bfeffeb'
    'a01fb0e1' '54d8061b' '00009de5' '0880bde8' '4458c600')
L1_CALLER_LITERAL_OFFSET = 0x24
# The verbatim original L2 caller tail 0x12b1a0..0x12b1ac (file_off 0x2b1a0):
#   bl 0x12dd30 / str r0,[r4,#0x38] / pop {r4,r5,r6,pc}
# i.e. the returned thread id is stored into the caller's own field [r4+0x38]
# (the accepted run has r4 = 0x00d859fc -> the BSS word 0x00d85a34).
REAL_GETTHREADID_L2CALLER = bytes.fromhex('e20a00eb' '380084e5' '7080bde8')
CALLER_FIELD_OFFSET = 0x38


class ThreadIdWrapperAbiTests(unittest.TestCase):
    """The verbatim original GetThreadId wrapper + L1/L2 callers run through the
    in-scope HLE. The HLE sets R0=Result and R1=thread id only and writes NO
    guest memory; the ORIGINAL wrapper stores the id through its runtime outptr
    and the ORIGINAL caller stores it into its own field [r4,#0x38].

    The three code fragments keep their REAL relative distances (L2 -> wrapper
    0x0ae2 words, L1 -> wrapper -0x694), so the original `bl` bytes reach the
    real targets; only the inline rodata pointer of the L1 caller is retargeted
    at the fixture's rodata page holding the same 0xFFFF8000 word, and r4 is a
    fixture data address instead of the original BSS one."""

    TEXT_BASE = 0x100000
    RODATA_BASE = 0x104000
    DATA_BASE = 0x105000
    DATA_SIZE = 0x2000
    R4_VALUE = 0x106000
    LOOP_PC = 0x103F00
    STUB_SIZE = 0x28              # 4 stub words + 2 literals + round-up
    L2_FILE_OFF = 0x28
    WRAPPER_FILE_OFF = 0x253C
    L1_FILE_OFF = 0x2BB8

    @property
    def L2_PC(self) -> int:
        return self.TEXT_BASE + self.L2_FILE_OFF

    @property
    def WRAPPER_PC(self) -> int:
        return self.TEXT_BASE + self.WRAPPER_FILE_OFF

    @property
    def L1_PC(self) -> int:
        return self.TEXT_BASE + self.L1_FILE_OFF

    @property
    def CALLER_FIELD_PC(self) -> int:
        return self.L2_PC + 4

    def _payload(self, handle: int = 0xFFFF8000) -> bytes:
        # Entry stub: r4 = the caller's field base (the real code loads a BSS
        # address here), lr = a self-loop so the L2 `pop {...,pc}` ends the run
        # on the instruction budget.
        stub = (ARM(0xE92D4070)          # push {r4,r5,r6,lr}
                + ARM(0xE59F4014)        # ldr r4,[pc,#0x14] -> literal @0x20
                + ARM(0xE59FE014)        # ldr lr,[pc,#0x14] -> literal @0x24
                + ARM(0xEA000005)        # b L2_PC (0x100028)
                + ARM(0) + ARM(0) + ARM(0) + ARM(0)
                + ARM(self.R4_VALUE) + ARM(self.LOOP_PC))
        l1 = bytearray(REAL_GETTHREADID_L1CALLER)
        struct.pack_into('<I', l1, L1_CALLER_LITERAL_OFFSET, self.RODATA_BASE)
        buf = bytearray(0x7000)
        buf[0:len(stub)] = stub
        buf[self.L2_FILE_OFF:self.L2_FILE_OFF + len(REAL_GETTHREADID_L2CALLER)] = \
            REAL_GETTHREADID_L2CALLER
        buf[self.WRAPPER_FILE_OFF:
            self.WRAPPER_FILE_OFF + len(REAL_GETTHREADID_WRAPPER)] = \
            REAL_GETTHREADID_WRAPPER
        buf[self.L1_FILE_OFF:self.L1_FILE_OFF + len(l1)] = l1
        buf[self.RODATA_BASE - self.TEXT_BASE:
            self.RODATA_BASE - self.TEXT_BASE + 4] = struct.pack('<I', handle)
        buf[self.LOOP_PC - self.TEXT_BASE:self.LOOP_PC - self.TEXT_BASE + 4] = \
            ARM(SELF_LOOP)
        return bytes(buf)

    def _triple(self, handle: int = 0xFFFF8000) -> tuple[bytes, bytes, bytes]:
        payload = self._payload(handle)
        text = (self.TEXT_BASE, 4, 0x4000)
        rodata = (self.RODATA_BASE, 1, 0x40)
        data = (self.DATA_BASE, 2, self.DATA_SIZE)
        bss = 0x100
        exh = make_exheader(text=text, rodata=rodata, data=data, bss=bss,
                            stack=0x10000, kernel_caps=REAL_EXHEADER_KERNEL_CAPS)
        crs = make_crs([(text[0], text[2], 0), (rodata[0], rodata[2], 1),
                        (data[0], data[2] + bss, 2)], bss_size=bss)
        return payload, exh, crs

    def _run(self, handle: int = 0xFFFF8000, thread_queries: str = 'current-id',
             max_instructions: int = 400):
        code, exh_blob, crs_blob = self._triple(handle)
        lay = build_layout(code, parse_exheader(exh_blob),
                           cro.parse_cro('/synth.crs', crs_blob), None, None)
        kernel = kernel_3ds.Kernel3DS('minimal-arbiter',
                                      thread_context='kernel-tls',
                                      thread_queries=thread_queries)
        used = [(lay['segments'][n]['vaddr'], lay['segments'][n]['region_end'])
                for n in ('text', 'rodata', 'data')]
        used.append((lay['bss']['region_start'], lay['bss']['region_end']))
        used.append((lay['stack']['start'], lay['stack']['end']))
        thread = kernel.allocate_main_thread(used)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64, kernel)
        return kernel, thread, lay, runner, runner.run()

    def test_thread_id_through_the_original_wrapper_and_caller(self):
        _kernel, thread, _lay, _runner, r = self._run()
        self.assertEqual(r['stop_category'], 'stopped_budget')
        tid = r['thread_id']
        self.assertIsNotNone(tid)
        assert tid is not None
        self.assertEqual(tid['policy'], 'current-id')
        self.assertEqual(tid['pseudo_handle'], hex(kernel_3ds.CUR_THREAD_HANDLE))
        self.assertEqual(tid['query_count'], 1)
        self.assertEqual(tid['distinct_thread_ids_answered'], [1])
        state = tid['thread_state']
        assert state is not None
        self.assertEqual(state['thread_id'], 1)
        self.assertEqual(state['thread_id'], thread.thread_id)
        self.assertIn('allocated ONCE', state['thread_id_provenance']['source'])
        self.assertEqual(tid['identity_allocator']['issued'], ['0x1'])
        q = tid['queries'][0]
        self.assertEqual(q['svc_number'], '0x37')
        self.assertEqual(q['opcode'], '370000ef')
        self.assertEqual(q['pc'], self.WRAPPER_PC + 4)
        self.assertEqual(q['file_off'], self.WRAPPER_FILE_OFF + 4)
        self.assertEqual(q['thread_handle_r1_at_svc'], kernel_3ds.CUR_THREAD_HANDLE)
        self.assertTrue(q['thread_handle_is_pseudo_current'])
        # R0 is the caller's out pointer (a residue the kernel never reads);
        # the wrapper pushed it 4 bytes below the svc stack pointer.
        self.assertEqual(q['outptr_r0_at_svc'], q['sp_at_svc'] + 4)
        self.assertEqual(q['outptr_before_at_svc'], [0])
        self.assertEqual(q['r4_at_svc'], self.R4_VALUE)
        self.assertEqual(q['caller_field_address'],
                         self.R4_VALUE + CALLER_FIELD_OFFSET)
        self.assertEqual(q['caller_field_before_at_svc'], [0])
        # HLE register outputs: R0=Result, R1=thread id.
        self.assertEqual(q['result'], 0)
        self.assertEqual(q['thread_id'], 1)
        self.assertEqual(q['registers_after']['r0'], 0)
        self.assertEqual(q['registers_after']['r1'], 1)
        self.assertEqual(q['registers_after']['pc'], self.WRAPPER_PC + 8)
        self.assertEqual(q['pseudo_resolved_to']['object'],
                         'ThreadState (Kernel3DS.thread_state)')
        self.assertEqual(q['pseudo_resolved_to']['thread_id'], 1)
        # The TWO real guest stores, at the original instructions.
        stores = q['writer_stores']
        self.assertEqual([s['buffer'] for s in stores],
                         ['wrapper_outptr', 'caller_field_r4_plus_0x38'])
        self.assertTrue(all(s['store_observed'] for s in stores))
        self.assertEqual([s['matching_store']['pc'] for s in stores],
                         [self.WRAPPER_PC + 0xC, self.CALLER_FIELD_PC])
        self.assertEqual([s['matching_store']['value'] for s in stores], [1, 1])
        # Read back from the VM: the wrapper's out slot and the caller's field
        # both hold the id, and the host wrote neither.
        self.assertEqual(q['wrapper_outptr_final'], [1])
        self.assertEqual(q['caller_field_final'], [1])
        self.assertTrue(q['caller_field_holds_thread_id'])
        self.assertEqual(r['segment_write_bytes']['data'], 4)
        self.assertEqual(r['segment_write_bytes']['bss'], 0)
        self.assertEqual(r['segment_write_bytes']['rodata'], 0)
        # data receives ONLY the caller's 4-byte field store; the stack receives
        # the stub/l1 pushes (24 bytes), the wrapper's out-pointer push (4) and
        # the wrapper's own store through that out slot (4) = 32.
        self.assertEqual(r['segment_write_bytes']['stack'], 32)
        self.assertFalse(r['handled_svcs'])

    def test_pseudo_process_handle_stops_failclosed(self):
        _kernel, _thread, _lay, runner, r = self._run(handle=0xFFFF8001)
        self.assertEqual(r['stop_category'], 'thread_id_failclosed')
        d = r['stop_detail']
        self.assertEqual(d['pc'], self.WRAPPER_PC + 4)
        self.assertEqual(d['bytes'], '370000ef')
        self.assertEqual(d['svc_immediate'], 0x37)
        self.assertEqual(d['reason'], 'process_pseudo_handle')
        self.assertEqual(d['thread_handle_r1'], 0xFFFF8001)
        tid = r['thread_id']
        assert tid is not None
        self.assertEqual(tid['query_count'], 0)
        self.assertEqual(tid['queries'], [])
        self.assertEqual(tid['store_observations'], [])
        # Nothing was answered and no guest store happened.
        self.assertEqual(r['segment_write_bytes']['data'], 0)
        self.assertEqual(bytes(runner.uc.mem_read(self.R4_VALUE + CALLER_FIELD_OFFSET,
                                                 4)), b'\x00' * 4)

    def test_unknown_thread_handle_stops_failclosed(self):
        _kernel, _thread, _lay, _runner, r = self._run(handle=0x1234)
        self.assertEqual(r['stop_category'], 'thread_id_failclosed')
        self.assertEqual(r['stop_detail']['reason'], 'unknown_thread_handle')
        tid = r['thread_id']
        assert tid is not None
        self.assertEqual(tid['query_count'], 0)
        self.assertEqual(r['segment_write_bytes']['data'], 0)

    def test_feature_gate_keeps_the_accepted_svc37_stop(self):
        kernel, _thread, _lay, _runner, r = self._run(thread_queries='none')
        self.assertEqual(r['stop_category'], 'svc_unhandled')
        d = r['stop_detail']
        self.assertEqual(d['pc'], self.WRAPPER_PC + 4)
        self.assertEqual(d['bytes'], '370000ef')
        self.assertEqual(d['svc_immediate'], 0x37)
        self.assertNotIn('thread_handle_r1', d)
        self.assertEqual(kernel.thread_id_queries, 0)
        self.assertIsNone(r['thread_id'])
        self.assertEqual(r['segment_write_bytes']['data'], 0)


class ConfigMemoryProfileTests(unittest.TestCase):
    """The explicit old3ds-exheader system profile on a SYNTHETIC image.

    The guest code mirrors the ORIGINAL getter shape (ldr r0,[pc,#4] the
    0x1FF80000 literal; ldr r0,[r0,#0x40]; bx lr) and a write variant, so
    the runner's mapping, read guard and read-back capture are exercised the
    same way the real 0x127D04 read will be, without depending on the
    original image. The exheader caps carry the real flags0 0x34
    (system_mode 3 -> the 0x05000000 APP row of the Old 3DS table).
    """

    TEXT_BASE = 0x100000
    LDR_PC = TEXT_BASE + 4            # the `ldr r0,[r0,#0x40]` instruction
    WRITE_PC = TEXT_BASE + 4          # the `str r1,[r0,#0x40]` instruction
                                       # (the store variant stores second)

    @staticmethod
    def _getter_payload(load_off=0x40, store=False) -> bytes:
        # 0x00 ldr r0,[pc,#0xc]  -> literal @0x14 (the config base)
        # 0x04 ldr r0,[r0,#off]  (the field read under test)
        # 0x08 ldr lr,[pc,#0xc] / bx lr (the store variant loads no second
        #     register and jumps straight to the self-loop)
        # 0x14 literal config base, 0x1c literal self-loop, 0x20 b .
        second = (0xE5800040 if store else
                  0xE5900000 + (load_off & 0xFFF))
        payload = bytearray(0x24)
        if store:
            struct.pack_into('<4I', payload, 0, 0xE59F000C, 0xE5800040,
                             0xE3A01011, 0xE12FFF1E)
        else:
            struct.pack_into('<4I', payload, 0, 0xE59F000C, second,
                             0xE59F100C, 0xE12FFF1E)
        struct.pack_into('<I', payload, 0x14, system_3ds.CONFIG_MEMORY_VADDR)
        struct.pack_into('<I', payload, 0x1C, 0x100000 + 0x20)
        struct.pack_into('<I', payload, 0x20, SELF_LOOP)
        return bytes(payload)

    def _triple(self, payload, flags0=0x34):
        exh = bytearray(make_exheader())
        exh[0x20E] = flags0
        crs = make_crs([(0x100000, 0x80, 0), (0x101000, 0x40, 1),
                        (0x102000, SYN_DATA[2] + SYN_BSS, 2)],
                       bss_size=SYN_BSS)
        return synth_code(payload), bytes(exh), crs

    def _run(self, payload, system_state=None, max_instructions=400):
        code, exh_blob, crs_blob = self._triple(payload)
        lay = build_layout(code, parse_exheader(exh_blob),
                           cro.parse_cro('/synth.crs', crs_blob), None, None)
        kernel = kernel_3ds.Kernel3DS('minimal-memory-query',
                                       system_state=system_state)
        runner = code_boot.Runner(lay, code, max_instructions, 16, 64, kernel)
        return runner, runner.run()

    def test_default_profile_keeps_the_unmapped_read_boundary(self):
        _runner, r = self._run(self._getter_payload())
        self.assertIsNone(r['system_profile'])
        self.assertEqual(r['stop_category'], 'unmapped_access')
        d = r['stop_detail']
        self.assertEqual(d['kind'], 'read')
        self.assertEqual(d['addr'], system_3ds.CONFIG_MEMORY_VADDR + 0x40)
        self.assertEqual(d['size'], 4)
        self.assertEqual(d['pc'], self.LDR_PC)
        self.assertEqual(d['bytes'], '400090e5')
        self.assertEqual(d['segment'], 'other')
        # No config region exists in the accepted baseline's VMA model.
        for region in (r['memory_map'] or {})['registered_regions']:
            self.assertNotEqual(region['base'],
                                hex(system_3ds.CONFIG_MEMORY_VADDR))

    def test_original_ldr_reads_the_mapped_field_natively(self):
        _code, exh_blob, _crs = self._triple(self._getter_payload())
        system_state = system_3ds.select_profile(exh_blob, 'old3ds-exheader')
        _runner, r = self._run(self._getter_payload(), system_state)
        # The load succeeded on the CPU and the run went on to the budget.
        self.assertEqual(r['stop_category'], 'stopped_budget')
        sp = r['system_profile']
        self.assertIsNotNone(sp)
        self.assertEqual(sp['bytes_known'], 16)
        self.assertEqual(sp['bytes_unknown'], 0x1000 - 16)
        self.assertEqual(sp['read_observation_count'], 1)
        obs = sp['read_observations'][0]
        self.assertEqual(obs['field'], 'APPMEMALLOC')
        cap = obs['captures'][0]
        self.assertEqual(cap['pc'], self.LDR_PC)
        self.assertEqual(cap['address'],
                         hex(system_3ds.CONFIG_MEMORY_VADDR + 0x40))
        self.assertEqual(cap['value'], 0x05000000)
        self.assertEqual(cap['expected_value'], 0x05000000)
        self.assertEqual(cap['instruction']['mnemonic'], 'ldr')
        # The register the ORIGINAL instruction names holds the read value at
        # the next instruction: the LDR was executed by the CPU, never by the
        # host (registers_before still carries the base address).
        self.assertEqual(cap['registers_before']['r0'],
                         system_3ds.CONFIG_MEMORY_VADDR)
        self.assertEqual(cap['destination_register'], 'r0')
        self.assertEqual(cap['destination_value_after'], 0x05000000)
        self.assertTrue(cap['destination_holds_the_read_value'])
        self.assertTrue(sp['all_reads_of_known_fields_only'])
        # The ACTUAL mapping, read back from the VMA model built from this
        # run's real engine mappings and cross-checked in setup.
        am = sp['actual_mapping']
        self.assertTrue(am['registered_in_guest_vma_model'])
        self.assertEqual(am['perm'], 1)
        self.assertEqual(am['state'], 6)
        self.assertEqual(am['state_name'], 'Shared')
        self.assertTrue(r['memory_map_engine_check']['match'])
        bases = [region['base'] for region
                 in r['memory_map']['registered_regions']]
        self.assertIn(system_3ds.CONFIG_MEMORY_VADDR, bases)

    def test_unknown_config_byte_read_stops(self):
        system_state = system_3ds.select_profile(
            self._triple(self._getter_payload())[1], 'old3ds-exheader')
        _runner, r = self._run(self._getter_payload(load_off=0x34),
                               system_state)
        self.assertEqual(r['stop_category'], 'config_memory_unknown_read')
        d = r['stop_detail']
        self.assertEqual(d['addr'], system_3ds.CONFIG_MEMORY_VADDR + 0x34)
        self.assertEqual(d['size'], 4)
        self.assertEqual(d['pc'], self.LDR_PC)
        self.assertEqual(d['unknown_bytes'],
                         [hex(system_3ds.CONFIG_MEMORY_VADDR + 0x34 + i)
                          for i in range(4)])
        sp = r['system_profile']
        self.assertEqual(sp['read_observation_count'], 0)
        self.assertEqual(sp['read_observations'], [])

    def test_guest_write_to_the_config_page_is_a_protection_fault(self):
        system_state = system_3ds.select_profile(
            self._triple(self._getter_payload())[1], 'old3ds-exheader')
        runner, r = self._run(self._getter_payload(store=True), system_state)
        self.assertEqual(r['stop_category'], 'permission_violation')
        d = r['stop_detail']
        self.assertEqual(d['kind'], 'write')
        self.assertEqual(d['addr'], system_3ds.CONFIG_MEMORY_VADDR + 0x40)
        self.assertEqual(d['pc'], self.WRITE_PC)
        self.assertEqual(d['segment'], 'config_memory')
        self.assertEqual(d['config_page_fault']['page'],
                         hex(system_3ds.CONFIG_MEMORY_VADDR))
        # The store never landed: the mapped field still holds the
        # kernel-initialized value and no guest write was recorded.
        self.assertEqual(bytes(runner.uc.mem_read(
            system_3ds.CONFIG_MEMORY_VADDR + 0x40, 4)),
            (0x05000000).to_bytes(4, 'little'))
        self.assertEqual(r['segment_write_bytes']['config_memory'], 0)
        self.assertEqual(r['system_profile']['read_observation_count'], 0)

    def test_kernel_direct_read_guard_matches_the_cpu_mask(self):
        # The host's own uc.mem_read path (the port-name reader's byte check)
        # must apply the SAME known-byte mask as the CPU read guard: an
        # unknown config byte is refused BEFORE any engine read -- no capture,
        # no pending readback, no connection side effect -- a known field
        # byte is still readable, and the original rodata name read keeps its
        # byte-by-byte NUL page-tail semantics.
        system_state = system_3ds.select_profile(
            self._triple(self._getter_payload())[1], 'old3ds-exheader')
        runner, _r = self._run(self._getter_payload(), system_state)
        base = system_3ds.CONFIG_MEMORY_VADDR
        # The run's ORIGINAL guest LDR already captured its field read;
        # the refused host read below must add nothing to that.
        captures_before = sum(len(w['captures'])
                              for w in runner.config_read_watches)
        # Unknown byte on the mapped, readable config page: refused here.
        ok, reason, detail = runner._guest_byte_readable(base + 0x34)
        self.assertFalse(ok)
        self.assertEqual(reason, 'config_memory_unknown_read')
        self.assertEqual(detail['address'], hex(base + 0x34))
        self.assertEqual(detail['unknown_bytes'], [hex(base + 0x34)])
        self.assertEqual(detail['page'], hex(base))
        # ...and nothing was read or captured by the refused host read.
        self.assertIsNone(runner._pending_config_read)
        self.assertEqual(sum(len(w['captures'])
                             for w in runner.config_read_watches),
                         captures_before)
        kernel = runner.kernel
        assert kernel is not None  # this fixture always passes a kernel
        self.assertEqual(kernel.connect_count, 0)
        # Known field byte: readable through the same helper, and the value
        # comes from the mapped field.
        ok, reason, detail = runner._guest_byte_readable(base + 0x40)
        self.assertTrue(ok)
        self.assertIsNone(reason)
        self.assertIsNone(detail)
        value = struct.unpack('<I', bytes(runner.uc.mem_read(base + 0x40, 4)))[0]
        self.assertEqual(value, 0x05000000)
        # Original rodata srv-name read: unaffected, byte-by-byte NUL tail.
        name = runner._read_port_name_from_guest(runner.uc, 0x101000)
        self.assertTrue(name['ok'])
        self.assertTrue(name['terminated'])
        self.assertEqual(name['length'], 0)


if __name__ == '__main__':
    unittest.main(verbosity=2)
