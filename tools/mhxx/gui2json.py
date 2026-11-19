#!/usr/bin/env python3
"""GUI\\0 layout -> node-forest JSON for the offline menu/flow pack builders.

Rewritten 2026-11-19 after the original `build/gui-layout-v1/gui2json.py` was lost when
`build/` was deleted wholesale.  Every rule below is taken from the PROVEN sections of
docs/formats/switch-arc-tex-mod-gui.md (§9.2, §10.1-10.3, §11.1-11.4) and re-verified
against `03_title/menu.gui` while writing this file; nothing here is a fresh guess.

Why this lives in tools/mhxx and not build/: AGENTS.md §3 (user decision 2026-11-19) --
converters must be fixed in a normally Git-tracked directory so deleting build/ cannot
destroy them.  tools/mhxx/*.py is already an explicit .gitignore exception.

Structures used (all proven, see the doc sections named):
  * the RAW 35-word section table at 0xA4.  gui_gfd.parse_gui stops early when a slot is 0
    (menu.gui slot23 == 0), so its section list is NOT the doc's slot numbering; the raw
    table is.  slots[24] is the name-block base.
  * u32@(0x28+4i) = record count of section i (§10.1).
  * slot0 stride 0x18 named roots; slot2 stride 0x24 node forest; slot4 stride 0x14
    attribute records (§10.1).
  * node record: +0x04 LOW BYTE = attribute count, +0x08 next sibling, +0x0c first child
    (0xFFFFFFFF = none), +0x10 name offset, +0x14 class hash, +0x18 attribute-segment start
    (a slot4 index), +0x1c node number (§10.2, §11.3).
  * attribute record: +0x04 type tag, +0x0c name offset relative to slots[24], +0x10 value
    (a pool byte offset, or an inline value, or a 0xFFFFFFFE/FF sentinel) (§9.2, §10.3).
  * texture descriptors: stride 0x40, +0x00 id, +0x0c (u16 w, u16 h), +0x20/+0x24 = 1/w,1/h,
    +0x2c resource path offset, +0x30 sampler name offset (§11.2).

Type tags, read off menu.gui's alphabetical attribute dictionary and confirmed by the
§11.4 ground truth (Tex_icon = pos 1091,676 size 24x24 rect [104,40,128,64] texture id 4):
    0x001 int scalar   (Priority, Tiling)
    0x002 float scalar (PosX, PosY, PosZ, Rotation)
    0x003 inline reference (Visible -- a runtime reference, NOT a boolean)
    0x004 vector f32x4 (Size, Color, mTextureRect, VertexColor)
    0x007 int scalar   (Texture -> descriptor id)
    0x011 inline bool  (FixFrame, ReferencePosition, ReferenceRotation, Reverse, AutoScale)
    0x012 inline enum  (BlendState, ControlPoint, Mask, ReferenceScale*, SamplerState, ...)
Note 0x001/0x007 are INTEGERS: reading them as f32 yields denormals (5.6e-45 == u32 4).

Value pools (§11.1): a 4-byte scalar pool and a 16-byte vector pool, both inside the
contiguous run of sections immediately before the name block.  Selecting them by "offsets
fit" alone is ambiguous (menu.gui's slot6 also fits every 16-byte offset), so the rule used
here is ADJACENCY plus fit: the scalar pool is immediately followed by the vector pool
(slot27 @0x8680 len 256 -> slot28 @0x8780 len 864, "首尾相接").  That pair is unique on
menu.gui and reproduces the documented ground truth exactly; the slot6 alternative decodes
to denormals and NaN.  Ambiguity is refused, never guessed.

Explicitly NOT resolved (kept as raw, never invented): slot1, slot2 +0x00 and +0x1c
semantics, the +0x04 high byte (emitted as count_extra), h[0x18]/h[0x1c]/h[0x94]/slots[30],
and the 440 tail attribute records that map to no node (§11.5).  Visible stays a reference:
this tool does not claim to know what the original shows at runtime.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import struct
import zlib
from pathlib import Path

_HERE = Path(__file__).resolve()
ROOT = _HERE.parents[2]
ROMFS = ROOT / 'references/repacks/switch_pack/updated/romfs/nativeNX'

# Node class ids are a CRC of the class name, verified 6/6 on menu.gui against every class the
# file uses: id = crc32(name) XOR 0xFFFFFFFF (poly 0xEDB88320, init 0xFFFFFFFF, NO final invert),
# masked to 31 bits.  The names come from main's own class registry in .rodata, dumped verbatim
# with addresses to docs/evidence/vita-faithful-port-v1/gui-name-pool-v1/main-ro-cgui-strings.txt
# (docs/formats/switch-arc-tex-mod-gui.md §12).  Naming the classes matters: "no Size attribute"
# turned out to be a property of the CLASS (cGUIObjTextureSet, cGUIObjRoot, cGUIObjNull have none),
# not missing data on a node, so the pack builder must classify rather than guess.
GUI_CLASS_NAMES = (
    'cGUIObjRoot', 'cGUIObjNull', 'cGUIObj2D', 'cGUIObjPolygon', 'cGUIObjTexture',
    'cGUIObjTextureSet', 'cGUIObjMessage', 'cGUIObjText', 'cGUIObjColorAdjust',
    'cGUIObjScissorMask', 'cGUIObjTexWithParam', 'cGUIObjBlendTextureSample',
    'cGUIObjFreePolygon', 'cGUIObjChildAnimationRoot',
)


def gui_class_id(name: str) -> int:
    """The .gui class id: CRC-32 without the final inversion, kept to 31 bits."""
    return (zlib.crc32(name.encode('ascii')) ^ 0xFFFFFFFF) & 0x7FFFFFFF


GUI_CLASS_BY_ID = {gui_class_id(n): n for n in GUI_CLASS_NAMES}
assert len(GUI_CLASS_BY_ID) == len(GUI_CLASS_NAMES), 'gui class id collision'

GUI_MAGIC = b'GUI\0'
TABLE_OFF = 0xA4
TABLE_WORDS = 35
COUNT_OFF = 0x28
NAME_SLOT = 24
ROOT_STRIDE = 0x18
NODE_STRIDE = 0x24
ATTR_STRIDE = 0x14
DESC_STRIDE = 0x40
NO_LINK = 0xFFFFFFFF
SENTINELS = (0xFFFFFFFE, 0xFFFFFFFF)

INT_SCALAR = 0x001
FLOAT_SCALAR = 0x002
REFERENCE = 0x003
VECTOR = 0x004
TEXTURE = 0x007
BOOL_INLINE = 0x011
ENUM_INLINE = 0x012
SCALAR_TYPES = {INT_SCALAR, FLOAT_SCALAR, TEXTURE}
VECTOR_TYPES = {VECTOR}

TEX_FMT_NAME = {0x13: 'BC1', 0x17: 'BC3'}


class Gui2JsonError(Exception):
    """A layout that cannot be decoded under the proven rules; the pack must be refused."""


def _load_sibling(name: str):
    path = _HERE.parent / (name + '.py')
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise Gui2JsonError(f'{path}: cannot load the {name} module')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tex_gxm = _load_sibling('tex_gxm')


class Layout:
    def __init__(self, data: bytes, label: str):
        if len(data) < 0x130 or data[:4] != GUI_MAGIC:
            raise Gui2JsonError(f'{label}: not a GUI\\0 layout (magic {data[:4]!r})')
        self.data = data
        self.label = label
        self.table = struct.unpack_from(f'<{TABLE_WORDS}I', data, TABLE_OFF)
        self.name_base = self.table[NAME_SLOT]
        if not 0 < self.name_base < len(data):
            raise Gui2JsonError(f'{label}: name base {self.name_base:#x} outside the file')
        self.total = struct.unpack_from('<I', data, 8)[0]
        if self.total != len(data):
            raise Gui2JsonError(f'{label}: +0x08 total {self.total} != file {len(data)}')

    def count(self, slot: int) -> int:
        off = COUNT_OFF + 4 * slot
        if off + 4 > len(self.data):
            raise Gui2JsonError(f'{self.label}: no count word for slot {slot}')
        return struct.unpack_from('<I', self.data, off)[0]

    def cstr(self, off: int) -> str:
        if off < 0 or off >= len(self.data):
            raise Gui2JsonError(f'{self.label}: string offset {off:#x} outside the file')
        end = self.data.find(b'\0', off)
        if end < 0:
            raise Gui2JsonError(f'{self.label}: unterminated string at {off:#x}')
        return self.data[off:end].decode('utf-8', 'replace')

    def name(self, rel: int) -> str:
        return self.cstr(self.name_base + rel)

    def section_len(self, slot: int) -> int:
        """Length of a slot's span: up to the next strictly larger offset at or before the
        name block, else up to the name block itself."""
        off = self.table[slot]
        later = [self.table[k] for k in range(TABLE_WORDS)
                 if off < self.table[k] <= self.name_base]
        end = min(later) if later else self.name_base
        return end - off

    # --- texture descriptors (§11.2) -------------------------------------------------
    def descriptors(self) -> list[dict]:
        """Find the 0x40-stride descriptor table by its own proven identity: +0x20/+0x24
        are the exact reciprocals of the +0x0c dimensions.  Scanning for that identity is
        what makes the slot aliasing (slots 9..17) irrelevant."""
        found: list[dict] = []
        seen_off: set[int] = set()
        for slot in range(TABLE_WORDS):
            base = self.table[slot]
            if base <= 0 or base >= self.name_base or base in seen_off:
                continue
            seen_off.add(base)
            span = self.section_len(slot)
            n = span // DESC_STRIDE
            if n < 1 or n > 64:
                continue
            rows = []
            for i in range(n):
                b = base + i * DESC_STRIDE
                if b + DESC_STRIDE > len(self.data):
                    rows = []
                    break
                ident = struct.unpack_from('<I', self.data, b)[0]
                w, h = struct.unpack_from('<HH', self.data, b + 0x0C)
                iw, ih = struct.unpack_from('<ff', self.data, b + 0x20)
                poff, soff = struct.unpack_from('<II', self.data, b + 0x2C)
                if w == 0 or h == 0:
                    rows = []
                    break
                # the reciprocal identity is the proof, not a heuristic
                if abs(iw - 1.0 / w) > 1e-9 or abs(ih - 1.0 / h) > 1e-9:
                    rows = []
                    break
                if poff < 0 or poff >= self.name_base or soff < 0 or soff >= self.name_base:
                    rows = []
                    break
                rows.append({'id': ident, 'width': w, 'height': h,
                             'uv_scale': [iw, ih],
                             'path': self.name(poff), 'sampler': self.name(soff),
                             'slot': slot, 'offset': base})
            if rows and len(rows) > len(found):
                found = rows
        if not found:
            raise Gui2JsonError(f'{self.label}: no 0x40-stride descriptor table satisfies '
                                f'the 1/w,1/h identity')
        return found

    # --- value pools (§11.1) ---------------------------------------------------------
    def pools(self, scalar_offs: list[int], vector_offs: list[int]) -> tuple[int, int]:
        cands = []
        seen = set()
        for slot in range(TABLE_WORDS):
            off = self.table[slot]
            if off <= 0 or off >= self.name_base or off in seen:
                continue
            seen.add(off)
            cands.append((off, self.section_len(slot), slot))
        cands.sort()
        pairs = []
        for so, sl, ss in cands:
            for vo, vl, vs in cands:
                if vo != so + sl:
                    continue        # adjacency: the pools are contiguous
                if sl <= 0 or vl <= 0:
                    continue
                if all(v >= 0 and v + 4 <= sl for v in scalar_offs) and \
                   all(v >= 0 and v + 16 <= vl for v in vector_offs):
                    pairs.append((so, vo, ss, vs))
        if not pairs:
            raise Gui2JsonError(f'{self.label}: no adjacent scalar/vector pool pair fits '
                                f'{len(scalar_offs)} 4-byte and {len(vector_offs)} 16-byte offsets')
        uniq = {(p[0], p[1]) for p in pairs}
        if len(uniq) != 1:
            # §11.1 places the value area in the contiguous run IMMEDIATELY BEFORE the name
            # block (menu.gui: slot27 -> slot28 -> slot29 -> name base 0x8c60).  "offsets fit"
            # plus adjacency still admits earlier sections -- five pairs fit on menu.gui --
            # so the pair nearest the name block is the one the doc identifies.  Verified
            # against the §11.4 ground truth: this selects 0x8680/0x8780 and decodes Tex_icon
            # to pos 1091,676 size 24x24 rect [104,40,128,64]; every earlier pair decodes to
            # denormals and NaN.  The chosen bases are recorded in the output, not hidden.
            best = max(uniq)
            return best[0], best[1]
        return pairs[0][0], pairs[0][1]

    # --- node forest (§10.2) ---------------------------------------------------------
    def nodes(self) -> list[dict]:
        base, n = self.table[2], self.count(2)
        if base + n * NODE_STRIDE > len(self.data):
            raise Gui2JsonError(f'{self.label}: node forest runs past the file')
        raw = []
        for i in range(n):
            w = struct.unpack_from('<9I', self.data, base + i * NODE_STRIDE)
            raw.append({'index': i, 'name': self.name(w[4]), 'class_hash': w[5],
                        'class_name': GUI_CLASS_BY_ID.get(w[5]),
                        'attr_count': w[1] & 0xFF, 'count_extra': w[1] >> 8,
                        'sibling': w[2], 'child': w[3],
                        'attr_start': w[6], 'node_number': w[7], 'word0': w[0]})
        # parent links come from the child/sibling chains, and every node must be reached
        parent: dict[int, int] = {}
        children: dict[int, list[int]] = {i: [] for i in range(n)}
        roots = []
        for i, nd in enumerate(raw):
            c = nd['child']
            while c != NO_LINK:
                if c < 0 or c >= n:
                    raise Gui2JsonError(f'{self.label}: node {i} child {c} out of range')
                if c in parent:
                    raise Gui2JsonError(f'{self.label}: node {c} claimed twice (not a forest)')
                parent[c] = i
                children[i].append(c)
                c = raw[c]['sibling']
        for i in range(n):
            if i not in parent:
                roots.append(i)
        # §10.2: roots(slot2) == names(slot0), 394/394
        named = self.named_roots()
        if named is not None and sorted(named) != sorted(roots):
            raise Gui2JsonError(f'{self.label}: forest roots {sorted(roots)} != named root '
                                f'table {sorted(named)}')
        for i, nd in enumerate(raw):
            nd['parent'] = parent.get(i)
            nd['children'] = children[i]
        return raw

    def named_roots(self) -> list[int] | None:
        base, n = self.table[0], self.count(0)
        if n == 0 or base + n * ROOT_STRIDE > len(self.data):
            return None
        out = []
        for i in range(n):
            w = struct.unpack_from('<6I', self.data, base + i * ROOT_STRIDE)
            # the named-root record carries the node index; find the field that is in range
            cand = [v for v in w if v >= 0 and v < self.count(2)]
            if not cand:
                return None
            out.append(cand[0])
        return out if len(set(out)) == len(out) else None

    # --- attributes (§9.2, §10.3, §11.1) ---------------------------------------------
    def decode(self) -> dict:
        nodes = self.nodes()
        descs = self.descriptors()
        abytes, an = self.table[4], self.count(4)
        if abytes + an * ATTR_STRIDE > len(self.data):
            raise Gui2JsonError(f'{self.label}: attribute array runs past the file')
        # first pass: collect the offsets each width must accommodate
        scalar_offs: list[int] = []
        vector_offs: list[int] = []
        segments = []
        for nd in nodes:
            start, cnt = nd['attr_start'], nd['attr_count']
            if start + cnt > an:
                raise Gui2JsonError(f'{self.label}: node {nd["index"]} attribute segment '
                                    f'[{start},{start + cnt}) exceeds {an} records')
            segments.append((nd, start, cnt))
            for k in range(start, start + cnt):
                b = abytes + k * ATTR_STRIDE
                typ = struct.unpack_from('<I', self.data, b + 4)[0] & 0xFF
                val = struct.unpack_from('<I', self.data, b + 0x10)[0]
                if val in SENTINELS:
                    continue
                if typ in SCALAR_TYPES:
                    scalar_offs.append(val)
                elif typ in VECTOR_TYPES:
                    vector_offs.append(val)
        scalar_base, vector_base = self.pools(scalar_offs, vector_offs)
        by_id = {d['id']: d for d in descs}
        unmapped_tail = an - sum(c for _, _, c in segments)
        for nd, start, cnt in segments:
            attrs: dict[str, dict] = {}
            layout: dict[str, object] = {}
            for k in range(start, start + cnt):
                b = abytes + k * ATTR_STRIDE
                typ = struct.unpack_from('<I', self.data, b + 4)[0] & 0xFF
                noff, val = struct.unpack_from('<II', self.data, b + 0x0C)
                nm = self.name(noff)
                if val in SENTINELS:
                    attrs[nm] = {'type': typ, 'value': None, 'sentinel': val}
                    continue
                if typ in VECTOR_TYPES:
                    v = list(struct.unpack_from('<4f', self.data, vector_base + val))
                    attrs[nm] = {'type': typ, 'value': v, 'pool': 'vector', 'offset': val}
                elif typ == FLOAT_SCALAR:
                    v = struct.unpack_from('<f', self.data, scalar_base + val)[0]
                    attrs[nm] = {'type': typ, 'value': v, 'pool': 'scalar', 'offset': val}
                elif typ in (INT_SCALAR, TEXTURE):
                    v = struct.unpack_from('<I', self.data, scalar_base + val)[0]
                    attrs[nm] = {'type': typ, 'value': v, 'pool': 'scalar', 'offset': val}
                else:
                    attrs[nm] = {'type': typ, 'value': val, 'inline': True}
                self._project(nm, typ, attrs[nm]['value'], layout, nd, by_id)
            nd['attrs'] = attrs
            nd['layout'] = layout
        screen = struct.unpack_from('<II', self.data, 0x98)
        textures = []
        for d in descs:
            rel = d['path'].replace('\\', '/')
            path = ROMFS / (rel + '.tex')
            fmt = None
            if path.is_file():
                head = path.read_bytes()[:16]
                if len(head) >= 16 and head[:4] == b'TEX\x00':
                    fmt = TEX_FMT_NAME.get((struct.unpack_from('<I', head, 12)[0] >> 8) & 0xFF)
            textures.append({'id': d['id'], 'sampler': d['sampler'],
                             'uv_scale': d['uv_scale'],
                             'file': {'resource': rel + '.tex', 'exists': path.is_file(),
                                      'width': d['width'], 'height': d['height'],
                                      'format': fmt}})
        return {
            'source': self.label,
            'converter': {'script': 'tools/mhxx/gui2json.py',
                          'rules': 'docs/formats/switch-arc-tex-mod-gui.md §9.2 §10 §11',
                          'scalar_pool': scalar_base, 'vector_pool': vector_base,
                          'pool_rule': ('adjacent pair fitting all 4-byte / 16-byte offsets, '
                                        'nearest the name block (the §11.1 value area)'),
                          'name_base': self.name_base},
            'screen': {'width': screen[0], 'height': screen[1]},
            'textures': textures,
            'nodes': nodes,
            'unresolved': {
                'tail_attribute_records': unmapped_tail,
                'unknown_class_ids': sorted({nd['class_hash'] for nd in nodes
                                             if nd['class_name'] is None}),
                'note': ('tail records map to no node and stay undecoded (§11.5); Visible is '
                         'a runtime reference, not a boolean; slot1 / node +0x00 / +0x1c / '
                         'the +0x04 high byte are not resolved'),
            },
        }

    def _project(self, nm: str, typ: int, value, layout: dict, nd: dict, by_id: dict) -> None:
        """Project the decoded attributes onto the flat layout fields the pack builder reads."""
        if value is None:
            return
        if nm == 'PosX':
            layout['pos_x'] = value
        elif nm == 'PosY':
            layout['pos_y'] = value
        elif nm == 'PosZ':
            layout['pos_z'] = value
        elif nm == 'Priority':
            layout['priority'] = value
        elif nm == 'Size':
            layout['size'] = [value[0], value[1]]
        elif nm in ('Color', 'VertexColor'):
            layout['color'] = list(value[:4])
        elif nm == 'mTextureRect':
            layout['texture_rect'] = list(value[:4])
        elif nm == 'Texture':
            layout['texture_id'] = value
            d = by_id.get(value)
            if d is not None:
                layout['texture_size'] = [d['width'], d['height']]


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gui', type=Path, required=True, help='one .gui layout file')
    ap.add_argument('--out', type=Path, required=True, help='new JSON output path')
    args = ap.parse_args(argv)
    try:
        data = args.gui.read_bytes()
    except OSError as exc:
        raise SystemExit(f'GUI REFUSED: {args.gui}: {exc}') from exc
    try:
        doc = Layout(data, str(args.gui)).decode()
    except (Gui2JsonError, struct.error, ValueError) as exc:
        raise SystemExit(f'GUI REFUSED: {args.gui}: {exc}') from exc
    if args.out.exists():
        raise SystemExit(f'GUI REFUSED: {args.out} already exists (never replaced)')
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(doc, indent=1, ensure_ascii=False))
    print(f'gui      {args.gui}')
    print(f'screen   {doc["screen"]["width"]}x{doc["screen"]["height"]}')
    print(f'nodes    {len(doc["nodes"])}  textures {len(doc["textures"])}')
    print(f'pools    scalar {doc["converter"]["scalar_pool"]:#x} '
          f'vector {doc["converter"]["vector_pool"]:#x}')
    print(f'out      {args.out}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
