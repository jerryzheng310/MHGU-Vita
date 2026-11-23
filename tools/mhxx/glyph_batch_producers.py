#!/usr/bin/env python3
"""Glyph batch record (E) and atlas object (P) producers -- MHGU-Vita title build.

Question: upstream of the glyph draw 0xd9488c (see tools/mhxx/glyph_cb_writers.py
section E), who produces
  E   = arg0 + [ctx+0x50]*0x68   (glyph batch record, 0x68B stride)
  P   = [E+0x24]                 (the object the 48B CBGPUParticleTex reads)
so the data contract for a self-written GXP glyph seam can be closed.

Read-only: main NSO image (AArch32/capstone) + its relocation table.
No builds, no device, no file writes.

Run from the repository root:
  PYTHONPATH=build/vita-aot-deps/python-v1:tools/aot \
    python3 -B tools/mhxx/glyph_batch_producers.py

Guest address = NSO image offset + 0x200000 (glyph_cb_writers.py B).  Pointers
stored in the image are *image* offsets, so a pointer to guest 0xd9488c is the
word 0x00b9488c -- searching for the guest value finds nothing (that trap is
part of section A).
"""
import importlib.util
import re
import struct
from pathlib import Path
from struct import unpack_from as u

from capstone import CS_ARCH_ARM, CS_MODE_ARM, Cs

REPO = Path(__file__).resolve().parents[2]
NSO = REPO / "references/repacks/switch_pack/updated/exefs/main"
B = 0x200000

_spec = importlib.util.spec_from_file_location("nso", REPO / "tools/aot/nso.py")
if _spec is None or _spec.loader is None:
    raise RuntimeError("cannot load tools/aot/nso.py")
_nso = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_nso)
MOD = _nso.Nso(str(NSO))
IMG = bytes(MOD.image)
TE = MOD.text[0] + MOD.text[1] - B          # .text end as image offset
md = Cs(CS_ARCH_ARM, CS_MODE_ARM)


def W(a):
    """word at a GUEST address"""
    return u("<I", IMG, a - B)[0]


def WO(off):
    """word at an IMAGE offset (the form stored inside pointer tables)"""
    return u("<I", IMG, off)[0]


def dis(a0, a1):
    return "\n".join(f"  {i.address:08x}  {i.bytes.hex():8s}  {i.mnemonic:<8} {i.op_str}"
                     for i in md.disasm(IMG[a0 - B:a1 - B], a0))


def g(off):                                   # image offset -> guest address
    return off + B


def find_word(v):
    out, i, needle = [], 0, struct.pack("<I", v)
    while True:
        j = IMG.find(needle, i)
        if j < 0:
            return out
        out.append(g(j))
        i = j + 1


def branches_to(target):
    """Every ARM B/BL (all condition codes) and Thumb32 B/BL in the image."""
    res = []
    for a in range(0, len(IMG) - 8, 4):
        w = u("<I", IMG, a)[0]
        if (w & 0x0E000000) == 0x0A000000:
            off = w & 0x00FFFFFF
            if off & 0x800000:
                off -= 0x1000000
            if g(a) + 8 + off * 4 == target:
                res.append((g(a), "bl" if (w >> 24) & 1 else "b"))
    for a in range(0, len(IMG) - 4, 2):
        h0, h1 = u("<HH", IMG, a)
        if h0 >> 11 == 0b11110 and h1 >> 11 in (0b11101, 0b11111):
            s = h0 >> 10 & 1
            imm = (s << 23) | ((1 ^ ((h1 >> 13 & 1) ^ s)) << 22) | \
                  ((1 ^ ((h1 >> 11 & 1) ^ s)) << 21) | ((h0 & 0x3FF) << 12) | ((h1 & 0x7FF) << 1)
            if s:
                imm -= 1 << 24
            if g(a) + 4 + imm == target:
                res.append((g(a), "thumb"))
    return res


DRAW, SETTER, CLEAR_R, CLEAR_S = 0xD9488C, 0xD9CBC4, 0xD94320, 0xD9435C
DESC = 0x1995228                              # guest addr of the glyph method table

print("=== A. how 0xd9488c is entered: no direct branch, one data pointer")
print("     ARM+Thumb branch scan over the whole image:")
print(f"       branches_to(0x{DRAW:x}) = {branches_to(DRAW)}")
print(f"     word 0x{DRAW - B:x} (image offset -- the storable value) at: "
      f"{[hex(x) for x in find_word(DRAW - B)]}")
print(f"     word 0x{DRAW:x} (guest value, the wrong needle) at: "
      f"{[hex(x) for x in find_word(DRAW)]}")
