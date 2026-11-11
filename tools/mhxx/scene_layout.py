#!/usr/bin/env python3
"""SDL placement records: the stage chunk transforms the packer was missing.

An MHGU stage chunk's placement is not in its MOD.  It is in an SDL\\0 member of the same
arc, and the layout below is the one proved on stage/m24d/a01.arc (the a00/c00/c01/sky
members and the a01 record set):

  +0x00  'SDL\\0'
  +0x06  u16 record count
  +0x14  u32 string-table base
  +0x18  records, 32 bytes each:
           +0x00 u32 type       (0x00000002 = a model reference node)
           +0x04 u32 parent     (0 = root, otherwise the record index of the group)
           +0x08 u32 name offset, relative to the string-table base
           +0x0C u32 name hash
           +0x10 u32 0
           +0x14 u32 0
           +0x18 u32 value/header start
           +0x1C u32 value/header end, where the payload starts
  payload at record.ve: mPos/mAngle/mScale are three little-endian f32 values.

A model reference is a type-2 record whose name is the MOD member's leaf (for example
`m24a01d-c00`).  Its transform records are children of that record (`parent` equals the
model record's index): c00's mPos is record 12 under model record 1, c01's is record 27
under model record 16, and a00's mPos/mAngle are records 4/5 under its model record 1.
That is the rule this module implements -- it does not search by name order and it does not
hard-code a position.

Only the proved transforms are decoded: an mPos vector, a MANDATORY zero mAngle and a
MANDATORY identity mScale (absent means zero/identity).  A non-zero angle, a non-1 scale or
a malformed/non-finite vector is refused: an unknown non-identity transform must not be
silently treated as identity.  A MOD with no model record is drawn in its raw world
coordinates (the main terrain and the sky member are proved to be in that space).

`camera_check_pos()` reads mCameraCheckPos (a01 record 6, value (2280, 0, 1600)); it is a
placement probe for the actor, not a region boundary.
"""
from __future__ import annotations

import math
import struct

MAGIC = b'SDL\0'
COUNT_OFFSET = 6
STRING_BASE_OFFSET = 20
RECORD_BASE = 24
RECORD_BYTES = 32
MODEL_RECORD_TYPE = 0x00000002
VEC3_BYTES = 12
KNOWN_TRANSFORM_FIELDS = ('mPos', 'mAngle', 'mScale', 'mPos3', 'mRot', 'mScale3')


class SceneLayoutError(Exception):
    """Malformed SDL, ambiguous model reference, or an unsupported transform."""


class SdlRecord:
    __slots__ = ('index', 'name', 'name_hash', 'name_offset', 'offset', 'parent', 'type',
                 've', 'vs')

    def __init__(self, index, type_hash, parent, name_offset, name_hash, vs, ve, name):
        self.index = index
        self.type = type_hash
        self.parent = parent
        self.name_offset = name_offset
        self.name_hash = name_hash
        self.vs = vs
        self.ve = ve
        self.name = name
        self.offset = RECORD_BASE + index * RECORD_BYTES

    def record(self) -> dict:
        return {'index': self.index, 'type': f'{self.type:#010x}', 'parent': self.parent,
                'name': self.name, 'name_hash': f'{self.name_hash:#010x}',
                'record_offset': self.offset, 'vs': self.vs, 've': self.ve}


class Sdl:
    __slots__ = ('count', 'member', 'records', 'size', 'string_base')

    def __init__(self, member, size, count, string_base, records):
        self.member = member
        self.size = size
        self.count = count
        self.string_base = string_base
        self.records = records

    def model_records(self, leaf: str) -> list[SdlRecord]:
        return [rec for rec in self.records
                if rec.type == MODEL_RECORD_TYPE and rec.name == leaf]


