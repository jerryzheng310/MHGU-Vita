"""Unit tests for system_3ds.py -- the read-only CONFIG_MEMORY model.

The exheader caps bytes used here are the REAL MHXX exheader bytes
(references/repacks/3ds_pack/decrypted/exheader.bin, file offset 0x200..0x210:
`00711900 00000400 02000000 03013430 9e00...`), embedded as constants so the
tests are self-contained, and one test re-reads the real file when it exists
to prove the embedded constants still match the on-disk artifact.
"""
import struct
import unittest
from pathlib import Path

import system_3ds
from system_3ds import SystemProfileError, select_profile

# REAL MHXX exheader caps block bytes (exheader file offset 0x200, 32 bytes):
# program_id 0x0004000000197100, core_version 0x00000002, n3ds_cpu_flags 0x03,
# n3ds_mode 0x01, flags0 0x34 (system_mode = bits[4:7] = 3), priority 0x30,
# core1_schedule_flags 0x009E.
REAL_CAPS_BYTES = bytes.fromhex('007119000000040002000000030134309e00'
                                + '00' * 16)
REAL_EXHEADER_PATH = (Path(__file__).resolve().parents[2]
                      / 'references/repacks/3ds_pack/decrypted/exheader.bin')


def exheader_with_flags0(flags0: int) -> bytes:
    """A 0x400-byte exheader whose caps block carries the given flags0 byte."""
    b = bytearray(0x400)
    b[system_3ds.LOCAL_CAPS_OFFSET + 0x0E] = flags0
    return bytes(b)


class CapsParseTests(unittest.TestCase):
    def test_real_exheader_parses_to_mode_3(self):
        blob = bytearray(0x400)
        blob[system_3ds.LOCAL_CAPS_OFFSET:
             system_3ds.LOCAL_CAPS_OFFSET + len(REAL_CAPS_BYTES)] = REAL_CAPS_BYTES
        caps = system_3ds.parse_arm11_system_local_caps(bytes(blob))
        self.assertEqual(caps['block_offset'], 0x200)
        self.assertEqual(caps['program_id'], 0x0004000000197100)
        self.assertEqual(caps['core_version'], 0x00000002)
        self.assertEqual(caps['n3ds_cpu_flags'], 0x03)
        self.assertEqual(caps['n3ds_mode'], 0x01)
        self.assertEqual(caps['flags0'], 0x34)
        self.assertEqual(caps['flags0_raw_hex'], '0x34')
        # system_mode = flags0 bits[4:7] -- the real cap bitfield of this title.
        self.assertEqual(caps['system_mode'], 3)
        self.assertEqual(caps['priority'], 0x30)
        self.assertEqual(caps['core1_schedule_flags'], 0x009E)
        self.assertIn('ncch_container.h:169', caps['source'])

    def test_real_file_matches_the_embedded_bytes(self):
        if not REAL_EXHEADER_PATH.is_file():
            self.skipTest('real exheader not present in this checkout')
        blob = REAL_EXHEADER_PATH.read_bytes()
        self.assertEqual(blob[0x200:0x200 + len(REAL_CAPS_BYTES)], REAL_CAPS_BYTES)
        caps = system_3ds.parse_arm11_system_local_caps(blob)
        self.assertEqual(caps['system_mode'], 3)
        self.assertEqual(caps['program_id'], 0x0004000000197100)

    def test_flags0_bitfield_positions(self):
        # ideal_processor bits[1:0], affinity_mask bits[3:2], system_mode bits[7:4].
        for flags0, expected in ((0b0000_0011, 0), (0b0011_0000, 3),
                                  (0b0100_0000, 4), (0b1000_0000, 8),
                                  (0b0011_0100, 3), (0b1111_1111, 15)):
            self.assertEqual((flags0 >> 4) & 0xF, expected)

    def test_wrong_length_fails_closed(self):
        with self.assertRaises(SystemProfileError):
            system_3ds.parse_arm11_system_local_caps(bytes(0x400 - 1))