reloc = [(g(o), t) for o, t, si, add in MOD.relocs if add == DRAW - B and si == 0]
print(f"     relocation with addend 0x{DRAW - B:x}: {[(hex(a), 'R_ARM_RELATIVE' if t == 23 else t) for a, t in reloc]}")
print("     => the entry is reached ONLY through slot +0x14 of a 0x2cB method table")
print("        (a C++-style vtable: +0x00 offset_to_top=0, +0x04 type_info=0).")

print("\n=== B. that method table and the registry that points at it")
print(f"  method table at guest {DESC:#09x} (11 dwords):")
for k in range(11):
    v = W(DESC + 4 * k)
    role = {8: "record setter (writes E+0x24..0x38)", 0x0C: "record op (same [ctx+0x50]*0x68 index)",
            0x10: "uncharacterised",
            0x14: "GLYPH DRAW 0xd9488c", 0x18: "intrusive-list unlink",
            0x1C: "intrusive-list insert", 0x20: "RECORD CLEAR (E)",
            0x24: "CLEAR (wider record, also zeroes +0x24)",
            0x28: "state emit (bfi ids into [ctx+0xec]+0x30c00)"}.get(4 * k, "")
    print(f"    +0x{4 * k:02x} = {v:08x}" + (f"  guest 0x{v + B:x}  {role}" if v else "  (0)"))


def fmt(v):
    return "      0" if v == 0 else f"{g(v):#x}"


REG = 0x1A44A34
print(f"  static blob guest 0x{REG:x}..0x{REG + 0x24:x}: dwords are pointers to method tables")
print("  (a mixed blob: some rows are data, e.g. a .bss pointer or a float table):")
for k in range(10):
    v = W(REG + 4 * k)                       # stored value = image offset of a method table
    nxt = [WO(v + 4 * j) for j in (2, 3, 4, 5)]
    print(f"    [{k}] {g(v):#09x} -> +0x08 {fmt(nxt[0])} +0x0c {fmt(nxt[1])} "
          f"+0x10 {fmt(nxt[2])} +0x14(draw) {fmt(nxt[3])}")
print("  glyph row = slot 3; sibling rows are the other batch types (own draw at +0x14,")
print("  the SAME record setter 0xd9cbc4 in slots 3/6/7, the SAME clears 0xd94320/0xd9435c).")
print("  The dispatcher shape found in this module (1-arg form, slot +0x14):")
print("     00d92af8  ldr      r0, [r6]        ; node+0 = method table")
print("     00d92afc  ldr      r1, [r0, #0x14]")
print("     00d92b04  blx      r1              ; (list walker over [r4+0x38])")
print("  Statically every row is shape-identical, so which row is the glyph row is NOT")
print("  decidable from the image; LR at 0xd9488c+0 decides it in one breakpoint (H).")

print("\n=== C. register model of the draw entry (verbatim)")
print(dis(DRAW, DRAW + 0x54))
print("     r0 = E-array base (also the pass object: [r0] is used as a callback table),")
print("     r1 = ctx (GXC deferred-command context: [ctx+0x50] record index, [ctx+0x64]")
print("     command index, [ctx+0xec]+0x30c00 command table, [ctx+8]+0xbd8 bump ring),")
print("     r2 -> r8 = small enum (0xd949ec cmp r8,#0x15), r3 = requested quad count,")
print("     [fp+8] = ptr to a 2-word draw descriptor (its first dword carries a count")
print("     field read as `[r1]>>5` at 0xd94938 and `ubfx r3,r1,#5,#0xb` at 0xd95f7c),")
print("     [fp+0xc] = signed 5th arg.")
print("     guards: 0xd948c0 r3 = min(r3,[E+0x18]);  0xd948e8 [E+0x20] must be 1,")
print("             else 0xd960d4 returns 0 (nothing emitted).")
print("     the quad count used downstream is [sp+0x24] = that clamped r3 (saved at")
print("     0xd94908, reloaded at 0xd954b4/0xd9559c/0xd95780, accumulated at 0xd960b0).")
print("     the record index is [ctx+0x50] -- a per-call value, NOT a loop counter:")
for a in (0xD9519C, 0xD9521C, 0xD95EEC, 0xD9608C):
    print("     (E = arg0 + [ctx+0x50]*0x68)")
    print(dis(a, a + 8))