def parse_sdl(data: bytes, member: str) -> Sdl:
    if len(data) < RECORD_BASE or data[:4] != MAGIC:
        raise SceneLayoutError(f'{member}: not an SDL\\0 member ({len(data)} B)')
    count = struct.unpack_from('<H', data, COUNT_OFFSET)[0]
    string_base = struct.unpack_from('<I', data, STRING_BASE_OFFSET)[0]
    if count == 0 or count > 4096:
        raise SceneLayoutError(f'{member}: record count {count} is implausible')
    end = RECORD_BASE + count * RECORD_BYTES
    if end > len(data):
        raise SceneLayoutError(f'{member}: {count} records end at {end:#x}, '
                               f'member is {len(data)} B')
    if string_base >= len(data):
        raise SceneLayoutError(f'{member}: string base {string_base:#x} is past the member')
    records = []
    for index in range(count):
        type_hash, parent, name_offset, name_hash, _z0, _z1, vs, ve = \
            struct.unpack_from('<8I', data, RECORD_BASE + index * RECORD_BYTES)
        start = string_base + name_offset
        if start >= len(data):
            raise SceneLayoutError(f'{member}: record {index} name offset '
                                   f'{name_offset:#x} is past the member')
        stop = data.find(b'\0', start)
        if stop < 0:
            raise SceneLayoutError(f'{member}: record {index} name is not NUL terminated')
        name = data[start:stop].decode('ascii', 'replace')
        if ve and ve + VEC3_BYTES > len(data) and ve not in (0,):
            # only vector records need ve inside the member; an absent payload has ve == 0
            raise SceneLayoutError(f'{member}: record {index} payload at {ve:#x} is past '
                                   f'the member')
        records.append(SdlRecord(index, type_hash, parent, name_offset, name_hash, vs, ve,
                                 name))
    return Sdl(member, len(data), count, string_base, records)


def _vec3(data: bytes, rec: SdlRecord, sdl: Sdl, what: str) -> tuple[float, float, float]:
    if rec.ve == 0 or rec.ve + VEC3_BYTES > len(data):
        raise SceneLayoutError(f'{sdl.member}: {rec.name} at record {rec.index} has no '
                               f'3-float payload at ve={rec.ve:#x}')
    values = struct.unpack_from('<3f', data, rec.ve)
    if not all(math.isfinite(v) for v in values):
        raise SceneLayoutError(f'{sdl.member}: {rec.name} at record {rec.index} is not '
                               f'finite: {values}')
    return values


def _children(records: list[SdlRecord], parent: int, field: str) -> list[SdlRecord]:
    return [rec for rec in records if rec.parent == parent and rec.name == field]


def _one(records: list[SdlRecord], parent: int, field: str, sdl: Sdl) -> SdlRecord | None:
    found = _children(records, parent, field)
    if len(found) > 1:
        raise SceneLayoutError(f'{sdl.member}: model record {parent} has {len(found)} '
                               f'{field} records; refusing an ambiguous transform')
    return found[0] if found else None


def placement(data: bytes, sdl: Sdl, model: SdlRecord) -> dict:
    """The proved transform of one model reference, or a refusal."""
    pos_rec = _one(sdl.records, model.index, 'mPos', sdl)
    angle_rec = _one(sdl.records, model.index, 'mAngle', sdl)
    scale_rec = _one(sdl.records, model.index, 'mScale', sdl)
    pos = (0.0, 0.0, 0.0)
    angle = (0.0, 0.0, 0.0)
    scale = (1.0, 1.0, 1.0)
    if pos_rec is not None:
        pos = _vec3(data, pos_rec, sdl, 'mPos')
    if angle_rec is not None:
        angle = _vec3(data, angle_rec, sdl, 'mAngle')
        if any(v != 0.0 for v in angle):
            raise SceneLayoutError(f'{sdl.member}: {model.name} has a non-zero mAngle '
                                   f'{angle}; that transform is not decoded')
    if scale_rec is not None:
        scale = _vec3(data, scale_rec, sdl, 'mScale')
        if any(v != 1.0 for v in scale):
            raise SceneLayoutError(f'{sdl.member}: {model.name} has a non-identity mScale '
                                   f'{scale}; that transform is not decoded')
    unknown = [rec.name for rec in sdl.records
               if rec.parent == model.index and rec.name in KNOWN_TRANSFORM_FIELDS
               and rec.name not in ('mPos', 'mAngle', 'mScale')]
    if unknown:
        raise SceneLayoutError(f'{sdl.member}: {model.name} has unsupported transform '
                               f'records {sorted(set(unknown))}')
    return {
        'member': sdl.member,
        'model': model.name,
        'pos': [pos[0], pos[1], pos[2]],
        'angle': [angle[0], angle[1], angle[2]],
        'scale': [scale[0], scale[1], scale[2]],
        'rule': ('SDL mPos (3 x f32 at ve); mAngle absent or zero; mScale absent or 1'
                 if pos_rec is not None else
                 'no mPos record: identity (raw world coordinates)'),
        'model_record': model.record(),
        'mpos_record': pos_rec.record() if pos_rec is not None else None,
        'mangle_record': angle_rec.record() if angle_rec is not None else None,
        'mscale_record': scale_rec.record() if scale_rec is not None else None,
    }


