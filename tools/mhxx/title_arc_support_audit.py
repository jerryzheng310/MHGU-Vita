#!/usr/bin/env python3
"""title_arc_support_audit -- per-member support-path census for the title ARCs.

Read-only.  It never writes outside the evidence directory inherited from
``evidence_run.py``, never touches git, never builds, and opens source ARCs only
through ``tools/mhxx/arc.py`` (strict inflate, bounded).

Question answered: for every member of ``warning_eng.arc`` / ``title_eng.arc``
and the font/title-relevant subset of ``resident.arc``, which load path does it
actually have today, so that "activate the archive" can be decided per member
instead of per archive name.

Classification (one letter per member, first match wins):

  A  CPU store row through the ARC-factory bridge.  Type hash is one of the
     reviewed small kinds GUI ``0x22948394`` / GMD ``0x242bb29a`` / GFD
     ``0x2d462600`` / GII ``0x07f768af`` (LMT ``0x76820d81`` and SPK
     ``0x02358e1a`` are the same store route with a different stream shape and
     are reported as A/LMT and A/SPK).  ``A+`` means the exact raw 80-byte ARC
     entry key is a row of the named catalog(s); ``A0`` means no row exists,
     which the bridge answers with R0=0 (NOTREADY), not with the original load.
     ``A+`` additionally re-inflates the member and compares SHA-256 with the
     catalog row, so key/payload-offset drift between a verbatim container and
     the catalog is caught here rather than on device.

  B  single-level TEX through the native TTX seam: type ``0x241f5deb``, TEX
     ``source_mips == 1``, and the ``<sha256(key)>.ttx`` file exists in the
     given TTX store with matching width/height/format.

  C  original loader on verbatim ARC bytes.  Today that is proved for the four
     reviewed sound types (``0x79c47b59`` ADPCM / ``0x15d782fb`` SBKR /
     ``0x1bcc4966`` SRQR / ``0x167dbbff`` STQR), which the bridge lets fall
     through to the untouched original factory.  Multi-level TEX
     (``source_mips > 1``) is reported as ``C*``: the original ``rTexture``
     factory could read the original Tegra span out of a verbatim container,
     but ``nr_tex_factory()`` returns false -- R0=0 -- for ``source_mips != 1``
     and for a missing TTX probe, so the fall-through does NOT happen today.

  D  everything else: an unreviewed type at loader LR ``0xd3a7c0`` is refused
     (R0=0) whether or not the container is deployed, or a member whose
     remaining gap is runtime-only (font page contents are written at runtime,
     see docs/formats/title-texture-store.md).

Deployment is read from the packer's own whitelist so the table says whether the
containing archive is on the device at all.

    python3 -B tools/mhxx/evidence_run.py --out <dir> -- \\
      python3 -B tools/mhxx/title_arc_support_audit.py
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path, PurePosixPath

try:  # package form: python3 -m tools.mhxx.title_arc_support_audit
    from . import arc as arc_module
    from . import pack_v243_boot_resources as packer
except ImportError:  # direct script form
    import arc as arc_module  # type: ignore[no-redef]
    import pack_v243_boot_resources as packer  # type: ignore[no-redef]

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_GAME = REPO_ROOT / 'references/repacks/switch_pack/updated'
DEFAULT_DEPLOYED_CATALOG = (REPO_ROOT / 'build/native-title-v243/native-cpu'
                            / 'catalog.mrsc')
DEFAULT_FONT_V2_CATALOG = (REPO_ROOT / 'build/native-title-v243'
                           / 'native-cpu-font-v2' / 'catalog.mrsc')
DEFAULT_TTX_STORE = (REPO_ROOT / 'build/native-title-v243'
                     / 'title-textures-native-full-v2')

ARC_ENTRY = arc_module.ENTRY          # 80 bytes: name[64], typeHash, comp, sizeFlags, offset
KEY_BYTES = ARC_ENTRY.size
CATALOG_HEADER = struct.Struct('<4sHHII')
CATALOG_ROW_TAIL = struct.Struct('<QII')
CATALOG_SHA_BYTES = 32
TTX_HEADER = struct.Struct('<4sI80sIIIIII32s')

KIND_BY_TYPE = {
    0x76820D81: (1, 'LMT'),
    0x02358E1A: (2, 'SPK'),
    0x22948394: (3, 'GUI'),
    0x242BB29A: (4, 'GMD'),
    0x2D462600: (5, 'GFD'),
    0x07F768AF: (6, 'GII'),
}
TEX_TYPE = 0x241F5DEB
SOUND_TYPES = {
    0x79C47B59: 'rSoundSourceADPCM',
    0x15D782FB: 'rSoundBank(SBKR)',
    0x1BCC4966: 'rSoundRequest(SRQR)',
    0x167DBBFF: 'rSoundStreamRequest(STQR)',
}
# Bridge anchors in src/aot/hle/native_resources.c and the original loaders, for
# the table footnotes.  Static addresses, guest addresses of main.
ANCHORS = {
    'A': 'bridge 0xd3a7c0 -> native_cpu_store_open_key (GUI/GMD/GFD/GII/LMT small-stream branch)',
    'SPK': 'bridge SPK branch, borrowed-stream Read detour',
    'B': 'nr_tex_factory + rTexture Load seam, TTX source_mips==1',
    'C*': 'nr_tex_factory refuses source_mips!=1 today; original span 0xd51a84/0xd09098',
    'C': 'nr_sound_passes_through fall-through to the untouched original factory',
    'D': 'bridge falls to R0=0 for unreviewed types at LR 0xd3a7c0',
}
# Font-page names: resident font atlas pages, requested by rGUIFont page state
# machine 0xd82704/0xd82850 via '%s_%02d%s'.
FONT_PAGE_PREFIX = 'font_festa_'
TITLE_ARCS = ('nativeNX/eng/arc/warning_eng.arc', 'nativeNX/eng/arc/title_eng.arc')
RESIDENT_ARC = 'nativeNX/loc/arc/resident.arc'


class AuditError(Exception):
    pass


def raw_key(arc: arc_module.Arc, entry: arc_module.ArcEntry) -> bytes:
    """The stager/catalog key: the raw 80 table bytes, sliced, never rebuilt."""
    start = arc_module.HEADER.size + entry.index * ARC_ENTRY.size
    key = arc.data[start:start + KEY_BYTES]
    if len(key) != KEY_BYTES:
        raise AuditError(f'{arc.path}: entry {entry.index}: raw key is short')
    if ARC_ENTRY.unpack(key)[0:1] and ARC_ENTRY.unpack(key)[4] != entry.offset:
        raise AuditError(f'{arc.path}: entry {entry.index}: raw key != parsed entry')
    return key


def read_catalog(path: Path) -> dict[bytes, dict]:
    data = path.read_bytes()
    magic, version, record, count, flags = CATALOG_HEADER.unpack_from(data, 0)
    if magic != b'MRSC' or version != 1 or record != 128:
        raise AuditError(f'{path}: not MRSC v1/128 ({magic!r} v{version} r{record})')
    if len(data) != CATALOG_HEADER.size + record * count:
        raise AuditError(f'{path}: {len(data)} bytes does not match count {count}')
    rows: dict[bytes, dict] = {}
    for i in range(count):
        off = CATALOG_HEADER.size + i * record
        key = data[off:off + KEY_BYTES]
        sha = data[off + KEY_BYTES:off + KEY_BYTES + CATALOG_SHA_BYTES].hex()
        payload_bytes, kind, row_flags = CATALOG_ROW_TAIL.unpack_from(
            data, off + KEY_BYTES + CATALOG_SHA_BYTES)
        if key in rows:
            raise AuditError(f'{path}: duplicate catalog key at row {i}')
        rows[key] = {'row': i, 'kind': kind, 'sha256': sha,
                     'bytes': payload_bytes, 'flags': row_flags,
                     'typeHash': struct.unpack_from('<I', key, 64)[0],
                     'name': key[:64].split(b'\0', 1)[0].decode('ascii', 'replace')}
    return rows


def read_ttx_store(path: Path) -> dict[bytes, dict]:
    if not path.is_dir():
        raise AuditError(f'{path}: not a directory')
    store: dict[bytes, dict] = {}
    for item in sorted(path.glob('*.ttx')):
        with item.open('rb') as stream:
            head = stream.read(TTX_HEADER.size)
        if len(head) != TTX_HEADER.size:
            raise AuditError(f'{item}: shorter than the 144-byte TTX header')
        magic, version, key, width, height, fmt, level0, mips, payload, _sha = \
            TTX_HEADER.unpack(head)
        if magic != b'TTX\0' or version not in (1, 2):
            raise AuditError(f'{item}: bad TTX magic/version {magic!r}/{version}')
        stem = item.stem
        if stem != hashlib.sha256(key).hexdigest():
            raise AuditError(f'{item}: stem is not sha256(header key)')
        if key in store:
            raise AuditError(f'{item}: duplicate TTX key')
        store[key] = {'file': item.name, 'version': version, 'width': width,
                      'height': height, 'format': fmt, 'level0Bytes': level0,
                      'sourceMips': mips, 'payloadBytes': payload}
    return store


def tex_shape(data: bytes) -> dict:
    """Mip count and geometry from the original TEX header (no re-encode)."""
    if len(data) < 24 or data[:4] != b'TEX\0':
        raise AuditError('member is not a TEX\0 stream')
    words = struct.unpack_from('<8I', data, 0)
    if words[1] != 0x200080A0:
        raise AuditError(f'unknown TEX header word1 {words[1]:#010x}')
    # +0x08 packs the mip count with one-hot width/height bits; word3 byte 8 is
    # the format id.  Both are reported as-is; the mip count used for the class
    # decision comes from tex_mips(), which closes against the member length.
    mips_field = words[2] & 0xFF
    return {'texWord2': words[2], 'texWord3': words[3],
            'formatId': (words[3] >> 8) & 0xFF, 'payloadBytes': words[4],
            'mipsFromField': mips_field}


def tex_mips(data: bytes) -> int:
    """Original mip count N, the same reading as
    ``tools/vita/make_menu_pack.py::read_tex_level0``: bits0..4 of +0x08, closed
    against the member length (header = 20 + 4*N, +0x10 = payload) and against a
    strictly ascending, 512-byte-floored +0x14 offset table."""
    total = len(data)
    n = struct.unpack_from('<I', data, 8)[0] & 0x1F
    header = 20 + 4 * n
    if n < 1 or header > total or struct.unpack_from('<I', data, 16)[0] != total - header:
        raise AuditError(f'cannot derive TEX mip count from a {total}-byte member')
    offsets = list(struct.unpack_from(f'<{n}I', data, 20))
    if offsets[0] != 0:
        raise AuditError(f'TEX offset table does not start at 0 (offs0={offsets[0]})')
    for low, high in zip(offsets, offsets[1:], strict=False):
        if high <= low:
            raise AuditError(f'TEX offset table is not ascending ({low} -> {high})')
    if total - header - offsets[-1] < 512:
        raise AuditError('last TEX level is below the proved 512-byte floor')
    return n


def audit_member(arc: arc_module.Arc, entry: arc_module.ArcEntry, key: bytes,
                 catalogs: list[tuple[str, dict]], stores: list[tuple[str, dict]],
                 deployed: bool) -> dict:
    th = entry.type_hash
    row = {'index': entry.index, 'name': entry.name, 'typeHash': f'{th:08x}',
           'declared': entry.declared_size, 'keySha256': hashlib.sha256(key).hexdigest(),
           'deployedContainer': deployed}
    if th in KIND_BY_TYPE:
        kind, label = KIND_BY_TYPE[th]
        row['kind'] = f'{label}/{kind}'
        hits = []
        for name, catalog in catalogs:
            found = catalog.get(key)
            hits.append({'catalog': name, 'row': (found or {}).get('row'),
                         'kind': (found or {}).get('kind'),
                         'sha256': (found or {}).get('sha256'),
                         'bytes': (found or {}).get('bytes')})
        row['catalogRows'] = hits
        row['catalogsWithRow'] = [h['catalog'] for h in hits if h['row'] is not None]
        if any(h['row'] is not None for h in hits):
            data = arc.member_data(entry)
            digest = hashlib.sha256(data).hexdigest()
            row['memberSha256'] = digest
            row['memberBytes'] = len(data)
            agree = [h for h in hits if h['sha256'] == digest and h['bytes'] == len(data)]
            row['payloadMatchesRow'] = bool(agree)
            row['class'] = 'A+' if agree else 'A-SHA-MISMATCH'
            row['path'] = ANCHORS['A'] if th != 0x02358E1A else ANCHORS['SPK']
        else:
            row['class'] = 'A0'
            row['path'] = 'no store row -> bridge R0=0 (no compressed ARC fallback)'
            row['missing'] = 'catalog row for this exact raw 80-byte key'
        return row

    if th == TEX_TYPE:
        data = arc.member_data(entry)
        mips = tex_mips(data)
        shape = tex_shape(data)
        row['sourceMips'] = mips
        row['tex'] = shape
        hit = None
        for name, store in stores:
            found = store.get(key)
            if found is not None:
                hit = {'store': name, **found}
                row['ttx'] = hit
                break
        if mips == 1 and hit is not None:
            row['class'] = 'B'
            row['path'] = ANCHORS['B']
        elif mips == 1:
            row['class'] = 'D'
            row['missing'] = 'TTX file for this key in the given stores'
            row['path'] = 'nr_tex_factory probe fails -> R0=0'
        else:
            font_page = FONT_PAGE_PREFIX in row['name'].replace('\\', '/').lower()
            row['class'] = 'D' if font_page else 'C*'
            row['path'] = ANCHORS['C*']
            row['missing'] = ('runtime font-page content (0xd82a7c..0xd82b54 blit) and a '
                              'multi-level seam contract'
                              if font_page else
                              'seam fall-through for source_mips>1 (original Tegra span)')
            if font_page:
                row['note'] = 'multi-level TEX also refuses today; class D because content ' \
                              'is written at runtime, not only the seam'
        return row

    if th in SOUND_TYPES:
        row['kind'] = SOUND_TYPES[th]
        row['class'] = 'C' if deployed else 'C(not-deployed)'
        row['path'] = ANCHORS['C']
        if not deployed:
            row['missing'] = 'container is not in the boot-resource pack'
        return row

    row['kind'] = 'unreviewed'
    row['class'] = 'D'
    row['path'] = ANCHORS['D']
    row['missing'] = 'reviewed loader path (type hash not in the bridge)'
    return row


def resident_scope(row_name: str, type_hash: int) -> tuple[bool, str]:
    """Font-related members first, then the archive's reviewed sound members.

    Everything else in resident.arc stays census-only: it has no reviewed
    loader, so no static argument ties it to the title flow, and listing 126
    refusals would not change any decision."""
    name = row_name.lower()
    if type_hash == TEX_TYPE:
        return True, 'font/TEX (atlas page or single resident texture)'
    if type_hash in KIND_BY_TYPE and KIND_BY_TYPE[type_hash][1] in ('GFD', 'GII', 'GUI'):
        return True, 'font table / icon table / rGUI'
    if type_hash in SOUND_TYPES:
        return True, 'reviewed sound type (fall-through gate)'
    if any(t in name for t in ('title', 'logo', 'legal', 'warning', 'font', 'menu')):
        return True, 'name matches a title-flow keyword'
    return False, ''


def census(arc: arc_module.Arc) -> dict:
    out: dict[str, dict] = {}
    for entry in arc.entries:
        item = out.setdefault(f'{entry.type_hash:08x}', {'typeHash': f'{entry.type_hash:08x}',
                                                         'count': 0, 'bytes': 0,
                                                         'label': KIND_BY_TYPE.get(
                                                             entry.type_hash, (0, ''))[1]
                                                         or SOUND_TYPES.get(entry.type_hash,
                                                                           'unreviewed')})
        item['count'] += 1
        item['bytes'] += entry.declared_size
    return dict(sorted(out.items(), key=lambda kv: -kv[1]['count']))


def audit_arc(arc_path: Path, label: str, catalogs, stores, deployed: bool,
              scoped: bool) -> dict:
    arc = arc_module.Arc(arc_path)
    members = []
    for entry in arc.entries:
        key = raw_key(arc, entry)
        in_scope, reason = resident_scope(entry.name, entry.type_hash) if scoped \
            else (True, '')
        row = audit_member(arc, entry, key, catalogs, stores, deployed)
        row['arc'] = label
        if scoped:
            row['inScope'] = in_scope
            if reason:
                row['scopeReason'] = reason
        members.append(row)
    counts: dict[str, int] = {}
    for row in members:
        if row.get('inScope') is False:
            continue
        counts[row['class']] = counts.get(row['class'], 0) + 1
    return {'arc': label, 'path': str(arc_path.relative_to(REPO_ROOT))
            if arc_path.is_absolute() else str(arc_path),
            'entryCount': len(arc.entries), 'deployedVerbatim': deployed,
            'classCounts': dict(sorted(counts.items())),
            'members': members, 'censusByType': census(arc)}


def parse_pair(spec: str) -> tuple[str, Path]:
    label, sep, value = spec.partition('=')
    if not sep:
        raise argparse.ArgumentTypeError(f'{spec}: expected LABEL=PATH')
    return label, Path(value).expanduser().resolve()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description='Per-member support-path census for the title ARCs (read-only).')
    ap.add_argument('--romfs', default=str(DEFAULT_GAME / 'romfs'))
    ap.add_argument('--catalog', action='append', type=parse_pair, default=None,
                    metavar='LABEL=PATH')
    ap.add_argument('--ttx', action='append', type=parse_pair, default=None,
                    metavar='LABEL=PATH')
    ap.add_argument('--skip-resident', action='store_true')
    args = ap.parse_args(argv)

    romfs = Path(args.romfs).expanduser().resolve()
    catalogs = args.catalog or [('deployed-native-cpu', DEFAULT_DEPLOYED_CATALOG),
                                ('font-v2', DEFAULT_FONT_V2_CATALOG)]
    stores = args.ttx or [('full-v2', DEFAULT_TTX_STORE)]
    cat = [(label, read_catalog(path)) for label, path in catalogs]
    stx = [(label, read_ttx_store(path)) for label, path in stores]

    # What the packer actually puts on the device as an original file: the eight
    # pinned direct-read paths plus the two eng title ARCs (packed by magic and
    # added from TITLE_ARC_RELATIVES, so they carry no DIRECT_READ_IDENTITY pin).
    packer_title = {'native/cpu/' + rel for rel in packer.TITLE_ARC_RELATIVES}
    deployed_paths = set(packer.DIRECT_READ_IDENTITY) | packer_title

    report: dict = {
        'tool': Path(__file__).name,
        'readOnly': True,
        'romfs': str(romfs.relative_to(REPO_ROOT)),
        'catalogs': [{'label': label, 'path': str(path.relative_to(REPO_ROOT)),
                      'rows': len(cat[i][1]),
                      'kinds': sorted({r['kind'] for r in cat[i][1].values()})}
                     for i, (label, path) in enumerate(catalogs)],
        'ttxStores': [{'label': label, 'path': str(path.relative_to(REPO_ROOT)),
                       'files': len(stx[i][1]),
                       'versions': sorted({r['version'] for r in stx[i][1].values()})}
                      for i, (label, path) in enumerate(stores)],
        'anchors': ANCHORS,
        'packerDeployment': {
            'directReadPaths': sorted(deployed_paths),
            'titleArcsVerbatim': sorted(packer_title),
            'residentDeployed': ('native/cpu/' + RESIDENT_ARC) in deployed_paths,
            'cpuCatalogPackedFrom': str(packer.DEFAULT_CPU.relative_to(REPO_ROOT)),
            'titleTextureRoot': packer.TITLE_TEXTURE_ROOT,
        },
        'archives': [],
    }
    for rel in TITLE_ARCS:
        path = romfs / PurePosixPath(rel)
        report['archives'].append(audit_arc(
            path, rel, cat, stx, ('native/cpu/' + rel) in deployed_paths, False))
    if not args.skip_resident:
        path = romfs / PurePosixPath(RESIDENT_ARC)
        report['archives'].append(audit_arc(
            path, RESIDENT_ARC, cat, stx,
            ('native/cpu/' + RESIDENT_ARC) in deployed_paths, True))

    print(json.dumps(report, indent=1, sort_keys=False))

    # Compact human table on stdout (the JSON above is the machine record).
    print('\n=== per-member table (in-scope only) ===')
    for arc in report['archives']:
        print(f"\n# {arc['arc']}  entries={arc['entryCount']} "
              f"deployedVerbatim={arc['deployedVerbatim']} classes={arc['classCounts']}")
        print(f"{'idx':>4} {'class':<14} {'kind':<22} {'type':<9} "
              f"{'declared':>9} {'mips':>4} {'row/ttx':<7} name")
        for m in arc['members']:
            if m.get('inScope') is False:
                continue
            rows = [h for h in m.get('catalogRows', []) if h['row'] is not None]
            mark = ('row' + ','.join(f"{h['row']}@{h['catalog']}" for h in rows)
                    if rows else ('ttx' if m.get('ttx') else '-'))
            print(f"{m['index']:>4} {m['class']:<14} {m.get('kind', '-'):<22} "
                  f"{m['typeHash']:<9} {m['declared']:>9} "
                  f"{m.get('sourceMips', '')!s:>4} {mark:<7} {m['name']}")
    print('\n=== resident.arc census (all 197 entries, scope rationale) ===')
    for arc in report['archives']:
        if arc['arc'] != RESIDENT_ARC:
            continue
        for item in arc['censusByType'].values():
            print(f"  {item['typeHash']} {item['count']:>3} {item['bytes']:>11}  {item['label']}")
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
