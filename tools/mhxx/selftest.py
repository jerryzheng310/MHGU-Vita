#!/usr/bin/env python3
"""Repeatable self-checks for the MHXX resource tooling (P0 + P1B).

The checks compare parsers against the project's published baselines:
  * 12,255 ARC files / 211,943 members / 271 type hashes / flags 2
  * sample counts from docs/mhxx-3ds-pack-analysis.md and the ARC review
  * golden RGBA hashes for five TEX members (ETC1/ETC1A4), computed after the
    2026-10-27 visual review; they guard against decode regressions
  * MOD vertex/triangle counts for the weapon, monster and stage samples
  * P0 manifest: content hashes, ExeFS member hashes, BLZ code hash
  * end-to-end render of the weapon and monster samples
The golden hashes do NOT prove the original PICA output; visual inspection and
the format references remain the correctness evidence.

Usage: python3 tools/mhxx/selftest.py [--no-render]
Writes docs/evidence/resource-selftest.json.
"""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
import tempfile
import time
from pathlib import Path

import arc as arcmod
import lmt as lmtmod
import mod as modmod
import mrl as mrlmod
import tex as texmod
import viewer

PROJECT = Path(__file__).resolve().parents[2]
PACK = PROJECT / 'references/repacks/3ds_pack'
ROMFS = PACK / 'romfs'
DERIVED = PROJECT / 'references/derived/3ds-baseline'
EVIDENCE = PROJECT / 'docs/evidence'

GOLDEN_TEX = {
    ('arc/weapon/w07/119.arc', 'weapon\\w07\\swo119\\swo119_BM'):
        ('c56856c1e6a7a420f0885281e7957a275f7bf8c2404ef927231a8510ef2407f5',
         128, 256, 'etc1a4'),
    ('arc/weapon/w07/119.arc', 'weapon\\common\\env_w033_BM'):
        ('602355d5fe7c6fca673edb31106d3eedd20365004c56b445f6968eba162bf26b',
         64, 64, 'etc1'),
    ('arc/enemy/em001_00.arc', 'enemy\\em001\\em001_00\\mod\\em001_00_BM'):
        ('a779991a0051e8fa93063639663d239cb3e24b3d8bb07e777f7ebaf9c6ae411d',
         512, 512, 'etc1a4'),
    ('arc/enemy/em001_00.arc', 'enemy\\em001\\em001_00\\mod\\em001_00_NM_MIRROR'):
        ('b76f3c45acdcc7e3fb5d651a0af4f34d5ee581155e0463d881a7311ff478c495',
         1024, 512, 'etc1'),
    ('arc/stage/m11d/m11d.arc', 'stage\\m11d\\m11a02d\\m11a02d-su00_BM'):
        ('47f7b752c413cc25bf4d9411eb1f33f2c20dbb95f137f096ad548f5be52a7316',
         256, 256, 'etc1'),
}


class Checks:
    def __init__(self) -> None:
        self.rows: list[dict] = []

    def check(self, name: str, ok: bool, detail: object = '') -> bool:
        self.rows.append({'check': name, 'ok': bool(ok), 'detail': detail})
        print(f'{"PASS" if ok else "FAIL"} {name}: {detail}')
        return ok

    def eq(self, name: str, got: object, want: object) -> bool:
        return self.check(name, got == want, f'got={got!r} want={want!r}')

    def summary(self) -> dict:
        failed = [r for r in self.rows if not r['ok']]
        return {'date': time.strftime('%Y-%m-%d'),
                'total': len(self.rows), 'passed': len(self.rows) - len(failed),
                'failed': len(failed), 'checks': self.rows,
                'scope': ('ARC/TEX/MOD/MRL/LMT + P0 manifest + viewer render; '
                          'no game execution, no PSV device run')}


def load(rel: str) -> list[tuple[arcmod.ArcEntry, bytes]]:
    return list(arcmod.Arc(ROMFS / rel).iter_members())