print("\n=== D. producer of E+0x24..0x38 -- method-table slot +0x08 (guest 0xd9cbc4)")
print("     signature: (r0 = E base, r1 = ctx, r2 = P, r3 = ptr to {s32,s32},")
print("                 stack: u32 a, u32 b, u32 c)   -- one call per batch, at layout time")
print(dis(SETTER, SETTER + 0x3C))
print("     E+0x28/0x2c are copied from a caller-owned 2-word struct; E+0x30/0x34/0x38")
print("     are three stack args.  Nothing here computes anything: the atlas metrics")
print("     arrive ready-made from the caller (the text/layout pass).")
print("     Same index source in the setter, so it addresses the very record the draw reads.")
print("     Clearers (slot +0x20 / +0x24) -- they zero E+0x24, i.e. they CREATE the P==0 case:")
print(dis(CLEAR_R, CLEAR_R + 0x3C))
print("     (0xd9435c is the same idea for the wider record: also zeroes +0x24 at 0xd943a0;")
print("      neither clearer touches E+0x00/0x04 or E+0x28..0x38.)")

print("\n=== E. what else of the 0x68B record the draw consumes (VB / IB / counts)")
print("     [E+0x5C] is used directly as a CPU store address for the index data;")
print("     5 u16 per quad = {0,1,2,3,0xffff restart}, loop count = clamped quad count")
print(dis(0xD95EDC, 0xD95F50))
print("     The VB is NOT in the record: [ctx+0x124] (VB base) and [ctx+0x14c] (IB base)")
print("     come from the device dynamic vertex-stream table [[glob]+0xcc]:")
print(dis(0xD95FC0, 0xD96074))
print("     [ctx+0x134] = 0x20 is the IA stride byte (32B, matches the 4 attribute slots")
print("     v0.xyz/v1.xyzw/v2.xyzw/v3.xy of VS 547/6240).")
print("     Submit: E+0x50>>1 -> 0xa93ca8, draw = 0xa82760, then E+0x1c accumulates:")
print(dis(0xD96074, 0xD960BC))
print("     [E+0x3c] / [E+0x48] are CPU-side block handles: 0xd95f94/0xd95fa8 load them and")
print("     pass (handle, ptr, count<<7) and (handle, ptr, count<<1) to import veneer")
print("     0x15efe30 (a GOT-far `ldr pc` stub), i.e. 128 and 2 bytes per quad.")
print("     Record field map actually observed in 0xd9488c..0xd960e4:")
for off, note in ((0x00, "never cleared (see the arg0[0x00] note below)"),
                  (0x04, "never cleared by 0xd94320"),
                  (0x18, "capacity: clamps the requested quad count"),
                  (0x1C, "accumulated emitted count (0xd960ac += [sp+0x24])"),
                  (0x20, "must be 1 or the draw returns 0"),
                  (0x24, "P (atlas texture object) -- written by 0xd9cbc4, cleared by 0xd94320"),
                  (0x28, "CB+0x10 s32  <- [r3]      (0xd9cbc4)"),
                  (0x2C, "CB+0x14 s32  <- [r3+4]   (0xd9cbc4)"),
                  (0x30, "CB+0x18 u32  <- stack arg1"),
                  (0x34, "CB+0x1c u32  <- stack arg2"),
                  (0x38, "CB+0x20 u32  <- stack arg3"),
                  (0x3C, "CPU block handle, 128 B/quad"), (0x48, "CPU block handle, 2 B/quad"),
                  (0x50, "submit count (>>1 at 0xd96094)"), (0x54, "flags word"),
                  (0x5C, "IB write pointer"), (0x60, "cleared by 0xd94320")):
    print(f"       +0x{off:02x}  {note}")
print("     plus: arg0[0x00] (the array's first dword) is a callback/method table --")
print("     0xd95f6c `ldr r1,[r8],r1` (r8 = arg0, writeback r8 = E), 0xd95f70")
print("     `ldr r7,[r1,#0x20]`, 0xd95f7c `ubfx r3,r1,#5,#0xb`, 0xd95f84 `blx r7`.")

print("\n=== F. stride-0x68 census: every mov #0x68 + mla pair in .text")
ins = []
a = 0
while a < TE - 4:
    ok = False
    for i in md.disasm(IMG[a:min(TE - 4, a + 0x40000)], a):
        ok = True
        a = i.address + 4
        ins.append((i.address, i.mnemonic, i.op_str))
    if not ok:
        a += 4
idx = {x[0]: k for k, x in enumerate(ins)}
sites = []
for k, (a0, mn, ops) in enumerate(ins):
    m1 = re.fullmatch(r"(r\d+|sl|ip), #0x68", ops or "")
    if mn in ("mov", "movw") and m1:
        for j in range(k + 1, min(k + 6, len(ins))):
            if ins[j][1] in ("mla", "mls") and re.search(r"\b" + m1.group(1) + r"\b", ins[j][2] or ""):
                sites.append(g(a0))
                break
pages = {}
for s in sites:
    pages.setdefault(s & ~0xFFF, 0)
    pages[s & ~0xFFF] += 1
