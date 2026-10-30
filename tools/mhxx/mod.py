"""MHXX 3DS MOD mesh reader.

Header (little endian, 0x70 bytes):
  +00 'MOD\\0'
  +04 u16 version (0xE6 observed), +06 u16 joint_count,
  +08 u16 primitive_count, +0A u16 material_count
  +0C total_vertex_count, +10 total_index_count, +14 total_polygon_count,
  +18 vertex_buffer_size, +1C unknown, +20 unknown_count,
  +24 envelope_count
  +28 off_joints, +2C off_unknowns, +30 off_materials,
  +34 off_primitives, +38 off_vertex_buffer, +3C off_index_buffer

Primitive (48 bytes, verified against real 119.arc / em001_00.arc):
  +00 u16 flags, +02 u16 vertex_count,
  +04 u32 bits 12..23 material id,
  +08 u8,u8, +0A u8 vertex_size, +0B u8 vertex_type,
  +0C u32 vertex_start, +10 u32 vertex_buffer_offset,
  +14 u32 unknown, +18 u32 face_start, +1C u32 face_count,
  +20 u32 unknown, +24 u32 (mesh id), +28 u32, +2C u32

Vertex stride is primitive.vertex_size (28 in the samples): float32 x3 position,
4 unknown bytes, float32 u,v, 4 unknown bytes. Index buffer is u16 triangle
strips with 0xFFFF restart; indices are absolute and are rebased by
primitive.vertex_start.
"""
from __future__ import annotations

import struct
from dataclasses import dataclass, field

MAGIC = b'MOD\0'
HEADER = struct.Struct('<4s4H13I')
PRIMITIVE = struct.Struct('<HHIHBB9I')
MATERIAL_SIZE = 128


class ModError(Exception):
    pass


@dataclass
class Primitive:
    index: int
    flags: int
    vertex_count: int
    material_id: int
    vertex_size: int
    vertex_type: int
    vertex_start: int
    vertex_buffer_offset: int
    face_start: int
    face_count: int
    mesh_id: int
    positions: list[tuple[float, float, float]] = field(default_factory=list)
    uvs: list[tuple[float, float]] = field(default_factory=list)
    triangles: list[tuple[int, int, int]] = field(default_factory=list)


@dataclass
class Mod:
    version: int
    joint_count: int
    primitive_count: int
    material_count: int
    total_vertex_count: int
    total_index_count: int
    total_polygon_count: int
    vertex_buffer_size: int
    off_joints: int
    off_materials: int
    off_primitives: int
    off_vertex_buffer: int
    off_index_buffer: int
    materials: list[str]
    primitives: list[Primitive]
    data_size: int
    unknown: dict

    @property
    def vertex_count(self) -> int:
        return sum(p.vertex_count for p in self.primitives)

    @property
    def triangle_count(self) -> int:
        return sum(len(p.triangles) for p in self.primitives)

    def bounds(self) -> tuple[tuple[float, float, float], tuple[float, float, float]]:
        lo = [float('inf')] * 3
        hi = [float('-inf')] * 3
        for prim in self.primitives:
            for p in prim.positions:
                for i in range(3):
                    lo[i] = min(lo[i], p[i])
                    hi[i] = max(hi[i], p[i])
        if lo[0] == float('inf'):
            raise ModError('model has no vertices')
        return ((lo[0], lo[1], lo[2]), (hi[0], hi[1], hi[2]))


def _strip_triangles(raw: bytes, base: int, vertex_count: int) -> list[tuple[int, int, int]]:
    count = len(raw) // 2
    if count < 3:
        return []
    idx = struct.unpack_from(f'<{count}H', raw)
    pos = 0
    f1, f2 = idx[pos] - base, idx[pos + 1] - base
    pos += 2
    reverse = True
    tris = []
    while pos < count:
        f3 = idx[pos] - base
        pos += 1
        if idx[pos - 1] == 0xffff:
            if pos + 1 >= count:
                break
            f1, f2 = idx[pos] - base, idx[pos + 1] - base
            pos += 2
            reverse = True
            continue
        reverse = not reverse
        if reverse:
            tri = (f1, f3, f2)
        else:
            tri = (f1, f2, f3)
        if all(0 <= v < vertex_count for v in tri):
            tris.append(tri)
        f1, f2 = f2, f3
    return tris


