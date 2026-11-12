#!/usr/bin/env python3
"""Offline MHXX ROMFS-directory -> Vita native texture entry point.

This is a development-machine tool.  It reads an already-unpacked original
ROMFS directory, inventories every .arc member and every loose file, copies
the original decoded bytes into a content-addressed `extracted/` area, and
converts only the proved TEX subset (BC1/BC3, level 0, GXM swizzled) into
`native/textures/`.  It never writes to --romfs, never mounts ROMFS, and never
reads an encrypted NCA or a ROMFS.bin image.  The original asset store and the
native store stay separate; `native-assets.zip` (when requested) contains only
native payloads plus trimmed runtime metadata, never extracted/source bytes.

The conversion itself is imported, not reimplemented: arc.py provides the
bounded ARC reader, asset_store.kind_of() names member magic, and
ubc_pack.parse_tex()/nativeize_textures() plus tex_blocklinear/tex_gxm provide
the proved TEX0x13/0x17 level-0 de-block-linearization and GXM swizzle with
their existing bounds, header-word1, bit-3 and round-trip checks.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
import sys
import zipfile
from collections import Counter
from pathlib import Path, PurePosixPath
from typing import TextIO

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

from arc import Arc, ArcError  # noqa: E402
from asset_store import MAX_MEMBER_BYTES, kind_of  # noqa: E402
from ubc_pack import (  # noqa: E402
    PackError, TEX_FLAG_GXM_SWIZZLED, TEX_FORMAT_NAME, TEX_LAYOUT_PROFILE,
    TEX_WORD1_EXPECTED, nativeize_textures, parse_tex,
)
import tex_gxm  # noqa: E402

SCHEMA = 'mhxx-vita-assets/1'
ZIP_SCHEMA = 'mhxx-vita-native-assets/1'
ZIP_NAME = 'native-assets.zip'


class BuildError(Exception):
    pass


def _sha(data: bytes | bytearray | memoryview) -> str:
    return hashlib.sha256(data).hexdigest()


def _json(obj) -> str:
    return json.dumps(obj, ensure_ascii=False, sort_keys=True, separators=(',', ':'))


def _line(obj) -> str:
    return _json(obj) + '\n'


def _arc_rel(value: str) -> str:
    path = PurePosixPath(value.replace('\\', '/'))
    if path.is_absolute() or not path.parts or '..' in path.parts:
        raise BuildError(f'--arc must be a relative path without ..: {value!r}')
    return path.as_posix()


def _check_out(root: Path, out: Path) -> Path:
    if os.path.lexists(out):
        raise BuildError(f'output already exists (even an empty directory is refused): {out}')
    try:
        out_abs = out.resolve(strict=False)
    except OSError as exc:
        raise BuildError(f'cannot resolve output path {out}: {exc}') from exc
    if out_abs == root or out_abs.is_relative_to(root):
        raise BuildError(f'output must not be inside input: {out_abs}')
    if root.is_relative_to(out_abs):
        raise BuildError(f'input must not be inside output: {out_abs}')
    return out_abs


def _walk_sources(root: Path) -> list[str]:
    files: list[str] = []
    def onerror(exc: OSError) -> None:
        raise BuildError(f'cannot walk input {exc.filename}: {exc}')
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False, onerror=onerror):
        for name in dirnames:
            path = Path(dirpath) / name
            if path.is_symlink():
                raise BuildError(f'input contains a symlink directory: {path}')
        for name in filenames:
            path = Path(dirpath) / name
            if path.is_symlink():
                raise BuildError(f'input contains a symlink: {path}')
            if not path.is_file():
                raise BuildError(f'input is not a regular file: {path}')
            files.append(path.relative_to(root).as_posix())
    return sorted(files)


def _select(inventory: list[str], requested: list[str] | None):
    available = set(inventory)
    if requested is not None:
        seen: set[str] = set()
        selected: list[str] = []
        for raw in requested:
            rel = _arc_rel(raw)
            if rel in seen:
                raise BuildError(f'duplicate --arc: {rel}')
            if rel not in available:
                raise BuildError(f'--arc is not a file under --romfs: {rel}')
            if not rel.lower().endswith('.arc'):
                raise BuildError(f'--arc is not an .arc file: {rel}')
            seen.add(rel)
            selected.append(rel)
        return selected, [], True
    arcs = [rel for rel in inventory if rel.lower().endswith('.arc')]
    loose = [rel for rel in inventory if not rel.lower().endswith('.arc')]
    return arcs, loose, False


def _runtime_row(row: dict) -> dict:
    tex = row['texture']
    return {
        'sourcePath': row['sourcePath'], 'member': row['member'],
        'sourceSha256': row['sourceSha256'], 'nativePath': row['native'],
        'byteLength': tex['byteLength'], 'format': tex['format'],
        'formatId': tex['formatId'], 'gxmFormatCode': tex['gxmFormatCode'],
        'width': tex['width'], 'height': tex['height'], 'mip': 0,
        'mip0Only': True, 'sourceMipCount': tex['sourceMipCount'],
        'layout': tex['layout'], 'layoutProfile': tex['layoutProfile'],
        'flags': tex['flags'], 'gxmSwizzled': True, 'gxmFlagBit': 8,
        'linearSha256': tex['linearSha256'], 'gxmSha256': tex['gxmSha256'],
        'integration': tex['integration'],
    }


class Build:
    def __init__(self, root: Path, out: Path, scope: str, arcs: list[str],
                 loose: list[str], explicit: bool, files: int,
                 avail_arcs: int, avail_loose: int):
        self.root, self.out, self.scope = root, out, scope
        self.arcs, self.loose, self.explicit = arcs, loose, explicit
        self.files, self.avail_arcs, self.avail_loose = files, avail_arcs, avail_loose
        self.manifest: TextIO | None = None
        self.errlog: TextIO | None = None
        self.counts = Counter()
        self.extracted: dict[str, str] = {}
        self.extracted_bytes = 0
        self.natives: dict[str, tuple[str, int]] = {}
        self.native_bytes = 0
        self.converted_rows: list[dict] = []
        self.members = self.source_bytes = self.rows = self.error_count = 0
        self.arcs_processed = self.loose_processed = 0

    def _base(self, source: str, source_type: str, kind: str, type_hash=None,
              member_index=None, member=None, size=None, sha=None, extracted=None) -> dict:
        return {'schema': SCHEMA, 'sourceType': source_type, 'sourcePath': source,
                'member': member, 'memberIndex': member_index,
                'typeHash': f'{type_hash:08x}' if type_hash is not None else None,
                'kind': kind, 'bytes': size, 'sourceSha256': sha,
                'extracted': extracted, 'native': None, 'texture': None}

    def _row(self, **fields) -> None:
        assert self.manifest is not None
        self.manifest.write(_line(fields))
        self.rows += 1

    def _error(self, message) -> None:
        assert self.errlog is not None
        self.errlog.write(' '.join(str(message).splitlines()) + '\n')
        self.error_count += 1

    def _fail(self, base: dict, status: str, reason: str) -> None:
        self.counts[status] += 1
        if status == 'failed':
            self._error(f"{base['sourcePath']}: {reason}")
        self._row(**base, status=status, reason=reason)

    def _store(self, data: bytes) -> tuple[str, str]:
        sha = _sha(data)
        rel = self.extracted.get(sha)
        if rel is not None:
            return sha, rel
        rel = f'extracted/{sha}.bin'
        target = self.out / rel
        if target.exists():
            if (not target.is_file() or target.stat().st_size != len(data)
                    or _sha(target.read_bytes()) != sha):
                raise BuildError(f'{rel}: existing extracted file does not match its hash')
        else:
            tmp = target.with_name(target.name + '.part')
            with open(tmp, 'wb') as sink:
                sink.write(data)
            back = tmp.read_bytes()
            if len(back) != len(data) or _sha(back) != sha:
                raise BuildError(f'{rel}: extracted readback SHA/length mismatch')
            os.replace(tmp, target)
        self.extracted[sha] = rel
        self.extracted_bytes += len(data)
        return sha, rel

    def _process_data(self, data: bytes, source: str, source_type: str, kind: str,
                      type_hash, member_index, member) -> None:
        sha, extracted = self._store(data)
        self.members += 1
        self.source_bytes += len(data)
        base = self._base(source, source_type, kind, type_hash, member_index, member,
                          len(data), sha, extracted)
        if kind != 'tex':
            status = 'out_of_scope' if self.scope == 'textures' else 'unsupported'
            reason = (f'scope=textures excludes non-TEX kind {kind}' if status == 'out_of_scope'
                      else f'no converter implemented for kind {kind}')
            self.counts[status] += 1
            self._row(**base, status=status, reason=reason)
            return
        self._process_tex(data, base)

    def _process_tex(self, data: bytes, base: dict) -> None:
        if len(data) < 24:
            self._fail(base, 'failed', f'TEX is only {len(data)} B, shorter than a 24 B header')
            return
        words = struct.unpack_from('<5I', data, 0)
        if words[1] != TEX_WORD1_EXPECTED:
            self._fail(base, 'unsupported', f'TEX header word1 {words[1]:#010x} is not '
                       f'the proved {TEX_WORD1_EXPECTED:#010x}')
            return
        fmt = (words[3] >> 8) & 0xFF
        if fmt not in TEX_FORMAT_NAME:
            self._fail(base, 'unsupported', f'TEX format id {fmt:#04x} is not BC1/BC3')
            return
        label = f"{base['sourcePath']}:{base['member']}" if base['member'] else base['sourcePath']
        try:
            info = parse_tex(data, label, base['memberIndex'] if base['memberIndex'] is not None else 0)
        except (PackError, ValueError, struct.error) as exc:
            self._fail(base, 'failed', str(exc))
            return
        try:
            tex_gxm.block_grid(info.width, info.height, info.format_name)
        except tex_gxm.TexGxmError as exc:
            self._fail(base, 'unsupported', f'{info.width}x{info.height} {info.format_name}: {exc}')
            return
        try:
            nativeize_textures([info])
            native, meta = self._write_native(info)
        except (PackError, tex_gxm.TexGxmError, OSError, ValueError) as exc:
            self._fail(base, 'failed', f'native conversion: {exc}')
            return
        if not (info.layout_swizzled and info.gxm_level0 is not None
                and info.flags & TEX_FLAG_GXM_SWIZZLED):
            self._fail(base, 'failed', 'nativeization did not set the bit-3 flag and payload')
            return
        base['native'], base['texture'] = native, meta
        self.counts['converted'] += 1
        self.converted_rows.append(base)
        self._row(**base, status='converted', reason=None)

    def _write_native(self, info) -> tuple[str, dict]:
        payload = info.gxm_level0
        if payload is None or not info.layout_swizzled or info.gxm_sha256 != _sha(payload):
            raise PackError('nativeize did not produce a checked GXM payload')
        meta = {
            'format': info.format_name, 'formatId': info.format_id,
            'gxmFormatCode': info.format_code, 'width': info.width, 'height': info.height,
            'sourceMipCount': info.levels, 'levelsConverted': 1, 'mip': 0, 'mip0Only': True,
            'layout': 'gxm_swizzled_ubc', 'layoutProfile': TEX_LAYOUT_PROFILE,
            'flags': info.flags, 'flagsNote': 'bit3=GXM_SWIZZLED; role bits 0..2 not classified',
            'gxmSwizzled': True, 'gxmFlagBit': 8, 'headerWord1': TEX_WORD1_EXPECTED,
            'byteLength': len(payload), 'rawLevel0Sha256': info.raw_sha256,
            'linearSha256': info.linear_sha256, 'gxmSha256': info.gxm_sha256,
            'integration': 'integration_pending: runtime loader must call sceGxmTextureInitSwizzled',
        }
        identity = {k: meta[k] for k in ('format', 'formatId', 'gxmFormatCode', 'width',
                                         'height', 'sourceMipCount', 'levelsConverted', 'mip',
                                         'layout', 'layoutProfile', 'flags', 'byteLength',
                                         'gxmSha256')}
        key = _sha(_json(identity).encode('utf-8') + b'\0' + payload)
        rel = f'native/textures/{key}.{info.format_name.lower()}'
        known = self.natives.get(rel)
        if known is not None:
            if known != (info.gxm_sha256, len(payload)):
                raise PackError(f'{rel}: identity collision')
            return rel, meta
        target = self.out / rel
        if target.exists():
            back = target.read_bytes()
            if len(back) != len(payload) or _sha(back) != info.gxm_sha256:
                raise PackError(f'{rel}: existing native file does not match its identity')
        else:
            target.parent.mkdir(parents=True, exist_ok=True)
            tmp = target.with_name(target.name + '.part')
            with open(tmp, 'wb') as sink:
                sink.write(payload)
            back = tmp.read_bytes()
            if len(back) != len(payload) or _sha(back) != info.gxm_sha256:
                raise PackError(f'{rel}: native readback SHA/length mismatch')
            os.replace(tmp, target)
        self.natives[rel] = (info.gxm_sha256, len(payload))
        self.native_bytes += len(payload)
        return rel, meta

    def _process_arc(self, rel: str) -> None:
        self.arcs_processed += 1
        try:
            arc = Arc(self.root / rel, max_member_size=MAX_MEMBER_BYTES,
                      max_compressed_size=MAX_MEMBER_BYTES)
            entries = arc.entries
        except (ArcError, OSError, ValueError) as exc:
            self._fail(self._base(rel, 'arc', 'arc'), 'failed', str(exc))
            return
        for entry in entries:
            try:
                data = arc.member_data(entry)
            except (ArcError, OSError, ValueError) as exc:
                base = self._base(rel, 'arc', 'unknown', entry.type_hash, entry.index, entry.name)
                self._fail(base, 'failed', f'member {entry.index} {entry.name}: {exc}')
                continue
            self._process_data(data, rel, 'arc', kind_of(data[:4], entry.type_hash),
                               entry.type_hash, entry.index, entry.name)

    def _process_loose(self, rel: str) -> None:
        self.loose_processed += 1
        try:
            data = (self.root / rel).read_bytes()
        except OSError as exc:
            self._fail(self._base(rel, 'loose', 'unknown'), 'failed', str(exc))
            return
        kind = kind_of(data[:4], 0)
        if kind.startswith('th'):
            kind = 'unknown'
        self._process_data(data, rel, 'loose', kind, None, None, None)

    def complete(self) -> bool:
        return (self.counts['converted'] > 0 and self.counts['failed'] == 0
                and self.counts['unsupported'] == 0 and bool(self.natives)
                and (self.scope == 'textures' or self.counts['out_of_scope'] == 0))

    def summary(self, fatal: str | None, zip_info: dict, complete: bool) -> dict:
        status = {k: self.counts.get(k, 0) for k in
                  ('converted', 'failed', 'unsupported', 'out_of_scope')}
        return {
            'schema': SCHEMA, 'tool': 'tools/mhxx/vita_assets.py',
            'romfs': str(self.root), 'out': str(self.out),
            'selection': {'scope': self.scope, 'mode': 'arc-subset' if self.explicit else 'all-files',
                          'arcs': self.arcs if self.explicit else None,
                          'arcCount': len(self.arcs), 'looseSelected': len(self.loose)},
            'source': {'files': self.files, 'arcsAvailable': self.avail_arcs,
                       'looseAvailable': self.avail_loose, 'arcsSelected': len(self.arcs),
                       'looseSelected': len(self.loose), 'arcsProcessed': self.arcs_processed,
                       'looseProcessed': self.loose_processed, 'membersRead': self.members,
                       'readBytes': self.source_bytes, 'extractedFiles': len(self.extracted),
                       'extractedBytes': self.extracted_bytes},
            'status': status, 'identities': self.rows,
            'native': {'files': len(self.natives), 'bytes': self.native_bytes,
                       'textures': status['converted']},
            'targetBytes': self.native_bytes,
            'scopeComplete': complete, 'gameComplete': False,
            'gameCompleteReason': 'only the selected subset is converted; no full-game converter matrix and no runtime loader acceptance',
            'hleSeam': {'implemented': False, 'runtimeLoader': 'pending',
                        'note': 'payload+metadata must be read by a Vita loader and passed to sceGxmTextureInitSwizzled; no ROMFS mount or device-side parsing'},
            'zip': zip_info, 'fatalError': fatal, 'errors': self.error_count,
        }

    def make_zip(self) -> dict:
        runtime = [_runtime_row(row) for row in self.converted_rows]
        package = {'schema': ZIP_SCHEMA, 'scope': self.scope, 'gameComplete': False,
                   'scopeComplete': True, 'convertedKinds': ['tex'],
                   'textureIdentities': len(runtime), 'nativeFiles': len(self.natives),
                   'nativeBytes': self.native_bytes, 'hleSeam': 'pending',
                   'note': 'converted native texture subset; extracted/source bytes are not included'}
        runtime_bytes = ''.join(_line(row) for row in runtime).encode('utf-8')
        package_bytes = (json.dumps(package, ensure_ascii=False, indent=2, sort_keys=True) + '\n').encode('utf-8')
        names = {'runtime/package.json', 'runtime/textures.jsonl'} | set(self.natives)
        tmp = self.out / (ZIP_NAME + '.part')
        final = self.out / ZIP_NAME
        if tmp.exists() or final.exists():
            raise BuildError('zip output already exists')
        with zipfile.ZipFile(tmp, 'w', compression=zipfile.ZIP_STORED) as zf:
            zf.writestr('runtime/package.json', package_bytes)
            zf.writestr('runtime/textures.jsonl', runtime_bytes)
            for rel, (sha, size) in sorted(self.natives.items()):
                data = (self.out / rel).read_bytes()
                if len(data) != size or _sha(data) != sha:
                    raise BuildError(f'{rel}: native file changed before zip')
                zf.writestr(rel, data, compress_type=zipfile.ZIP_STORED)
        with zipfile.ZipFile(tmp) as zf:
            bad = zf.testzip()
            if bad is not None:
                raise BuildError(f'zip testzip failed at {bad}')
            got = zf.namelist()
            if len(got) != len(names) or set(got) != names:
                raise BuildError(f'zip entry count/set mismatch: {len(got)} != {len(names)}')
            for rel, (sha, size) in self.natives.items():
                data = zf.read(rel)
                if len(data) != size or _sha(data) != sha:
                    raise BuildError(f'{rel}: zip readback SHA/length mismatch')
        os.replace(tmp, final)
        return {'requested': True, 'written': True, 'path': ZIP_NAME,
                'entries': len(names), 'nativeFiles': len(self.natives),
                'bytes': final.stat().st_size, 'scope': self.scope,
                'gameComplete': False, 'scopeComplete': True}


def build(args: argparse.Namespace) -> int:
    root = Path(args.romfs)
    if not os.path.lexists(root) or root.is_symlink() or not root.is_dir():
        raise BuildError(f'--romfs must be an existing real directory: {root}')
    root = root.resolve(strict=True)
    out = _check_out(root, Path(args.out))
    inventory = _walk_sources(root)
    avail_arcs = sum(1 for rel in inventory if rel.lower().endswith('.arc'))
    arcs, loose, explicit = _select(inventory, args.arc)
    try:
        out.mkdir(parents=True, exist_ok=False)
        (out / 'extracted').mkdir()
    except FileExistsError as exc:
        raise BuildError(f'output already exists: {out}') from exc
    except OSError as exc:
        raise BuildError(f'cannot create output {out}: {exc}') from exc
    run = Build(root, out, args.scope, arcs, loose, explicit, len(inventory),
                avail_arcs, len(inventory) - avail_arcs)
    fatal = None
    try:
        with (out / 'manifest.jsonl').open('w', encoding='utf-8', buffering=1) as manifest, \
             (out / 'errors.txt').open('w', encoding='utf-8', buffering=1) as errlog:
            run.manifest, run.errlog = manifest, errlog
            for i, rel in enumerate(arcs, 1):
                run._process_arc(rel)
                if i % 100 == 0 or i == len(arcs):
                    print(f'  arc {i}/{len(arcs)}', file=sys.stderr)
            for i, rel in enumerate(loose, 1):
                run._process_loose(rel)
                if i % 500 == 0 or i == len(loose):
                    print(f'  loose {i}/{len(loose)}', file=sys.stderr)
    except Exception as exc:
        fatal = f'{type(exc).__name__}: {exc}'
    finally:
        run.manifest = run.errlog = None
    if fatal:
        try:
            with (out / 'errors.txt').open('a', encoding='utf-8') as errlog:
                errlog.write(f'fatal: {fatal}\n')
        except OSError:
            pass
    complete = run.complete() and fatal is None
    if not args.zip:
        zip_info = {'requested': False, 'written': False, 'reason': 'not requested'}
    elif not complete:
        zip_info = {'requested': True, 'written': False,
                    'reason': 'scope incomplete or no native output'}
    else:
        try:
            zip_info = run.make_zip()
        except Exception as exc:
            try:
                with (out / 'errors.txt').open('a', encoding='utf-8') as errlog:
                    errlog.write(f'zip: {type(exc).__name__}: {exc}\n')
            except OSError:
                pass
            zip_info = {'requested': True, 'written': False,
                        'reason': f'{type(exc).__name__}: {exc}'}
    summary = run.summary(fatal, zip_info, complete)
    try:
        (out / 'summary.json').write_text(
            json.dumps(summary, ensure_ascii=False, indent=2, sort_keys=True) + '\n', 'utf-8')
    except OSError as exc:
        print(f'vita_assets: cannot write summary: {exc}', file=sys.stderr)
        return 3
    print(json.dumps({'out': str(out), 'scopeComplete': complete, 'gameComplete': False,
                      'status': summary['status'], 'nativeFiles': len(run.natives),
                      'zipWritten': zip_info.get('written', False)},
                     ensure_ascii=False, sort_keys=True))
    if fatal:
        return 3
    if not complete:
        return 1
    if args.zip and not zip_info.get('written'):
        return 3
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description='Extract an unpacked MHXX ROMFS directory and convert proved TEX members to Vita native payloads.')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('build', help='inventory + extract + convert into a new output directory')
    p.add_argument('--romfs', required=True,
                   help='existing unpacked ROMFS directory (not an NCA/ROMFS.bin image)')
    p.add_argument('--out', required=True,
                   help='new output directory; must not exist, even empty')
    p.add_argument('--scope', choices=('all', 'textures'), default='all',
                   help='all=inventory every file (non-TEX unsupported); textures=non-TEX out_of_scope (default: all)')
    p.add_argument('--arc', action='append', metavar='REL',
                   help='repeatable ARC path relative to --romfs; selects these ARCs and no loose files')
    p.add_argument('--zip', action='store_true',
                   help='write native-assets.zip only when scope_complete is true')
    try:
        args = ap.parse_args(argv)
        return build(args)
    except BuildError as exc:
        print(f'vita_assets: {exc}', file=sys.stderr)
        return 2
    except OSError as exc:
        print(f'vita_assets: {exc}', file=sys.stderr)
        return 3
    except Exception as exc:
        print(f'vita_assets: fatal: {type(exc).__name__}: {exc}', file=sys.stderr)
        return 3


if __name__ == '__main__':
    raise SystemExit(main())
