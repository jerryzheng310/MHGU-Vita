#!/usr/bin/env python3
"""Regression tests for fix_inputs.py --verify-only read-only semantics.

Synthetic small derived files; parse_cia / read_ncch / CODE_* constants are
mocked so no 2GB sample is needed, but every file read and every sha256 in
the code under test is real. A write-spy raises on any Path mkdir / unlink /
write, so both the success and the failure verify-only paths must perform
zero writes.
"""
from __future__ import annotations

import contextlib
import hashlib
import io
import struct
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import fix_inputs


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def build_image(code_payload: bytes, banner: bytes) -> bytes:
    header = bytearray(0x200)
    header[0:8] = b'.code\0\0\0'
    struct.pack_into('<II', header, 8, 0, len(code_payload))
    header[16:22] = b'banner'
    struct.pack_into('<II', header, 24, len(code_payload), len(banner))
    header[0x1E0:0x200] = bytes.fromhex(sha(code_payload))
    header[0x1C0:0x1E0] = bytes.fromhex(sha(banner))
    return bytes(header) + code_payload + banner


class WriteSpy:
    """Fail loudly if verify-only attempts any filesystem write."""

    def install(self, case: unittest.TestCase) -> WriteSpy:
        calls: list[str] = []
        self.calls = calls
        for name in ('mkdir', 'unlink', 'write_bytes', 'write_text',
                     'touch', 'rename'):
            orig = getattr(Path, name)

            def spy(*a, _n=name, _o=orig, **k):
                calls.append(_n)
                raise AssertionError(f'verify-only attempted Path.{_n}()')

            patcher = mock.patch.object(Path, name, spy)
            patcher.start()
            case.addCleanup(patcher.stop)
        orig_open = Path.open

        def open_spy(self, mode='r', *a, **k):
            if any(c in mode for c in 'wax+'):
                calls.append(f'open({mode})')
                raise AssertionError(f'verify-only attempted open({mode!r})')
            return orig_open(self, mode, *a, **k)

        patcher = mock.patch.object(Path, 'open', open_spy)
        patcher.start()
        case.addCleanup(patcher.stop)
        return self


def tree_state(root: Path) -> dict:
    state = {}
    for p in sorted(root.rglob('*')):
        if p.is_file():
            st = p.stat()
            state[str(p.relative_to(root))] = (st.st_mtime_ns, st.st_size,
                                               sha(p.read_bytes()))
    return state


class VerifyOnlyTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix='fix_inputs_test.'))
        self.out = self.tmp / 'out'
        (self.out / 'exefs').mkdir(parents=True)
        self.c0 = b'NCCH-ish fake content0 payload'
        self.c1 = b'content1 payload bytes'
        self.code_payload = b'CODE' * 64
        self.banner = b'B' * 32
        self.image = build_image(self.code_payload, self.banner)
        self.decompressed = b'DECOMPRESSED' * 10
        (self.out / 'content0.cxi').write_bytes(self.c0)
        (self.out / 'content1.cfa').write_bytes(self.c1)
        (self.out / 'exefs.bin').write_bytes(self.image)
        (self.out / 'exefs' / 'code.decompressed.bin').write_bytes(
            self.decompressed)
        self.cia = self.tmp / 'fake.cia'
        self.cia.write_bytes(b'fake cia header')
        self.pack = self.tmp / 'pack'
        (self.pack / 'decrypted' / 'exefs').mkdir(parents=True)
        (self.pack / 'decrypted' / 'exefs' / 'code').write_bytes(
            self.code_payload)
        (self.pack / 'decrypted' / 'exefs' / 'banner').write_bytes(self.banner)
        self.manifest = self.out / 'manifest.json'
        self.manifest.write_text('{"contents": [], "ok": true}\n')
        self._patch_cia()
        self._patch_ncch()
        mock.patch.object(fix_inputs, 'CODE_SIZE',
                          len(self.decompressed)).start()
        mock.patch.object(fix_inputs, 'CODE_SHA256',
                          sha(self.decompressed)).start()
        self.addCleanup(mock.patch.stopall)

    def _patch_cia(self, c1_size=None, c1_hash=None):
        meta = {'contents': [
            {'index': 0, 'size': len(self.c0), 'sha256_tmd': sha(self.c0),
             'included': True, 'cia_offset': 0},
            {'index': 1,
             'size': len(self.c1) if c1_size is None else c1_size,
             'sha256_tmd': sha(self.c1) if c1_hash is None else c1_hash,
             'included': True, 'cia_offset': 0},
        ]}
        mock.patch.object(fix_inputs, 'parse_cia',
                          return_value=meta).start()

    def _patch_ncch(self):
        ncch = {'sections': {'exefs': {'size': len(self.image)}},
                'exefs_superblock_hash': sha(self.image[:0x200])}
        mock.patch.object(fix_inputs, 'read_ncch',
                          return_value=ncch).start()

    def run_verify(self):
        buf = io.StringIO()
        spy = WriteSpy().install(self)
        before = tree_state(self.tmp)
        with contextlib.redirect_stdout(buf):
            rc = fix_inputs.main(['--verify-only', '--cia', str(self.cia),
                                  '--pack', str(self.pack),
                                  '--out', str(self.out)])
        after = tree_state(self.tmp)
        self.assertEqual(spy.calls, [], 'verify-only performed writes')
        self.assertEqual(before, after, 'verify-only changed the tree')
        return rc, buf.getvalue()

    def test_success_is_read_only(self):
        rc, out = self.run_verify()
        self.assertEqual(rc, 0, out)
        self.assertIn('PASSED', out)

    def test_content1_corrupt_fails(self):
        (self.out / 'content1.cfa').write_bytes(b'CORRUPT content1 payload')
        rc, out = self.run_verify()
        self.assertEqual(rc, 1)
        self.assertIn('content1.cfa', out)
        self.assertIn('FAILED', out)

    def test_exefs_member_corrupt_fails(self):
        bad = bytearray(self.image)
        pos = 0x200 + len(self.code_payload) + 3  # inside banner
        bad[pos] ^= 0xFF
        (self.out / 'exefs.bin').write_bytes(bytes(bad))
        rc, out = self.run_verify()
        self.assertEqual(rc, 1)
        self.assertIn('banner', out)
        self.assertIn('FAILED', out)

    def test_code_output_corrupt_fails(self):
        (self.out / 'exefs' / 'code.decompressed.bin').write_bytes(b'short')
        self.setUp_patch_for_short_code()
        rc, out = self.run_verify()
        self.assertEqual(rc, 1)
        self.assertIn('code.decompressed.bin', out)
        self.assertIn('FAILED', out)

    def setUp_patch_for_short_code(self):
        mock.patch.object(fix_inputs, 'CODE_SIZE', 999_999).start()
        mock.patch.object(fix_inputs, 'CODE_SHA256', 'ab' * 32).start()

    def test_missing_out_dir_fails_without_creating(self):
        missing_out = self.tmp / 'no-such-dir'
        spy = WriteSpy().install(self)
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = fix_inputs.main(['--verify-only', '--cia', str(self.cia),
                                  '--pack', str(self.pack),
                                  '--out', str(missing_out)])
        self.assertEqual(rc, 1)
        self.assertFalse(missing_out.exists(),
                         'verify-only created the missing out dir')
        self.assertEqual(spy.calls, [])
        self.assertIn('derived directory missing', buf.getvalue())

    def test_missing_derived_file_fails(self):
        # Delete via os to avoid the write spy? The spy is installed inside
        # run_verify, so remove the file before installing it.
        import os
        os.remove(self.out / 'exefs.bin')
        spy = WriteSpy().install(self)
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = fix_inputs.main(['--verify-only', '--cia', str(self.cia),
                                  '--pack', str(self.pack),
                                  '--out', str(self.out)])
        self.assertEqual(rc, 1)
        self.assertIn('exefs.bin', buf.getvalue())
        self.assertEqual(spy.calls, [])

    def test_manifest_booleans_not_trusted(self):
        # A manifest claiming success must not mask a corrupt content1.
        self.manifest.write_text('{"contents": [{"sha256_matches_tmd": true}],'
                                 ' "ok": true}\n')
        (self.out / 'content1.cfa').write_bytes(b'CORRUPT content1 payload')
        rc, out = self.run_verify()
        self.assertEqual(rc, 1)
        self.assertIn('FAILED', out)


if __name__ == '__main__':
    unittest.main(verbosity=2)