def parse_mod(data: bytes, name: str = '') -> Mod:
    if len(data) < HEADER.size:
        raise ModError(f'{name}: short MOD header')
    fields = HEADER.unpack_from(data, 0)
    (magic, version, joint_count, primitive_count, material_count,
     total_v, total_i, total_p, vb_size, unknown0, unknown_count,
     envelope_count, off_joints, off_unknowns, off_materials,
     off_primitives, off_vb, off_ib) = fields
    if magic != MAGIC:
        raise ModError(f'{name}: bad MOD magic {magic!r}')
    if version not in (0xe6, 0xe5, 0xe3):
        raise ModError(f'{name}: unverified MOD version {version:#x}')
    for label, off in (('materials', off_materials), ('primitives', off_primitives),
                       ('vertex buffer', off_vb), ('index buffer', off_ib)):
        if off >= len(data):
            raise ModError(f'{name}: {label} offset {off:#x} beyond file')

    materials = []
    for i in range(material_count):
        start = off_materials + i * MATERIAL_SIZE
        if start + MATERIAL_SIZE > len(data):
            raise ModError(f'{name}: material {i} outside file')
        raw = data[start:start + MATERIAL_SIZE].split(b'\0', 1)[0]
        materials.append(raw.decode('ascii', 'replace'))

    primitives = []
    for i in range(primitive_count):
        start = off_primitives + i * PRIMITIVE.size
        if start + PRIMITIVE.size > len(data):
            raise ModError(f'{name}: primitive {i} outside file')
        (flags, vcount, mat_bits, _unk_h, vstride, vtype, vstart, vb_off,
         _unk0, fstart, fcount, _unk1, mesh_bits, _unk2, _unk3) = \
            PRIMITIVE.unpack_from(data, start)
        material_id = (mat_bits >> 12) & 0xfff
        if vstride < 24 or vstride > 128:
            raise ModError(f'{name}: primitive {i} unsupported stride {vstride}')
        base = off_vb + vstart * vstride + vb_off
        if base + vcount * vstride > len(data):
            raise ModError(f'{name}: primitive {i} vertex range outside file')
        positions = []
        uvs = []
        for j in range(vcount):
            vo = base + j * vstride
            px, py, pz = struct.unpack_from('<3f', data, vo)
            u, v = struct.unpack_from('<2f', data, vo + 16)
            positions.append((px, py, pz))
            uvs.append((u, v))
        ib = off_ib + fstart * 2
        raw_faces = data[ib:ib + fcount * 2 + 2]
        if len(raw_faces) < fcount * 2:
            raise ModError(f'{name}: primitive {i} index range outside file')
        tris = _strip_triangles(raw_faces, vstart, vcount)
        primitives.append(Primitive(
            i, flags, vcount, material_id, vstride, vtype, vstart, vb_off,
            fstart, fcount, mesh_bits & 0xffff, positions, uvs, tris))

    mod = Mod(version, joint_count, primitive_count, material_count, total_v,
              total_i, total_p, vb_size, off_joints, off_materials,
              off_primitives, off_vb, off_ib, materials, primitives, len(data),
              {'unknown0': unknown0, 'unknown_count': unknown_count,
               'envelope_count': envelope_count, 'off_unknowns': off_unknowns})
    # Cross-check the sum of primitive vertices against the header total.
    if mod.vertex_count != total_v:
        mod.unknown['vertex_count_mismatch'] = f'{mod.vertex_count} != {total_v}'
    return mod


def _main(argv: list[str]) -> int:
    import argparse
    from pathlib import Path
    ap = argparse.ArgumentParser(description='MHXX MOD mesh info')
    ap.add_argument('mod')
    args = ap.parse_args(argv)
    try:
        data = Path(args.mod).read_bytes()
        mod = parse_mod(data, args.mod)
    except (OSError, ModError) as exc:
        print(f'error: {exc}')
        return 1
    lo, hi = mod.bounds()
    print(f'{args.mod}: v{mod.version:#x} joints={mod.joint_count} '
          f'prims={mod.primitive_count} mats={mod.material_count}')
    print(f'  vertices={mod.vertex_count}/{mod.total_vertex_count} '
          f'triangles={mod.triangle_count} indices={mod.total_index_count} '
          f'polygons={mod.total_polygon_count}')
    print(f'  bounds min={tuple(round(v, 3) for v in lo)} '
          f'max={tuple(round(v, 3) for v in hi)}')
    for p in mod.primitives:
        print(f'  prim {p.index}: verts={p.vertex_count} stride={p.vertex_size} '
              f'type={p.vertex_type} mat={p.material_id} '
              f'tris={len(p.triangles)} face_start={p.face_start}')
    return 0


if __name__ == '__main__':
    raise SystemExit(_main(__import__('sys').argv[1:]))
