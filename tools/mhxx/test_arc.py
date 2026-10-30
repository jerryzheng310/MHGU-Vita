"""Offline regression tests for arc.py bounds and extraction naming.

Runs entirely on synthetic archives built in a TemporaryDirectory; the real
119.arc check is read-only and skipped when that sample is absent.

  python3 -m unittest -v test_arc.py
"""
from __future__ import annotations

import tempfile
import unittest
import zlib
from pathlib import Path

import arc as arcmod

REAL_119 = (Path(__file__).resolve().parents[2]
            / 'references/repacks/3ds_pack/romfs/arc/weapon/w07/119.arc')

HEADER = arcmod.HEADER
ENTRY = arcmod.ENTRY


def build_arc(members: list[dict]) -> bytes:
    """Serialise members: {name, raw, type_hash?, declared?, flags?}."""
    count = len(members)
    table_end = HEADER.size + ENTRY.size * count
    table = bytearray()
    payload = bytearray()
    offset = table_end
    for m in members:
        raw = m['raw']
        name = m['name'].encode('ascii')
        assert len(name) < 64, name
        declared = m['declared'] if 'declared' in m else len(zlib.decompress(raw))
        flags = m.get('flags', 2)
        table += ENTRY.pack(name + b'\0' * (64 - len(name)),
                            m.get('type_hash', 0x11111111),
                            len(raw), declared | (flags << 29), offset)
        payload += raw
        offset += len(raw)
    return HEADER.pack(b'ARC\0', 0x11, count, 0) + bytes(table) + bytes(payload)


class ArcTempCase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.addCleanup(self._tmp.cleanup)

    def make(self, members: list[dict], name: str = 'test.arc') -> Path:
        path = self.tmp / name
        path.write_bytes(build_arc(members))
        return path

    def member(self, path: Path, index: int = 0, **kw) -> bytes:
        arc = arcmod.Arc(path, **kw)
        return arc.member_data(arc.entries[index])