print(f"  {len(sites)} sites, by 4K page: " + " ".join(f"{p:x}:{n}" for p, n in sorted(pages.items())))
print("  => the glyph record array is the 0xd94xxx / 0xd96-0xd98xxx / 0xd9c-0xd9dxxx cluster")
print("     (draw + record fns, sibling batch types, per-type pass methods).  The other")
print("     pages are unrelated 0x68-sized structs; 0xd9c/0xd9d carry 24 of the 64 sites.")

print("\n=== G. P = [E+0x24]: which object has +0xd4/0xd8 as FLOAT reciprocals and")
print("    +0xdc/0xe0 as the matching INTEGER sizes (the CB's 4 atlas metrics)")
cand, n = [], len(ins)
pat = re.compile(r"\[(r\d+|sl|ip), #(0xd4|0xd8|0xdc|0xe0)\]!?$")
for k, (a0, mn, ops) in enumerate(ins):
    if not (pat.search(ops or "") and mn.startswith(("str", "vstr", "strd"))):
        continue
    fl, iv = set(), set()
    for j in range(max(0, k - 60), min(n, k + 60)):
        m2 = pat.search(ins[j][2] or "")
        if not m2:
            continue
        (fl if ins[j][1].startswith(("vstr", "vstm")) else iv).add(int(m2.group(2), 16))
    if ({0xd4, 0xd8} & fl) and {0xdc, 0xe0} <= iv:
        cand.append(g(a0))
print("  candidates (whole .text): " + " ".join(f"{c:#x}" for c in cand))
print("  The two that write size + reciprocal from a TEXTURE DESCRIPTOR word:")
print(dis(0xD4E200, 0xD4E25C))
print(dis(0xD514D0, 0xD5152C))
print("  width  = (word[0x94] >> 6) & 0x1fff  << s,  height = word[0x94] >> 19 << s,")
print("  s = ([+0x98] >> 24) & 0xf  (LOD level),  third field bits 16..28 -> P+0xe4;")
print("  P+0xd4 = 1.0f/width, P+0xd8 = 1.0f/height (vdiv), P+0xdc = width, P+0xe0 = height.")
print("  So P is the GXC texture object of the glyph atlas (the resident.arc font_festa")
print("  page that rTexture binds), NOT a font/metrics object; the CB's 48B block takes")
print("  +0x08/0x0c as the raw reciprocals and +0x00/0x04 as the integer size converted")
print("  to float (glyph_cb_writers.py section E), which matches the VS use of c3[0x8]")
print("  and c3[0xc] as the U/V reciprocals.")
print("  P == 0 exactly when the record was cleared (0xd94348 / 0xd943a0 store 0 to")
print("  E+0x24) or never set: then 0xd951ac branches to 0xd951f4 and CB+0x00..0x0c")
print("  are all zero -- a record whose map state has not been (re)filled.")

print("\n=== H. contract + minimal breakpoint set")
print("  Offline-able from the atlas texture: P+0xdc/0xe0 (w,h) and P+0xd4/0xd8 (1/w,1/h)")
print("    -- pure texture-descriptor arithmetic, identical for every draw of that page.")
print("  Must come from the original layout pass at runtime (per batch, via 0xd9cbc4):")
print("    E+0x28/0x2c (2 s32) and E+0x30/0x34/0x38 (3 u32) = the atlas cell origin,")
print("    cell size, row divisor and row-limit the VS uses as c3[0x10]/c3[0x14]/")
print("    c3[0x18]/c3[0x1c]/c3[0x20]; plus the quad count, [E+0x18], [E+0x20] == 1,")
print("    [E+0x50], the dynamic VB (stride 0x20) and the index data written to [E+0x5C].")
print("  Breakpoints (one original glyph Draw):")
print("    0xd9488c  LR (identifies the dispatcher), r0..r3, [fp+8], [fp+0xc],")
print("              [ctx+0x50], [ctx+0x124], [ctx+0x134], [ctx+0x14c]")
print("    0xd948ec  [E+0x18] and [E+0x20] (capacity / active), r3 after the clamp")
print("    0xd9cbc4  LR (the layout caller), r2 = P, [r3], [r3+4], [sp],[sp+4],[sp+8]")
print("    0xd951a4  P and the 4 metrics as used: [P+0xdc],[P+0xe0],[P+0xd4],[P+0xd8]")
print("    0xd95ef0  [E+0x5C] (IB address) + dump 10*count bytes")
print("    0xd96094  [E+0x50] (submit count) with r1 = E base")
print(f"  (module {MOD.build_id[:16]}..., image 0x{MOD.size:x}, imports {len(MOD.imports())})")
