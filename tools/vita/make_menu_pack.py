"""Build an offline `MENU` pack (GXM-swizzled level0 textures + screen-space quads) from a
gui2json layout, so the on-device native GXM renderer can draw the original title menu by
reading one file.  Pure standard library + tools/mhxx/tex_gxm.py (import only, never modified).

Pack format (little endian, header 36 B):

    +0x00 char[4] 'MENU'
    +0x04 u32 version            = 1
    +0x08 u32 screen_w
    +0x0c u32 screen_h
    +0x10 u32 tex_count
    +0x14 u32 quad_count
    +0x18 u32 tex_table_off      = 36
    +0x1c u32 quad_table_off     = 36 + 20*tex_count
    +0x20 u32 coord_mode         = 0  (0 = absolute screen pixels, y down, top-left origin)

    texture entry, 20 B: u32 width, u32 height, u32 format(0=BC1,1=BC3,2=RGBA8),
                         u32 payload_bytes, u32 payload_off
    quad entry, 48 B:    f32 x, f32 y, f32 w, f32 h
                         f32 u0, f32 v0, f32 u1, f32 v1
                         u32 rgba (0xRRGGBBAA), u32 tex_index (0xFFFFFFFF = solid colour),
                         u32 flags (bit0 = visible), u32 reserved (0)
    tail:                each texture's GXM-swizzled level0 bytes, in texture-table order

The 48 B quad stride is what the spec fixes; the 13 named fields only sum to 44 B, so the
trailing u32 is an explicitly reserved 0 word (verify_pack.py asserts it is 0).

Run:  /root/MHGU-Vita/build/vita-aot-deps/python-v1/bin/python3 -B make_pack.py
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import struct
from collections import Counter, OrderedDict
from pathlib import Path

# The tool lives in a Git-tracked directory and derives every path from its own location, so
# it survives `build/` being deleted wholesale (AGENTS.md §3, user decision 2026-11-19).
# tools/vita/make_menu_pack.py -> parents[1] = tools, parents[2] = repo root.
_HERE = Path(__file__).resolve()
ROOT = _HERE.parents[2]
TOOLS = ROOT / 'tools' / 'mhxx'


def _load_sibling(name: str):
    """Load a tools/mhxx converter module by explicit file location.

    Deliberately not sys.path.insert + a bare import: the dependency is then statically
    visible to readers and checkers, the tool never mutates global interpreter state, and a
    missing sibling is refused by name instead of surfacing as an ImportError traceback.
    """
    path = TOOLS / (name + '.py')
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f'{path}: cannot load the {name} converter module')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


tex_blocklinear = _load_sibling('tex_blocklinear')
tex_gxm = _load_sibling('tex_gxm')

ROMFS = ROOT / 'references/repacks/switch_pack/updated/romfs/nativeNX'
# Outputs are disposable and stay under build/; only the tool itself is fixed in Git.
OUT_DIR = ROOT / 'build' / 'menu-pack-v1'

MAGIC = b'MENU'
VERSION = 1
HEADER_BYTES = 36
COORD_MODE_ABSOLUTE = 0
TEX_ENTRY_BYTES = 20
QUAD_ENTRY_BYTES = 48
NO_TEXTURE = 0xFFFFFFFF
FLAG_VISIBLE = 1
# The three GUI classes whose attribute table declares a Size entry.  Node classes are identified
# by CRC id (tools/mhxx/gui2json.py names them; verified 6/6 on menu.gui and 3/3 on title_flow, and
# each class's attr_count is a single constant value: Root 0, Null 15, TextureSet 17, Polygon 18,
# Texture 22, Message 33).  cGUIObjRoot / cGUIObjNull / cGUIObjTextureSet have no Size attribute at
# all, so they are skipped because of their class, and that is what the skip reason now reports.
GUI_CLASSES_WITH_SIZE = frozenset({'cGUIObjTexture', 'cGUIObjMessage', 'cGUIObjPolygon'})

FORMAT_ID = {0: 'BC1', 1: 'BC3', 2: 'RGBA8'}
FORMAT_CODE = {v: k for k, v in FORMAT_ID.items()}
# docs/textures.md section 3: +0x0C bits8..15
TEX_FMT_NAME = {0x13: 'BC1', 0x17: 'BC3', 0x07: 'RGBA8'}


class PackError(Exception):
    """Anything that makes the pack unrepresentable: never guessed, never silently dropped."""


def one_bit(value: int, lo: int, hi: int) -> int | None:
    """log2 of the single set bit of `value` inside [lo,hi], else None."""
    bits = [b for b in range(lo, hi + 1) if value & (1 << b)]
    if len(bits) != 1:
        return None
    return bits[0] - lo


def read_tex_level0(path: Path) -> dict:
    """TEX header -> (width, height, format, level0 tight bytes). Every identity must close."""
    data = path.read_bytes()
    if len(data) < 24 or data[:4] != b'TEX\x00':
        raise PackError(f'{path}: not a TEX file (magic {data[:4]!r})')
    w08, w0c, payload = struct.unpack_from('<III', data, 8)
    n = w08 & 0x1F
    fmt_id = (w0c >> 8) & 0xFF
    lw, lh = one_bit(w08, 6, 18), one_bit(w08, 19, 31)
    if n < 1 or lw is None or lh is None:
        raise PackError(f'{path}: header bits are not single-set (w08={w08:#010x}, mips={n})')
    width, height = 1 << lw, 1 << lh
    fmt = TEX_FMT_NAME.get(fmt_id)
    if fmt is None:
        raise PackError(f'{path}: format id {fmt_id:#04x} is not BC1/BC3/RGBA8')
    header = 20 + 4 * n
    if payload != len(data) - header:
        raise PackError(f'{path}: payload field {payload} != file-{header} '
                        f'({len(data) - header})')
    offs = [struct.unpack_from('<I', data, 20 + 4 * i)[0] for i in range(n)]
    level0 = (offs[1] if n > 1 else payload) - offs[0]
    if offs[0] != 0:
        raise PackError(f'{path}: level0 does not start at 0 (off={offs[0]})')
    bw, bh, block = tex_gxm.block_grid(width, height, fmt)
    tight = bw * bh * block
    if level0 != tight:
        raise PackError(f'{path}: level0 is {level0} B but the tight {fmt} level0 for '
                        f'{width}x{height} is {tight} B')
    body = data[header:header + level0]
    # v237: the stored level 0 is Tegra BLOCK-LINEAR, not row-major.  The device-accepted
    # path (tools/mhxx/vita_assets.py -> ubc_pack.parse_tex, ubc_pack.py:561) linearizes it
    # FIRST with tex_blocklinear.linearize_level and only then GXM-swizzles the row-major
    # blocks; TexInfo.level0 is documented there as "tight row-major BC blocks".  This
    # converter fed the RAW block-linear bytes straight into swizzle_level, so the payload
    # was permuted TWICE: the BC blocks decoded to the right colours but landed in bands --
    # the striped menu with correct colours seen on the device.
    # The old round-trip check could not catch this: unswizzle(swizzle(x)) == x only proves
    # the swizzle is a bijection on whatever it was given, never that x was row-major.  The
    # invariant was wrong, which is why verify_pack stayed green while the screen was wrong.
    try:
        row_major = tex_blocklinear.linearize_level(body, width, height, fmt)
    except tex_blocklinear.TexLayoutError as exc:
        raise PackError(f'{path}: block-linear level0 refused: {exc}') from exc
    if len(row_major) != tight:
        raise PackError(f'{path}: linearized level0 is {len(row_major)} B, expected {tight}')
    return {
        'width': width, 'height': height, 'format': fmt, 'format_id': fmt_id,
        'mips': n, 'file_bytes': len(data), 'header_bytes': header,
        'level0_bytes': level0, 'tight_bytes': tight,
        'level0': row_major, 'level0_raw': body,
        'linearize_changed_bytes': row_major != body,
        'raw_sha256': hashlib.sha256(body).hexdigest(),
        'row_major_sha256': hashlib.sha256(row_major).hexdigest(),
    }


def round_u8(value: float, what: str, node) -> int:
    if value is None:
        raise PackError(f'node {node["index"]} {node["name"]}: {what} is None')
    try:
        ivalue = int(round(float(value)))
    except (TypeError, ValueError) as exc:
        raise PackError(f'node {node["index"]} {node["name"]}: {what}={value!r} '
                        f'is not a number') from exc
    if not 0 <= ivalue <= 255:
        raise PackError(f'node {node["index"]} {node["name"]}: {what}={value} is outside 0..255')
    return ivalue


def build(gui_json: Path, out_pack: Path, out_summary: Path,
          only_root: str | None = None, textured_only: bool = False) -> dict:
    # Fail closed on a missing or malformed layout: this tool is a build step, so an
    # unreadable input must be refused by name, not escaped as a raw traceback.
    try:
        raw = gui_json.read_text()
    except OSError as exc:
        raise PackError(f'{gui_json}: cannot read the layout JSON: {exc}') from exc
    try:
        doc = json.loads(raw)
    except ValueError as exc:
        raise PackError(f'{gui_json}: not valid JSON: {exc}') from exc
    if not isinstance(doc, dict) or 'screen' not in doc or 'nodes' not in doc:
        raise PackError(f'{gui_json}: layout JSON has no screen/nodes members')
    try:
        screen_w = int(doc['screen']['width'])
        screen_h = int(doc['screen']['height'])
    except (KeyError, TypeError, ValueError) as exc:
        raise PackError(f'{gui_json}: screen width/height are not integers: {exc}') from exc
    nodes = sorted(doc['nodes'], key=lambda n: n['index'])
    # v231: the GUI's pos_x/pos_y are PARENT-RELATIVE, not screen pixels.  The device proved
    # it: with the raw values every one of the 32 menu quads landed at (0,0) or (-3,-2), so
    # the whole menu piled into the top-left corner and the screen looked black even though
    # all 32 draws succeeded and the frame buffer latched.  The forest carries the real
    # screen positions on the upper nodes (e.g. Tex_icon at 1091,676) and small offsets on
    # their children (Pol_down at 1,0 under Null at 1160,687), so the absolute position is
    # the sum along the parent chain.
    nodes_by_index = {n['index']: n for n in nodes}

    # --only-root: emit ONE original screen.  The GUI forest's root nodes ARE the screens
    # (title_flow.gui: attention_bg / caution_bg / capcom_logo / caution2_bg, each with a
    # Polygon backdrop plus its textured quad).  A single pack sorted by global priority
    # interleaves them -- capcom_logo's texture has Priority 2 while every other quad has 0,
    # so the sort separates each screen's backdrop from its own texture.  Splitting by root
    # keeps every screen intact and lets it be shown through the one device-proven full-show
    # renderer instead of the never-accepted stage-window path.
    if only_root is not None:
        def _root_name(idx):
            n = nodes_by_index[idx]
            guard = 0
            while n.get('parent') is not None:
                if n['parent'] not in nodes_by_index:
                    raise PackError(f'node {idx}: parent {n["parent"]} is not in the forest')
                if guard > 256:
                    raise PackError(f'node {idx}: parent chain does not terminate')
                guard += 1
                n = nodes_by_index[n['parent']]
            return n['name']
        kept = [n for n in nodes if _root_name(n['index']) == only_root]
        if not kept:
            raise PackError(f'{gui_json}: no node belongs to root {only_root!r}')
        nodes = kept
        nodes_by_index = {n['index']: n for n in nodes}

    def absolute_pos(node):
        lay = node.get('layout') or {}
        ax = float(lay.get('pos_x') or 0.0)
        ay = float(lay.get('pos_y') or 0.0)
        p = node.get('parent')
        guard = 0
        while p is not None:
            if p not in nodes_by_index:
                raise PackError(f'node {node["index"]} {node["name"]}: parent {p} is not in the forest')
            if guard > 256:
                raise PackError(f'node {node["index"]} {node["name"]}: parent chain does not terminate')
            guard += 1
            pn = nodes_by_index[p]
            pl = pn.get('layout') or {}
            ax += float(pl.get('pos_x') or 0.0)
            ay += float(pl.get('pos_y') or 0.0)
            p = pn.get('parent')
        return ax, ay
    descriptors = OrderedDict((d['id'], d) for d in doc['textures'])

    skipped: list[dict] = []
    skip_reason: Counter = Counter()
    quads: list[dict] = []
    tex_order: list[str] = []            # resource path, first-use order
    tex_by_res: dict[str, dict] = {}

    for node in nodes:
        layout = node.get('layout') or {}
        if not layout:
            # cGUIObjRoot nodes carry zero attributes (21/21 on menu.gui, 4/4 on title_flow), so an
            # empty layout is what the class means, not a conversion failure.
            rname = node.get('class_name') or f'class_id_{node.get("class_hash")}'
            reason = f'class_carries_no_attributes:{rname}'
            skipped.append({'index': node['index'], 'name': node['name'], 'reason': reason})
            skip_reason[reason] += 1
            continue
        cname = node.get('class_name')
        if cname is None:
            raise PackError(f'node {node["index"]} {node["name"]}: class id {node["class_hash"]} '
                            'is not a named GUI class; re-run tools/mhxx/gui2json.py, which names '
                            'classes by CRC (docs/formats/switch-arc-tex-mod-gui.md section 13)')
        size = layout.get('size')
        if not size or float(size[0]) <= 0.0 or float(size[1]) <= 0.0:
            # The criterion is the CLASS, not the node.  A node's class id is a CRC of the class name
            # (verified 6/6 on menu.gui), and only cGUIObjTexture / cGUIObjMessage / cGUIObjPolygon
            # declare a Size attribute in their attribute table at all: cGUIObjRoot, cGUIObjNull and
            # cGUIObjTextureSet carry no Size entry, so a missing size on those is a property of the
            # class, not a data gap the converter should fill.  The old reason 'size_unresolved'
            # blamed the data and hid that distinction; and a class that DOES declare Size must have
            # one on every node (menu.gui is 32/32), so its absence is now a hard failure.
            if cname in GUI_CLASSES_WITH_SIZE:
                raise PackError(f'node {node["index"]} {node["name"]}: class {cname} declares Size, '
                                'but this node carries none')
            reason = f'class_has_no_size_attribute:{cname}'
            skipped.append({'index': node['index'], 'name': node['name'], 'reason': reason})
            skip_reason[reason] += 1
            continue
        tex_id = layout.get('texture_id')
        color = layout.get('color')
        alpha = None if color is None else round_u8(color[3], 'color.a', node)
        if (tex_id is None or tex_id == NO_TEXTURE) and not (alpha or 0) > 0:
            skipped.append({'index': node['index'], 'name': node['name'],
                            'reason': 'no_texture_and_zero_alpha'})
            skip_reason['no_texture_and_zero_alpha'] += 1
            continue

        pos_x = layout.get('pos_x')
        pos_y = layout.get('pos_y')
        if pos_x is None or pos_y is None:
            raise PackError(f'node {node["index"]} {node["name"]}: size but no position')
        abs_x, abs_y = absolute_pos(node)   # v231: parent offsets accumulated

        rgba = (255, 255, 255, 255) if color is None else tuple(
            round_u8(c, f'color[{i}]', node) for i, c in enumerate(color[:4]))
        rgba_u32 = (rgba[0] << 24) | (rgba[1] << 16) | (rgba[2] << 8) | rgba[3]

        tex_index = NO_TEXTURE
        uv = (0.0, 0.0, 1.0, 1.0)      # identity UV for solid-colour quads (documented decision)
        if tex_id is not None and tex_id != NO_TEXTURE:
            desc = descriptors.get(tex_id)
            if desc is None:
                raise PackError(f'node {node["index"]} {node["name"]}: texture id {tex_id} '
                                f'has no descriptor')
            res = desc['file']['resource']
            if not desc['file']['exists']:
                raise PackError(f'node {node["index"]} {node["name"]}: {res} is missing on disk')
            if res not in tex_by_res:
                tex_order.append(res)
                tex_by_res[res] = {'descriptor': desc}
            entry = tex_by_res[res]
            tw, th = int(desc['file']['width']), int(desc['file']['height'])
            lsize = layout.get('texture_size')
            lfmt = layout.get('texture_format')
            if lsize is not None and [int(lsize[0]), int(lsize[1])] != [tw, th]:
                raise PackError(f'node {node["index"]} {node["name"]}: layout texture_size '
                                f'{list(lsize)} != descriptor {tw}x{th} for {res}')
            if lfmt is not None and lfmt != desc['file']['format']:
                raise PackError(f'node {node["index"]} {node["name"]}: layout texture_format '
                                f'{lfmt} != descriptor {desc["file"]["format"]} for {res}')
            rect = layout.get('texture_rect')
            if rect is None:
                entry.setdefault('rect_defaulted', []).append(node['index'])
                rect = [0.0, 0.0, float(tw), float(th)]
            u0, v0, u1, v1 = (float(rect[0]) / tw, float(rect[1]) / th,
                              float(rect[2]) / tw, float(rect[3]) / th)
            if not all(0.0 <= u <= 1.0 for u in (u0, v0, u1, v1)):
                raise PackError(f'node {node["index"]} {node["name"]}: texture_rect {rect} '
                                f'is outside {tw}x{th}')
            tex_index = tex_order.index(res)      # resolved after the table is frozen below
            uv = (u0, v0, u1, v1)

        quads.append({
            'index': node['index'], 'name': node['name'],
            'priority': int(layout.get('priority') or 0),
            'x': abs_x, 'y': abs_y,
            'x_local': float(pos_x), 'y_local': float(pos_y),
            'w': float(size[0]), 'h': float(size[1]),
            'uv': uv, 'rgba': rgba, 'rgba_u32': rgba_u32,
            'resource': None if tex_index == NO_TEXTURE else tex_order[tex_index],
            'tex_index': tex_index,
        })

    # --- texture table: dedupe by resource path, swizzle only level0 -----------------
    tex_table: list[dict] = []
    for res in tex_order:
        desc = tex_by_res[res]['descriptor']
        path = ROMFS / res
        info = read_tex_level0(path)
        want_w, want_h = int(desc['file']['width']), int(desc['file']['height'])
        if (info['width'], info['height']) != (want_w, want_h):
            raise PackError(f'{res}: TEX header says {info["width"]}x{info["height"]}, the '
                            f'descriptor says {want_w}x{want_h}')
        if info['format'] != desc['file']['format']:
            raise PackError(f'{res}: TEX header says {info["format"]}, the descriptor says '
                            f'{desc["file"]["format"]}')
        swizzled = tex_gxm.swizzle_level(info['level0'], info['width'], info['height'],
                                         info['format'])
        if len(swizzled) != info['tight_bytes']:
            raise PackError(f'{res}: swizzled length {len(swizzled)} != tight '
                            f'{info["tight_bytes"]}')
        restored = tex_gxm.unswizzle_level(swizzled, info['width'], info['height'],
                                           info['format'])
        if restored != info['level0']:
            raise PackError(f'{res}: swizzle round-trip changed block bytes')
        tex_table.append({
            'resource': res, 'path': str(path), 'id': desc['id'], 'format': info['format'],
            'format_code': FORMAT_CODE[info['format']], 'format_id': info['format_id'],
            'width': info['width'], 'height': info['height'],
            'payload_bytes': len(swizzled), 'swizzled': swizzled,
            'source_file_bytes': info['file_bytes'], 'mips': info['mips'],
            'layout_profile': tex_gxm.layout_profile(info['width'], info['height'],
                                                     info['format']),
            'sha256': hashlib.sha256(swizzled).hexdigest(),
            # v237 provenance: the three stages are now separately identifiable, so a future
            # round can prove which permutation a payload went through instead of trusting
            # a bijection check.
            'source_layout': 'tegra-block-linear',
            'pipeline': 'linearize_level -> swizzle_level (as the accepted vita_assets path)',
            'raw_sha256': info['raw_sha256'],
            'row_major_sha256': info['row_major_sha256'],
            'linearize_changed_bytes': info['linearize_changed_bytes'],
        })

    # --- v235: drop the all-solid groups (other screens' dialogs and templates) ------
    # The ten root groups are the ORIGINAL's different screens and overlays: logo_bg carries
    # the title image (HD_title01), board the title text (HD_title00), style the menu icons,
    # up_bg the bottom bar -- while attention / attention_bg are the warning dialog, ctpl_A /
    # ctpl_B are control templates, board_style and logo_ver are auxiliary strips.  `Visible`
    # is a runtime reference with no static default, so drawing every group overlays them all,
    # and the opaque solid rectangles (attention_bg is 400x240 pure white, attention 560x300
    # opaque grey) land on top of the title art.  That is the scrambled composition.
    # COMPOSITION DECISION, recorded as such: a root group in which NO quad references a
    # texture is a solid-colour dialog/template, not title-screen content, and is dropped.
    # Texture presence is the evidence; no group name is hard-coded.
    def root_of(idx):
        n = nodes_by_index[idx]
        while n.get('parent') is not None:
            n = nodes_by_index[n['parent']]
        return n

    tex_by_root: dict = {}
    for q in quads:
        r = root_of(q['index'])['index']
        tex_by_root[r] = tex_by_root.get(r, False) or (q['tex_index'] != NO_TEXTURE)
    dropped_groups = []
    kept_quads = []
    for q in quads:
        r = root_of(q['index'])['index']
        if tex_by_root[r]:
            kept_quads.append(q)
        else:
            dropped_groups.append({'root': nodes_by_index[r]['name'], 'root_index': r,
                                   'quad_name': q['name'], 'node_index': q['index'],
                                   'reason': 'all-solid group: dialog/template, not title content'})
    quads = kept_quads

    # DIAGNOSTIC, not a layout decision: drop every untextured quad.  On the device each boot
    # screen refuses BOTH of its quads (0 ok, 2 refused) while the menu draws 25/25, and the
    # one structural difference left is that a boot screen's first quad is a FULL-SCREEN solid
    # black Polygon whereas every solid quad the menu draws successfully is small.  Emitting
    # only the textured quad separates "the full-screen solid quad is refused and poisons the
    # scene" from "the textured quad is refused on its own".  The black backdrop is visually
    # redundant with the dark clear colour, so nothing is lost by omitting it in this probe.
    dropped_solid = []
    if textured_only:
        keep = []
        for q in quads:
            if q['tex_index'] == NO_TEXTURE:
                dropped_solid.append({'quad_name': q['name'], 'node_index': q['index'],
                                      'reason': 'textured-only probe: untextured quad omitted'})
            else:
                keep.append(q)
        quads = keep

    # --- v234: place the positionless root groups -----------------------------------
    # The root containers (up_bg, attention_bg, attention, style) carry NO attributes at all
    # -- no position, no size, no anchor -- so the static file does not say where each group
    # sits on the screen; the original places them at runtime.  With every group left at the
    # origin the whole menu piled into the top-left corner, which is the wrong-composition
    # the device showed.
    # The data separates two kinds of group cleanly:
    #   * up_bg's children are authored at (1091,676) etc. -- already screen coordinates;
    #   * attention / attention_bg / style children are authored AROUND THE ORIGIN
    #     ((0,0), (-3,-2)) -- local coordinates that need a placement.
    # LAYOUT CONVENTION, not a recovered fact: a positionless root group whose content bbox
    # starts at or before the origin is centred on the screen, translating the group as a
    # whole so its internal spacing (the 92 px item pitch, the dialog's own offsets) is
    # preserved exactly.  Groups already placed in screen coordinates are left untouched.
    # Every translation is recorded in the summary.
    # screen_w / screen_h are the ints already read above; float arithmetic below is fine.
    by_root: dict = {}
    for q in quads:
        by_root.setdefault(root_of(q['index'])['index'], []).append(q)
    group_placements = []
    for ridx, members in by_root.items():
        rnode = nodes_by_index[ridx]
        rlay = rnode.get('layout') or {}
        if rlay.get('pos_x') is not None or rlay.get('pos_y') is not None:
            continue                      # the root itself is placed: nothing to decide
        min_x = min(q['x'] for q in members)
        min_y = min(q['y'] for q in members)
        max_x = max(q['x'] + q['w'] for q in members)
        max_y = max(q['y'] + q['h'] for q in members)
        if min_x > 0.0 or min_y > 0.0:
            group_placements.append({'root': rnode['name'], 'root_index': ridx,
                                     'action': 'kept (already screen-placed)',
                                     'bbox': [min_x, min_y, max_x, max_y]})
            continue
        dx = (screen_w - (max_x - min_x)) / 2.0 - min_x
        dy = (screen_h - (max_y - min_y)) / 2.0 - min_y
        for q in members:
            q['x'] += dx
            q['y'] += dy
        group_placements.append({'root': rnode['name'], 'root_index': ridx,
                                 'action': 'centred (origin-authored local group)',
                                 'bbox_before': [min_x, min_y, max_x, max_y],
                                 'translate': [dx, dy], 'quads': len(members)})

    # --- depth order: priority asc, then node index asc (later draws on top) ----------
    quads.sort(key=lambda q: (q['priority'], q['index']))

    # --- layout of the tables --------------------------------------------------------
    tex_table_off = HEADER_BYTES
    quad_table_off = tex_table_off + TEX_ENTRY_BYTES * len(tex_table)
    payload_off = quad_table_off + QUAD_ENTRY_BYTES * len(quads)
    payload_off = (payload_off + 15) & ~15          # 16 B align (superset of the required 4)
    for entry in tex_table:
        entry['payload_off'] = payload_off
        payload_off += entry['payload_bytes']
        payload_off = (payload_off + 15) & ~15

    head = struct.pack('<4sIIIIIIII', MAGIC, VERSION, screen_w, screen_h, len(tex_table),
                       len(quads), tex_table_off, quad_table_off, COORD_MODE_ABSOLUTE)
    assert len(head) == HEADER_BYTES, len(head)
    body = bytearray(head)
    for entry in tex_table:
        body += struct.pack('<IIIII', entry['width'], entry['height'], entry['format_code'],
                            entry['payload_bytes'], entry['payload_off'])
    assert len(body) == quad_table_off, (len(body), quad_table_off)
    for q in quads:
        u0, v0, u1, v1 = q['uv']
        body += struct.pack('<ffffffff', q['x'], q['y'], q['w'], q['h'], u0, v0, u1, v1)
        body += struct.pack('<IIII', q['rgba_u32'], q['tex_index'], FLAG_VISIBLE, 0)
    assert len(body) == quad_table_off + QUAD_ENTRY_BYTES * len(quads), len(body)
    for entry in tex_table:
        if len(body) < entry['payload_off']:
            body += bytes(entry['payload_off'] - len(body))     # alignment padding
        assert len(body) == entry['payload_off'], (len(body), entry['payload_off'])
        body += entry['swizzled']
    if len(body) < payload_off:
        body += bytes(payload_off - len(body))

    out_pack.parent.mkdir(parents=True, exist_ok=True)
    out_pack.write_bytes(bytes(body))
    digest = hashlib.sha256(bytes(body)).hexdigest()

    summary = {
        'pack': {'path': str(out_pack), 'bytes': len(body), 'sha256': digest},
        'source': {'gui_json': str(gui_json), 'gui': doc.get('source'),
                   'layout_converter': (doc.get('converter') or {}).get('script')
                   if isinstance(doc.get('converter'), dict) else doc.get('converter'),
                   'texture_root': str(ROMFS)},
        'screen': {'width': screen_w, 'height': screen_h},
        'coord_mode': 0, 'coord_mode_name': 'absolute',
        'version': VERSION, 'header_bytes': HEADER_BYTES,
        'tex_table_off': tex_table_off, 'quad_table_off': quad_table_off,
        'quad_entry_bytes': QUAD_ENTRY_BYTES,
        'tex_count': len(tex_table), 'quad_count': len(quads),
        'textures': [{k: v for k, v in entry.items() if k != 'swizzled'} for entry in tex_table],
        'nodes_total': len(nodes),
        'quads_from_nodes': len(quads),
        'skipped_count': len(skipped),
        'skipped_by_reason': dict(skip_reason),
        'skipped_nodes': skipped,
        'quad_order': 'priority asc, then node index asc (later entries draw on top)',
        'dropped_all_solid_groups': dropped_groups,
        'group_content_rule': ('COMPOSITION DECISION: a root group with no textured quad is a '
                               'solid-colour dialog/template (attention, ctpl_*, ...) and is '
                               'dropped; Visible is a runtime reference with no static default'),
        'group_placements': group_placements,
        'group_rule': ('LAYOUT CONVENTION: root containers carry no attributes, so the static '
                       'file does not place them. A positionless root whose content bbox starts '
                       'at/before the origin is centred as a whole (internal spacing preserved); '
                       'groups already in screen coordinates are untouched'),
        'quad_nodes': [{'quad_index': i, 'node_index': q['index'], 'name': q['name'],
                        'priority': q['priority'], 'tex_index': q['tex_index'],
                        'resource': q['resource']} for i, q in enumerate(quads)],
        'visibility': ('visibility NOT determined: Visible is a reference, not a boolean '
                       '(visible_ref), so flags bit0 = 1 on every quad -- all quads marked '
                       'visible'),
        'decisions': [
            'coordinate mode is absolute (coord_mode=0): v231 accumulates the parent chain, '
            'so x/y are true screen pixels (the raw pos_x/pos_y are parent-relative and are '
            'kept as x_local/y_local for provenance)',
            'quad stride is 48 B per the spec; the 13 named fields total 44 B, so the last '
            'u32 of each entry is reserved and always 0',
            'solid-colour quads (tex_index=0xFFFFFFFF) get identity UV (0,0,1,1)',
            'only level0 is stored per texture: the whole mip chain is not written',
            'textures are deduped by descriptor resource_path; payload offsets are 16 B '
            'aligned (superset of the required 4 B)',
        ],
    }
    out_summary.parent.mkdir(parents=True, exist_ok=True)
    out_summary.write_text(json.dumps(summary, indent=2, sort_keys=False) + '\n')
    return summary


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--gui-json', type=Path,
                    default=ROOT / 'build/gui-layout-v1/json/menu.gui.json')
    ap.add_argument('--out', type=Path, default=OUT_DIR / 'title_menu.menupack')
    ap.add_argument('--summary', type=Path, default=OUT_DIR / 'summary.json')
    ap.add_argument('--textured-only', action='store_true',
                    help='diagnostic: omit untextured quads (isolates the full-screen solid quad)')
    ap.add_argument('--only-root', default=None,
                    help='emit only the screen whose GUI root node has this name')
    # parse_args(None) reads the process arguments itself, so this module never has to
    # name sys.argv.
    args = ap.parse_args(argv)

    try:
        summary = build(args.gui_json, args.out, args.summary, args.only_root,
                        args.textured_only)
    except PackError as exc:
        # SystemExit with a string prints it to stderr and exits 1 -- the same observable
        # behaviour as printing to sys.stderr and returning 1, without naming sys.
        raise SystemExit(f'PACK REFUSED: {exc}') from exc
    print(f'pack     {summary["pack"]["path"]}')
    print(f'bytes    {summary["pack"]["bytes"]}')
    print(f'sha256   {summary["pack"]["sha256"]}')
    print(f'screen   {summary["screen"]["width"]}x{summary["screen"]["height"]} '
          f'(coord_mode absolute)')
    print(f'textures {summary["tex_count"]}  quads {summary["quad_count"]}  '
          f'skipped {summary["skipped_count"]} {summary["skipped_by_reason"]}')
    for entry in summary['textures']:
        print(f'  tex[{entry["resource"].split("/")[-1]}] {entry["width"]}x{entry["height"]} '
              f'{entry["format"]} {entry["payload_bytes"]} B @ {entry["payload_off"]}')
    print(f'summary  {args.summary}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