def check_p0(c: Checks) -> None:
    manifest_path = DERIVED / 'manifest.json'
    if not c.check('p0.manifest_exists', manifest_path.exists(), str(manifest_path)):
        return
    m = None
    try:
        m = json.loads(manifest_path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        c.check('p0.manifest_parse', False, str(exc))
        return
    c.check('p0.level_hash_matches', m['verification_levels']['hash_matches_declared'])
    c.check('p0.level_game_running_false',
            m['verification_levels']['game_running'] is False)
    c.eq('p0.content_count', len(m['contents']), 2)
    c.check('p0.content_hashes', all(r['sha256_matches_tmd'] for r in m['contents']),
            [(r['index'], r['sha256_matches_tmd']) for r in m['contents']])
    c.eq('p0.content0_size', m['contents'][0]['written_size'], 2_331_869_184)
    c.eq('p0.exefs_size', m['exefs']['rebuilt_size'], 7_651_328)
    c.check('p0.exefs_members',
            all(x['rebuilt_matches'] for x in m['exefs']['members']),
            [x['name'] for x in m['exefs']['members']])
    c.check('p0.exefs_header_matches_ncch',
            m['exefs']['header_sha256_matches_ncch_superblock'])
    c.eq('p0.code_size', m['code']['decompressed_size'], 12_996_608)
    c.check('p0.code_hash', m['code']['hash_matches'], m['code']['decompressed_sha256'])
    c.eq('p0.bss_start', m['segments']['bss']['start'], '0xd64be0')
    c.eq('p0.bss_end', m['segments']['bss']['end'], '0xdd7144')
    c.eq('p0.span_to_bss_end', m['segments']['image_span_to_bss_end'], 13_463_876)


def check_arcs(c: Checks) -> None:
    t0 = time.time()
    archives = 0
    entries = 0
    types: set[int] = set()
    flags: dict[int, int] = {}
    versions: dict[int, int] = {}
    bad = 0
    for path in arcmod.iter_arcs(ROMFS):
        rec = arcmod.scan_archive(path)
        archives += 1
        entries += rec['count']
        types.update(rec['types'])
        versions[rec['version']] = versions.get(rec['version'], 0) + 1
        for flag, n in rec['flags'].items():
            flags[flag] = flags.get(flag, 0) + n
        bad += rec['bad_ranges']
    c.eq('arc.archive_count', archives, 12_255)
    c.eq('arc.entry_count', entries, 211_943)
    c.eq('arc.type_count', len(types), 271)
    c.eq('arc.flags', flags, {2: 211_943})
    c.eq('arc.versions', versions, {0x11: 12_255})
    c.eq('arc.bad_ranges', bad, 0)
    print(f'  (ARC scan {time.time() - t0:.1f}s)')


def check_samples(c: Checks) -> None:
    weapon = load('arc/weapon/w07/119.arc')
    enemy = load('arc/enemy/em001_00.arc')
    stage = load('arc/stage/m11d/m11d.arc')
    c.eq('sample.119.members', len(weapon), 6)
    c.eq('sample.119.tex_count', sum(1 for _e, d in weapon if d[:4] == b'TEX\0'), 4)
    c.eq('sample.em001.members', len(enemy), 546)
    c.eq('sample.m11d.members', len(stage), 80)
    c.eq('sample.m11d.mod_count',
         sum(1 for _e, d in stage if d[:4] == b'MOD\0'), 14)

    # Golden TEX hashes
    all_members = {}
    for rel in ('arc/weapon/w07/119.arc', 'arc/enemy/em001_00.arc',
                'arc/stage/m11d/m11d.arc'):
        for entry, data in load(rel):
            all_members[(rel, entry.name)] = data
    for key, (sha, width, height, fmt) in GOLDEN_TEX.items():
        data = all_members.get(key)
        if data is None:
            c.check(f'tex.{Path(key[1]).name}', False, 'member missing')
            continue
        tex = texmod.parse_tex(data, key[1])
        rgba = tex.decode_rgba()
        got = hashlib.sha256(rgba).hexdigest()
        c.check(f'tex.{Path(key[1]).name}',
                got == sha and tex.width == width and tex.height == height
                and tex.format_name == fmt,
                f'{tex.width}x{tex.height} {tex.format_name} sha={got[:16]}')

    # MOD structure: weapon and monster
    for entry, data in weapon:
        if data[:4] == b'MOD\0':
            m = modmod.parse_mod(data, entry.name)
            c.eq('mod.119.verts', m.vertex_count, 735)
            c.eq('mod.119.tris', m.triangle_count, 1419)
            c.eq('mod.119.prims', len(m.primitives), 5)
    for entry, data in enemy:
        if entry.name.endswith('mod\\em001_00') and data[:4] == b'MOD\0':
            m = modmod.parse_mod(data, entry.name)
            c.eq('mod.em001.verts', m.vertex_count, 6877)
            c.eq('mod.em001.tris', m.triangle_count, 14076)
            c.eq('mod.em001.prims', len(m.primitives), 26)

    # MRL section 1
    weapon_mrl = [mrlmod.parse_mrl(d, e.name) for e, d in weapon if d[:4] == b'MRL\0']
    c.check('mrl.119.texture_paths',
            bool(weapon_mrl) and len(weapon_mrl[0].texture_paths) == 4,
            [x.name for x in weapon_mrl][:1])

    # LMT inventory
    lmts = [lmtmod.parse_lmt(d, e.name) for e, d in enemy if d[:4] == b'LMT\0']
    c.eq('lmt.em001.count', len(lmts), 6)
    c.check('lmt.em001.records',
            all(len(x.records) > 0 for x in lmts),
            [len(x.records) for x in lmts])
    c.check('lmt.records_increasing',
            all(all(b.offset > a.offset for a, b in
                    zip(x.records, x.records[1:], strict=False)) for x in lmts),
            [len(x.records) for x in lmts])


def check_render(c: Checks) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        for label, rel in (
                ('weapon', 'arc/weapon/w07/119.arc'),
                ('enemy', 'arc/enemy/em001_00.arc')):
            out = Path(tmp) / label
            quiet = io.StringIO()
            with contextlib.redirect_stdout(quiet):
                rc = viewer.main(['render', str(ROMFS / rel), str(out),
                                  '--yaw', '20', '--width', '360', '--height', '280'])
            report_path = out / 'render-report.json'
            ok = rc == 0 and report_path.exists()
            stats = {}
            if ok:
                try:
                    stats = json.loads(report_path.read_text())['views'][0]
                except (OSError, json.JSONDecodeError, KeyError, IndexError) as exc:
                    ok = False
                    stats = {'error': str(exc)}
            png_path = out / 'view_yaw020_pitch018.png'
            png_size = png_path.stat().st_size if png_path.exists() else 0
            drawn = stats.get('triangles_drawn')
            drawn = drawn if isinstance(drawn, int) else 0
            c.check(f'render.{label}',
                    ok and drawn > 10 and png_size > 5000,
                    f'rc={rc} drawn={drawn} png={png_size}B')


def check_cro(c: Checks) -> None:
    path = EVIDENCE / 'cro-graph.json'
    if not path.exists():
        c.check('cro.graph_present', False, 'docs/evidence/cro-graph.json missing')
        return
    try:
        data = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        c.check('cro.graph_present', False, f'unreadable: {exc}')
        return
    c.check('cro.graph_present', True, f'{path.stat().st_size} B')
    validation = data.get('validation', {})
    c.check('cro.validation_all_ok', validation.get('all_ok') is True,
            f'{len(validation.get("checks", []))} checks')
    totals = data.get('totals', {})
    c.eq('cro.files', totals.get('files'), 110)
    c.eq('cro.cro_anonymous', totals.get('cro_anonymous'), 31_732)
    c.eq('cro.cro_external', totals.get('cro_external'), 48_206)
    c.eq('cro.cro_internal', totals.get('cro_internal'), 87_776)
    c.eq('cro.cro_bss_header', totals.get('cro_bss_header_sum'), 85_048)
    c.eq('cro.anonymous_all_files', totals.get('anonymous_all_files'), 33_451)
    links = data.get('roem001_links', {})
    c.eq('cro.roem001_targets_in_static', links.get('targets_in_static_segments'), 392)
    c.eq('cro.roem001_outside', links.get('targets_outside_static_segments'), 0)


def main(argv: list[str]) -> int:
    do_render = '--no-render' not in argv
    c = Checks()
    check_p0(c)
    check_arcs(c)
    check_samples(c)
    check_cro(c)
    if do_render:
        check_render(c)
    summary = c.summary()
    EVIDENCE.mkdir(parents=True, exist_ok=True)
    target = EVIDENCE / 'resource-selftest.json'
    target.write_text(json.dumps(summary, indent=2) + '\n')
    print(f'\n{summary["passed"]}/{summary["total"]} checks passed; '
          f'{summary["failed"]} failed -> {target}')
    return 0 if summary['failed'] == 0 else 1


if __name__ == '__main__':
    import sys
    raise SystemExit(main(sys.argv[1:]))