class ProfileSelectionTests(unittest.TestCase):
    def test_mode_3_selects_the_real_rows(self):
        state = select_profile(exheader_with_flags0(0x34), 'old3ds-exheader')
        self.assertEqual(state.profile, 'old3ds-exheader')
        self.assertEqual(state.mode, 3)
        self.assertEqual(state.mode_name, 'Dev2')
        self.assertEqual(state.sizes, (0x05000000, 0x01C00000, 0x01400000))
        self.assertEqual(sum(state.sizes), system_3ds.OLD_3DS_FCRAM_SIZE)
        rec = state.as_record()
        self.assertTrue(rec['fcram_sum_check']['sum_equals_old_fcram_128mib'])
        self.assertIn('memory.cpp:30-41',
                      rec['region_size_table_source'])

    def test_every_old_row_is_selectable(self):
        for flags0, (mode, app, sys_, base) in {
            0x00: (0, 0x04000000, 0x02C00000, 0x01400000),
            0x20: (2, 0x06000000, 0x00C00000, 0x01400000),
            0x30: (3, 0x05000000, 0x01C00000, 0x01400000),
            0x40: (4, 0x04800000, 0x02400000, 0x01400000),
            0x50: (5, 0x02000000, 0x04C00000, 0x01400000),
        }.items():
            state = select_profile(exheader_with_flags0(flags0),
                                   'old3ds-exheader')
            self.assertEqual(state.mode, mode)
            self.assertEqual(state.sizes, (app, sys_, base))
            self.assertEqual(sum(state.sizes), 0x08000000)

    def test_unused_row_1_fails_closed(self):
        with self.assertRaises(SystemProfileError):
            select_profile(exheader_with_flags0(0x10), 'old3ds-exheader')

    def test_new3ds_rows_are_not_selectable_under_the_old_profile(self):
        for flags0 in (0x60, 0x70):
            with self.assertRaises(SystemProfileError) as cm:
                select_profile(exheader_with_flags0(flags0), 'old3ds-exheader')
            self.assertIn('New 3DS', str(cm.exception))

    def test_undefined_mode_fails_closed(self):
        with self.assertRaises(SystemProfileError):
            select_profile(exheader_with_flags0(0xF0), 'old3ds-exheader')

    def test_unknown_profile_name_fails_closed(self):
        with self.assertRaises(SystemProfileError):
            select_profile(exheader_with_flags0(0x34), 'new3ds-exheader')