class TestBoundedDecompression(ArcTempCase):
    def test_normal_roundtrip(self):
        a, b = b'hello mrl payload', bytes(range(256)) * 8
        p = self.make([{'name': 'a\\bm', 'raw': zlib.compress(a), 'type_hash': 0xaa},
                       {'name': 'c/d', 'raw': zlib.compress(b), 'type_hash': 0xbb}])
        arc = arcmod.Arc(p)
        self.assertEqual([e.name for e in arc.entries], ['a\\bm', 'c/d'])
        self.assertEqual([m for _, m in arc.iter_members()], [a, b])

    def test_declared_over_limit_rejected_before_decompress(self):
        # Payload is tiny; only the *declared* size is hostile (512 MiB mask).
        p = self.make([{'name': 'big', 'raw': zlib.compress(b'x' * 64),
                        'declared': 0x1fffffff}])
        with self.assertRaises(arcmod.ArcError) as cm:
            self.member(p)
        self.assertIn('declared size', str(cm.exception))
        self.assertIn('exceeds limit', str(cm.exception))
        # Configurable, and a small explicit limit trips on a real 1000-byte member.
        q = self.make([{'name': 'big', 'raw': zlib.compress(b'x' * 1000)}])
        with self.assertRaises(arcmod.ArcError):
            self.member(q, max_member_size=512)
        self.assertEqual(self.member(q, max_member_size=4096), b'x' * 1000)

    def test_compressed_over_limit_rejected(self):
        p = self.make([{'name': 'c', 'raw': zlib.compress(b'y' * 5000)}])
        with self.assertRaises(arcmod.ArcError) as cm:
            self.member(p, max_compressed_size=16)
        self.assertIn('compressed size', str(cm.exception))

    def test_output_beyond_small_declared_rejected(self):
        p = self.make([{'name': 's', 'raw': zlib.compress(b'z' * 4096),
                        'declared': 10}])
        with self.assertRaises(arcmod.ArcError) as cm:
            self.member(p)
        self.assertIn('exceeds declared size', str(cm.exception))

    def test_truncated_stream_rejected(self):
        raw = zlib.compress(b'w' * 2000)
        p = self.make([{'name': 't', 'raw': raw[: len(raw) // 2], 'declared': 2000}])
        with self.assertRaises(arcmod.ArcError):
            self.member(p)

    def test_truncated_stream_short_header_rejected(self):
        raw = zlib.compress(b'w' * 50)
        p = self.make([{'name': 't', 'raw': raw[:2], 'declared': 50}])
        with self.assertRaises(arcmod.ArcError):
            self.member(p)

    def test_trailing_garbage_after_zlib_rejected(self):
        p = self.make([{'name': 'g', 'raw': zlib.compress(b'v' * 32) + b'JUNK',
                        'declared': 32}])
        with self.assertRaises(arcmod.ArcError) as cm:
            self.member(p)
        self.assertIn('trailing bytes', str(cm.exception))

    def test_short_output_length_mismatch_rejected(self):
        p = self.make([{'name': 'm', 'raw': zlib.compress(b'u' * 5),
                        'declared': 99}])
        with self.assertRaises(arcmod.ArcError) as cm:
            self.member(p)
        self.assertIn('size 5 != 99', str(cm.exception))

    def test_unsupported_flags_rejected(self):
        p = self.make([{'name': 'f', 'raw': zlib.compress(b'q'), 'flags': 1}])
        with self.assertRaises(arcmod.ArcError):
            self.member(p)


class TestExtraction(ArcTempCase):
    def test_same_name_different_type_both_kept(self):
        mrl, mod = b'MRLDATA-one', b'MODDATA-two'
        p = self.make([{'name': 'weapon\\w07\\ken119', 'raw': zlib.compress(mrl),
                        'type_hash': 0x2749C8A8},
                       {'name': 'weapon\\w07\\ken119', 'raw': zlib.compress(mod),
                        'type_hash': 0x58A15856}])
        out = self.tmp / 'out'
        written = arcmod.Arc(p).extract_to(out)
        self.assertEqual(len(written), 2)
        names = sorted(t.relative_to(out).as_posix() for t in written)
        self.assertEqual(names, ['weapon/w07/ken119.2749c8a8',
                                 'weapon/w07/ken119.58a15856'])
        self.assertEqual((out / 'weapon/w07/ken119.2749c8a8').read_bytes(), mrl)
        self.assertEqual((out / 'weapon/w07/ken119.58a15856').read_bytes(), mod)

    def test_duplicate_name_and_type_not_overwritten(self):
        p = self.make([{'name': 'dup', 'raw': zlib.compress(b'first'),
                        'type_hash': 0x1},
                       {'name': 'dup', 'raw': zlib.compress(b'second'),
                        'type_hash': 0x1}])
        out = self.tmp / 'out'
        written = arcmod.Arc(p).extract_to(out)
        self.assertEqual(sorted(t.name for t in written), ['dup.00000001',
                                                           'dup.00000001.1'])
        self.assertEqual((out / 'dup.00000001').read_bytes(), b'first')
        self.assertEqual((out / 'dup.00000001.1').read_bytes(), b'second')
        # Deterministic: a repeat run into a fresh dir yields the same names.
        out2 = self.tmp / 'out2'
        again = arcmod.Arc(p).extract_to(out2)
        self.assertEqual([t.name for t in again], [t.name for t in written])

    def test_existing_target_never_overwritten(self):
        p = self.make([{'name': 'x/y', 'raw': zlib.compress(b'new'),
                        'type_hash': 0x2}])
        out = self.tmp / 'out'
        target = out / 'x/y.00000002'
        target.parent.mkdir(parents=True)
        target.write_bytes(b'OLD')
        with self.assertRaises(arcmod.ArcError) as cm:
            arcmod.Arc(p).extract_to(out)
        self.assertIn('refuses to overwrite', str(cm.exception))
        self.assertEqual(target.read_bytes(), b'OLD')

    def test_dotdot_and_absolute_paths_rejected(self):
        p = self.make([{'name': '..\\evil', 'raw': zlib.compress(b'e')}])
        out = self.tmp / 'out'
        with self.assertRaises(arcmod.ArcError) as cm:
            arcmod.Arc(p).extract_to(out)
        self.assertIn('unsafe member path', str(cm.exception))
        self.assertFalse((self.tmp / 'evil.00000000').exists())
        q = self.make([{'name': '/etc/evil', 'raw': zlib.compress(b'e')}])
        with self.assertRaises(arcmod.ArcError):
            arcmod.Arc(q).extract_to(out)

    def test_backslash_traversal_rejected(self):
        p = self.make([{'name': 'a\\..\\..\\evil', 'raw': zlib.compress(b'e')}])
        with self.assertRaises(arcmod.ArcError):
            arcmod.Arc(p).extract_to(self.tmp / 'out')

    def test_symlink_escape_rejected(self):
        outside = self.tmp / 'outside'
        outside.mkdir()
        out = self.tmp / 'out'
        out.mkdir()
        (out / 'link').symlink_to(outside)
        p = self.make([{'name': 'link\\sub\\f', 'raw': zlib.compress(b'f')}])
        with self.assertRaises(arcmod.ArcError) as cm:
            arcmod.Arc(p).extract_to(out)
        self.assertIn('escapes output dir', str(cm.exception))
        self.assertEqual(list(outside.iterdir()), [])

    def test_cli_extract_help_mentions_naming(self):
        import contextlib
        import io
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf), self.assertRaises(SystemExit) as cm:
            arcmod._main(['extract', '--help'])
        self.assertEqual(cm.exception.code, 0)
        self.assertIn('type-hash', buf.getvalue())
        self.assertIn('8 hex type hash', arcmod.__doc__ or '')


@unittest.skipUnless(REAL_119.is_file(), f'real sample {REAL_119} not present')
class TestReal119ReadOnly(unittest.TestCase):
    def test_all_six_members_parse(self):
        before = REAL_119.stat().st_mtime_ns
        arc = arcmod.Arc(REAL_119)
        entries = arc.entries
        self.assertEqual(len(entries), 6)
        seen = set()
        for entry, payload in arc.iter_members():
            self.assertEqual(len(payload), entry.declared_size)
            key = (entry.name, entry.type_hash)
            self.assertNotIn(key, seen)
            seen.add(key)
            name = arc.member_filename(entry)
            self.assertRegex(name, r'\.[0-9a-f]{8}$')
            seen.add((name,))
        self.assertEqual(len(seen), 12)  # 6 unique keys + 6 unique file names
        # Same-named members 4/5 keep distinct output names.
        names = [arc.member_filename(e) for e in entries]
        self.assertEqual(len(set(names)), 6)
        self.assertEqual(sorted(n for n in names if 'ken119' in n),
                         ['weapon/w07/swo119/ken119.2749c8a8',
                          'weapon/w07/swo119/ken119.58a15856'])
        self.assertEqual(REAL_119.stat().st_mtime_ns, before)


if __name__ == '__main__':
    unittest.main(verbosity=2)