def find_placements(members: dict[str, bytes], leaves: list[str]) -> tuple[dict, list]:
    """Placement for every MOD leaf, searched over every SDL member of the arc.

    `members` maps member path -> member bytes (only SDL members are read).  A leaf found in
    two SDL members must resolve to the same position/angle/scale, or the function refuses:
    the caller never picks one of two placements.
    """
    sdls = [parse_sdl(data, name) for name, data in members.items()]
    out: dict[str, dict] = {}
    evidence = []
    for leaf in leaves:
        found = []
        for sdl in sdls:
            for model in sdl.model_records(leaf):
                found.append((sdl, model))
        if not found:
            out[leaf] = {'member': None, 'model': leaf,
                         'pos': [0.0, 0.0, 0.0], 'angle': [0.0, 0.0, 0.0],
                         'scale': [1.0, 1.0, 1.0],
                         'rule': 'no SDL model record: identity (raw world coordinates)',
                         'model_record': None, 'mpos_record': None,
                         'mangle_record': None, 'mscale_record': None}
            evidence.append(dict(out[leaf]))
            continue
        resolved = []
        for sdl, model in found:
            resolved.append(placement(members[sdl.member], sdl, model))
        first = resolved[0]
        for other in resolved[1:]:
            if any(abs(a - b) > 1e-6 for a, b in
                   zip(first['pos'] + first['angle'] + first['scale'],
                       other['pos'] + other['angle'] + other['scale'], strict=True)):
                raise SceneLayoutError(
                    f'{leaf}: two SDL model records resolve to different transforms '
                    f'({first["member"]} vs {other["member"]})')
        first['duplicates'] = [rec['member'] for rec in resolved[1:]]
        out[leaf] = first
        evidence.extend(resolved)
    return out, evidence


def camera_check_pos(members: dict[str, bytes]) -> tuple[list[float] | None, dict]:
    """mCameraCheckPos (a01 record 6): (2280, 0, 1600) on the fixed stage arc.

    Only used as the starting x/z of the actor's terrain probe; it is not a region bound.
    """
    found = []
    for name, data in members.items():
        try:
            sdl = parse_sdl(data, name)
        except SceneLayoutError:
            continue
        for rec in sdl.records:
            if rec.name == 'mCameraCheckPos':
                found.append((sdl, rec, _vec3(data, rec, sdl, 'mCameraCheckPos')))
    if not found:
        return None, {'rule': 'no mCameraCheckPos record'}
    first = found[0]
    for other in found[1:]:
        if any(abs(a - b) > 1e-6 for a, b in zip(first[2], other[2], strict=True)):
            raise SceneLayoutError('two different mCameraCheckPos values in this arc')
    sdl, rec, value = first
    return [value[0], value[1], value[2]], {
        'member': sdl.member,
        'record': rec.record(),
        'value': [value[0], value[1], value[2]],
        'rule': 'mCameraCheckPos 3 x f32 at ve; x/z seed the terrain triangle probe',
    }


__all__ = [
    'MAGIC',
    'MODEL_RECORD_TYPE',
    'RECORD_BASE',
    'RECORD_BYTES',
    'SceneLayoutError',
    'Sdl',
    'SdlRecord',
    'camera_check_pos',
    'find_placements',
    'parse_sdl',
    'placement',
]