class ConfigPageKnownMaskTests(unittest.TestCase):
    def setUp(self):
        self.state = select_profile(exheader_with_flags0(0x34),
                                     'old3ds-exheader')

    def test_exactly_16_bytes_are_known(self):
        self.assertEqual(self.state.known_bytes(), 16)
        self.assertEqual(self.state.unknown_bytes(), 0x1000 - 16)
        known_offsets = [i for i in range(0x1000) if self.state.known[i]]
        self.assertEqual(known_offsets,
                         [0x30, 0x31, 0x32, 0x33,
                          0x40, 0x41, 0x42, 0x43,
                          0x44, 0x45, 0x46, 0x47,
                          0x48, 0x49, 0x4A, 0x4B])

    def test_field_values_are_the_table_row_in_le_bytes(self):
        page = self.state.page
        self.assertEqual(struct.unpack_from('<I', page, 0x30)[0], 3)
        self.assertEqual(struct.unpack_from('<I', page, 0x40)[0], 0x05000000)
        self.assertEqual(struct.unpack_from('<I', page, 0x44)[0], 0x01C00000)
        self.assertEqual(struct.unpack_from('<I', page, 0x48)[0], 0x01400000)
        # The four fields of the record carry offset/vaddr/raw bytes/source.
        fields = {f['name']: f for f in self.state.fields}
        self.assertEqual(fields['APPMEMTYPE']['offset'], 0x30)
        self.assertEqual(fields['APPMEMALLOC']['offset'], 0x40)
        self.assertEqual(fields['SYSMEMALLOC']['offset'], 0x44)
        self.assertEqual(fields['BASEMEMALLOC']['offset'], 0x48)
        self.assertEqual(fields['APPMEMALLOC']['raw_bytes_hex'],
                         '00000005'.replace('00000005',
                                             struct.pack('<I', 0x05000000).hex()))
        self.assertEqual(fields['APPMEMALLOC']['vaddr'], '0x1ff80040')
        self.assertIn('config_mem.h', fields['APPMEMALLOC']['source'])

    def test_other_page_bytes_stay_uninitialized_zero_in_storage(self):
        # Storage zeros are NOT the same as known: the mask, not the bytes,
        # licenses guest reads. Firmware words must remain unknown.
        for off in (0x00, 0x18, 0x20, 0x34, 0x4C, 0x60, 0xFFC):
            self.assertEqual(self.state.page[off], 0)
            self.assertEqual(self.state.known[off], 0)

    def test_guard_read_accepts_a_known_field(self):
        ok, unknown = self.state.guard_read(system_3ds.CONFIG_MEMORY_VADDR + 0x40, 4)
        self.assertTrue(ok)
        self.assertEqual(unknown, [])

    def test_guard_read_refuses_an_unknown_offset(self):
        ok, unknown = self.state.guard_read(system_3ds.CONFIG_MEMORY_VADDR + 0x34, 4)
        self.assertFalse(ok)
        self.assertEqual(unknown, [system_3ds.CONFIG_MEMORY_VADDR + 0x34 + i
                                    for i in range(4)])

    def test_guard_read_refuses_a_cross_field_read(self):
        # 0x38..0x3C spans the padding between APPMEMTYPE and APPMEMALLOC.
        ok, unknown = self.state.guard_read(system_3ds.CONFIG_MEMORY_VADDR + 0x38, 4)
        self.assertFalse(ok)
        self.assertEqual(len(unknown), 4)

    def test_guard_read_refuses_a_read_that_leaves_the_page(self):
        ok, unknown = self.state.guard_read(system_3ds.CONFIG_MEMORY_VADDR_END - 4, 8)
        self.assertFalse(ok)
        # The only endpoint outside the page is the far end of the extent.
        self.assertEqual(unknown, [system_3ds.CONFIG_MEMORY_VADDR_END + 4])

    def test_covers_classification(self):
        base = system_3ds.CONFIG_MEMORY_VADDR
        self.assertEqual(self.state.covers(base + 0x40, 4), 'inside')
        self.assertEqual(self.state.covers(base - 4, 4), 'outside')
        self.assertEqual(self.state.covers(base + 0x1000, 4), 'outside')
        self.assertEqual(self.state.covers(base + 0xFFE, 8),
                         'crosses_page_boundary')

    def test_read_watches_cover_exactly_the_known_fields(self):
        watches = self.state.read_watches()
        self.assertEqual([w['base'] for w in watches],
                         [system_3ds.CONFIG_MEMORY_VADDR + 0x30,
                          system_3ds.CONFIG_MEMORY_VADDR + 0x40,
                          system_3ds.CONFIG_MEMORY_VADDR + 0x44,
                          system_3ds.CONFIG_MEMORY_VADDR + 0x48])
        self.assertEqual([w['expected_value'] for w in watches],
                         [3, 0x05000000, 0x01C00000, 0x01400000])
        self.assertEqual([w['size'] for w in watches], [4, 4, 4, 4])

    def test_page_is_disjoint_from_the_tls_area(self):
        self.assertEqual(system_3ds.CONFIG_MEMORY_VADDR_END,
                         system_3ds.TLS_AREA_VADDR - 0x1000)


if __name__ == '__main__':
    unittest.main(verbosity=2)
