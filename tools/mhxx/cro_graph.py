#!/usr/bin/env python3
"""Build the CRO/CRS dependency graph and P1A validation report.

Reads all 109 `.cro` modules plus `static.crs` and writes:

  docs/evidence/cro-graph.json
  docs/evidence/cro-graph.dot

Resolution model (verified against the samples):
  * An `ImportModuleEntry` names a target module and points at a sub-table of
    anonymous imports (8 B entries: segment tag + relocation batch offset).
  * An anonymous-import tag is a direct (segment, offset) position in the
    *target module*, not a named-export index. All 33,451 tags in the 110 files
    fall inside the target module's declared segment ranges.
  * `static.crs` named exports (198) are C++ runtime symbols; none of the
    anonymous imports refer to them by exact tag. That is reported, not
    "fixed" by guessing names.

Candidate functions are reported with raw bytes and optional capstone decodes
in both ARM and Thumb modes; the mode is a hint, not a proven execution state.
No module is loaded, linked or executed.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import sys
import time
from collections import Counter
from pathlib import Path

import cro as cro_mod

PROJECT = Path(__file__).resolve().parents[2]
DEFAULT_ROOT = PROJECT / 'references/repacks/3ds_pack/romfs/modules_MasterRelease'
DEFAULT_CODE = PROJECT / 'references/derived/3ds-baseline/exefs/code.decompressed.bin'
FALLBACK_CODE = PROJECT / 'references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin'
CAPSTONE_LIBS = PROJECT / 'references/tools/pylibs'

EXPECTED = {
    'cro_count': 109,
    'cro_anonymous': 31_732,
    'cro_external': 48_206,
    'cro_internal': 87_776,
    'cro_bss_header': 85_048,
    'static_named_exports': 198,
    'static_anonymous': 1_719,
    'static_external': 1_763,
    'roem001_anonymous': 392,
    'roem001_external': 563,
    'roem001_internal': 1_271,
    'segment_text': 6_528_300,
    'segment_rodata': 439_540,
    'segment_data': 396_328,
    'segment_bss': 81_488,
    'all_anonymous': 33_451,
}


def _load_capstone():
    if CAPSTONE_LIBS.exists() and str(CAPSTONE_LIBS) not in sys.path:
        sys.path.append(str(CAPSTONE_LIBS))
    if importlib.util.find_spec('capstone') is None:
        return None
    import capstone  # noqa: PLC0415  (optional accelerator)
    return capstone


def _disasm(capstone, blob: bytes, address: int, thumb: bool) -> list[str]:
    if capstone is None:
        return []
    mode = capstone.CS_MODE_THUMB if thumb else capstone.CS_MODE_ARM
    md = capstone.Cs(capstone.CS_ARCH_ARM, mode)
    out = []
    for ins in md.disasm(blob, address):
        out.append(f'{ins.mnemonic} {ins.op_str}'.strip())
        if len(out) >= 6:
            break
    return out


def _code_image() -> tuple[bytes, Path]:
    for path in (DEFAULT_CODE, FALLBACK_CODE):
        if path.exists():
            return path.read_bytes(), path
    raise FileNotFoundError('decompressed code image missing; run fix_inputs.py')


def _static_code_offset(static: cro_mod.Cro, segment: int, offset: int,
                        image: bytes) -> int | None:
    if segment >= len(static.segments):
        return None
    seg = static.segments[segment]
    if seg.kind == 'bss' or seg.size == 0:
        return None
    load = static.segments[0].offset
    pos = seg.offset - load + offset
    if 0 <= pos < len(image):
        return pos
    return None


def _anon_entries(module: cro_mod.Cro,
                  imp: cro_mod.ImportModule) -> list[tuple[int, int]] | None:
    if imp.anonymous_count == 0:
        return []
    base = module.field('ImportAnonymousTableOffset')
    if imp.anonymous_offset < base:
        return None
    start = (imp.anonymous_offset - base) // 8
    end = start + imp.anonymous_count
    if end > len(module.import_anonymous):
        return None
    return module.import_anonymous[start:end]


def build(root: Path) -> tuple[dict, str]:
    files = sorted(root.glob('*.cro')) + [root / 'static.crs']
    modules = [cro_mod.parse_cro(p) for p in files]
    by_name = {m.module_name: m for m in modules}
    static = next(m for m in modules if m.name == 'static.crs')
    roem = next(m for m in modules if m.module_name == 'roEm001')
    cro_modules = [m for m in modules if m.name.endswith('.cro')]

    checks = []

    def check(name: str, got: object, want: object) -> None:
        checks.append({'name': name, 'got': got, 'want': want, 'ok': got == want})

    check('cro_count', len(cro_modules), EXPECTED['cro_count'])
    check('cro_anonymous', sum(len(m.import_anonymous) for m in cro_modules),
          EXPECTED['cro_anonymous'])
    check('cro_external', sum(len(m.external_relocs) for m in cro_modules),
          EXPECTED['cro_external'])
    check('cro_internal', sum(len(m.internal_relocs) for m in cro_modules),
          EXPECTED['cro_internal'])
    check('cro_bss_header', sum(m.field('BssSize') for m in cro_modules),
          EXPECTED['cro_bss_header'])
    check('static_named_exports', len(static.exports_named),
          EXPECTED['static_named_exports'])
    check('static_anonymous', len(static.import_anonymous),
          EXPECTED['static_anonymous'])
    check('static_external', len(static.external_relocs),
          EXPECTED['static_external'])

    segment_totals: Counter[str] = Counter()
    for module in cro_modules:
        for seg in module.segments:
            segment_totals[seg.kind] += seg.size
    for kind in ('text', 'rodata', 'data', 'bss'):
        key = f'segment_{kind}'
        check(key, segment_totals[kind], EXPECTED[key])
    check('static_data_segment', static.segments[2].size, 733_508)
    check('static_data_segment_equals_data_plus_bss',
          static.segments[2].size, 265_184 + 468_324)

    check('roem001_anonymous', len(roem.import_anonymous),
          EXPECTED['roem001_anonymous'])
    check('roem001_external', len(roem.external_relocs),
          EXPECTED['roem001_external'])
    check('roem001_internal', len(roem.internal_relocs),
          EXPECTED['roem001_internal'])
    check('roem001_import_module', [m.name for m in roem.import_modules], ['|static|'])

    # Resolve every anonymous import against its declared target module.
    all_in = all_out = all_named = all_unresolved = 0
    roem_usage: Counter[tuple[int, int]] = Counter()
    roem_outside = 0
    roem_named = 0
    missing_targets: list[str] = []
    for module in modules:
        for imp in module.import_modules:
            target = by_name.get(imp.name)
            if target is None:
                all_unresolved += imp.anonymous_count
                missing_targets.append(f'{module.module_name}->{imp.name}')
                continue
            entries = _anon_entries(module, imp)
            if entries is None:
                all_unresolved += imp.anonymous_count
                missing_targets.append(f'{module.module_name}->{imp.name} (bad subtable)')
                continue
            segments = {s.index: s for s in target.segments}
            exports = {(e.segment, e.offset) for e in target.exports_named}
            for tag, _batch in entries:
                segment, offset = cro_mod.split_tag(tag)
                seg = segments.get(segment)
                inside = seg is not None and (
                    (seg.size > 0 and offset < seg.size) or
                    (seg.size == 0 and offset == 0))
                if not inside:
                    all_out += 1
                    if module is roem:
                        roem_outside += 1
                    continue
                all_in += 1
                if (segment, offset) in exports:
                    all_named += 1
                    if module is roem:
                        roem_named += 1
                if module is roem:
                    roem_usage[(segment, offset)] += 1

    check('anonymous_targets_total', all_in + all_out, EXPECTED['all_anonymous'])
    check('anonymous_targets_inside_target_segments', all_in, EXPECTED['all_anonymous'])
    check('anonymous_targets_outside_segments', all_out, 0)
    check('anonymous_targets_missing_module', all_unresolved, 0)
    check('anonymous_named_export_exact', all_named, 0)
    check('roem001_targets_in_static', sum(roem_usage.values()),
          EXPECTED['roem001_anonymous'])
    check('roem001_targets_outside_static', roem_outside, 0)
    check('roem001_named_export_exact', roem_named, 0)

    image, image_path = _code_image()
    capstone = _load_capstone()
    roem_data = roem.path.read_bytes()

    def probe(module: cro_mod.Cro, name: str, segment: int, offset: int,
              blob: bytes | None, address: int | None) -> dict:
        if blob is None or address is None:
            return {'module': module.module_name, 'name': name,
                    'segment': segment, 'offset': f'0x{offset:x}',
                    'bytes16': None, 'mode_hint': 'unknown',
                    'arm': [], 'thumb': []}
        thumb = bool(offset & 1)
        kind = (module.segments[segment].kind
                if segment < len(module.segments) else 'unknown')
        return {
            'module': module.module_name, 'name': name, 'segment': segment,
            'segment_kind': kind,
            'offset': f'0x{offset:x}', 'address': f'0x{address:x}',
            'bytes16': blob[:16].hex(),
            'mode_hint': 'thumb' if thumb else 'arm',
            'arm': _disasm(capstone, blob, address, False),
            'thumb': _disasm(capstone, blob, address, True),
        }

    candidates = []
    for export in roem.exports_named:
        seg = roem.segments[export.segment] if export.segment < len(roem.segments) else None
        if seg is not None and seg.kind == 'text':
            file_off = seg.offset + export.offset
            blob = roem_data[file_off:file_off + 32]
            candidates.append(probe(roem, export.name, export.segment,
                                    export.offset, blob, file_off))
        else:
            candidates.append(probe(roem, export.name, export.segment,
                                    export.offset, None, None))
    text_targets = [(key, n) for key, n in roem_usage.most_common()
                    if key[0] < len(static.segments)
                    and static.segments[key[0]].kind == 'text'][:8]
    for (segment, offset), count in text_targets:
        code_off = _static_code_offset(static, segment, offset, image)
        blob = image[code_off:code_off + 32] if code_off is not None else None
        names = [e.name for e in static.exports_named
                 if (e.segment, e.offset) == (segment, offset)]
        item = probe(static, names[0] if names else '<anonymous static target>',
                     segment, offset, blob, code_off)
        item['roem001_references'] = count
        candidates.append(item)

    module_records = []
    for module in modules:
        module_records.append({
            'file': module.name, 'module_name': module.module_name,
            'size': module.data_size, 'bss_size': module.field('BssSize'),
            'code_offset': module.field('CodeOffset'),
            'code_size': module.field('CodeSize'),
            'data_offset': module.field('DataOffset'),
            'data_size': module.field('DataSize'),
            'segments': [{'index': s.index, 'offset': f'0x{s.offset:x}',
                          'size': s.size, 'kind': s.kind} for s in module.segments],
            'counts': {
                'exports_named': len(module.exports_named),
                'exports_indexed': len(module.exports_indexed),
                'import_modules': len(module.import_modules),
                'import_named': len(module.import_named),
                'import_indexed': len(module.import_indexed),
                'import_anonymous': len(module.import_anonymous),
                'static_anonymous': len(module.static_anonymous),
                'external_relocs': len(module.external_relocs),
                'internal_relocs': len(module.internal_relocs),
                'static_relocs': len(module.static_relocs),
            },
            'reloc_types': {str(k): v for k, v in sorted(module.reloc_types().items())},
            'import_modules': [{'name': m.name, 'indexed': m.indexed_count,
                                'anonymous': m.anonymous_count}
                               for m in module.import_modules],
            'exports_named': [{'name': e.name, 'segment': e.segment,
                               'offset': f'0x{e.offset:x}'}
                              for e in module.exports_named][:64],
            'errors': module.errors,
        })

    edges = []
    for module in modules:
        for imp in module.import_modules:
            edges.append({'from': module.module_name, 'to': imp.name,
                          'indexed': imp.indexed_count,
                          'anonymous': imp.anonymous_count})
    dot = ['digraph cro {', '  rankdir=LR;', '  node [shape=box, fontsize=9];',
           '  "|static|" [style=filled, fillcolor=lightyellow];']
    for module in modules:
        dot.append(f'  "{module.module_name}";')
    for edge in edges:
        dot.append(f'  "{edge["from"]}" -> "{edge["to"]}" '
                   f'[label="{edge["anonymous"]}"];')
    dot.append('}')

    totals = {
        'files': len(modules),
        'cro_files': len(cro_modules),
        'cro_anonymous': sum(len(m.import_anonymous) for m in cro_modules),
        'cro_external': sum(len(m.external_relocs) for m in cro_modules),
        'cro_internal': sum(len(m.internal_relocs) for m in cro_modules),
        'cro_code_size_sum': sum(m.field('CodeSize') for m in modules),
        'cro_bss_header_sum': sum(m.field('BssSize') for m in cro_modules),
        'anonymous_all_files': sum(len(m.import_anonymous) for m in modules),
        'segment_totals': dict(segment_totals),
        'static_segments': [{'kind': s.kind, 'offset': f'0x{s.offset:x}',
                             'size': s.size} for s in static.segments],
        'edge_count': len(edges),
        'missing_target_modules': sorted(set(missing_targets)),
    }
    result = {
        'schema_version': 1,
        'date': time.strftime('%Y-%m-%d'),
        'scope': ('static CRO/CRS header, segment, export/import and relocation '
                  'tables; per-import-module anonymous-target resolution against '
                  'target segment bounds; candidate bytes/disassembly. No loading, '
                  'linking or execution.'),
        'root': str(root),
        'code_image': {'path': str(image_path), 'size': len(image),
                       'sha256': hashlib.sha256(image).hexdigest()},
        'capstone': capstone is not None,
        'totals': totals,
        'validation': {
            'all_ok': all(c['ok'] for c in checks),
            'checks': checks,
        },
        'roem001_links': {
            'import_module': [m.name for m in roem.import_modules],
            'anonymous_imports': len(roem.import_anonymous),
            'targets_in_static_segments': sum(roem_usage.values()),
            'targets_outside_static_segments': roem_outside,
            'named_export_exact_matches': roem_named,
            'note': ('anonymous imports are direct segment+offset targets; '
                     'static.crs named exports are C++ runtime symbols and are '
                     'not the referents of these imports'),
            'usage_top': [{'tag': f'0x{((o << 4) | s):08x}', 'segment': s,
                           'offset': f'0x{o:x}', 'references': n,
                           'static_exports_exact': [
                               e.name for e in static.exports_named
                               if (e.segment, e.offset) == (s, o)]}
                          for (s, o), n in roem_usage.most_common(10)],
        },
        'candidates': candidates,
        'modules': module_records,
        'graph': {'nodes': len(modules), 'edges': edges},
    }
    return result, '\n'.join(dot) + '\n'


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description='Build CRO/CRS static graph')
    ap.add_argument('--root', type=Path, default=DEFAULT_ROOT)
    ap.add_argument('--out', type=Path,
                    default=PROJECT / 'docs/evidence/cro-graph.json')
    ap.add_argument('--dot', type=Path,
                    default=PROJECT / 'docs/evidence/cro-graph.dot')
    args = ap.parse_args(argv)
    result, dot = build(args.root)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(result, indent=2) + '\n')
    args.dot.write_text(dot)
    validation = result['validation']
    print(f'modules={result["totals"]["files"]} '
          f'edges={result["totals"]["edge_count"]} '
          f'roem001_targets_in_static={result["roem001_links"]["targets_in_static_segments"]}'
          f'/{result["roem001_links"]["anonymous_imports"]} '
          f'validation_all_ok={validation["all_ok"]}')
    for item in validation['checks']:
        if not item['ok']:
            print(f'  FAIL {item["name"]}: got={item["got"]!r} want={item["want"]!r}')
    print(f'wrote {args.out} ({args.out.stat().st_size} B) and {args.dot}')
    return 0 if validation['all_ok'] else 1


if __name__ == '__main__':
    raise SystemExit(main(sys.argv[1:]))
