#!/usr/bin/env python3
"""Glyph CB original writers -- MHGU-Vita title build.

Question: who writes CBGPUParticleTex (48B) and CBViewProjection (432B) in the
ORIGINAL deferred-command pipeline, and what feeds PS c[3][0]?

Read-only: main NSO .text (AArch32/capstone) + SPK program records + MFX names.
No builds, no device, no file writes.

Run from the repository root:
  PYTHONPATH=build/vita-aot-deps/python-v1:tools/aot python3 -B tools/mhxx/glyph_cb_writers.py

  A  SPK binding descriptors 547/6240 (glyph) vs 3688 (2D control):
       w0 = byteLen<<16 | ordinal<<6 | stageSlot ; record+8 low6 = VS CB count
       => VS bank = 3 + ordinal (verified by the 2D freeze: c3..c6),
          CBs with ordinal >= VS CB count belong to the PS and re-number from 0.
  B  MFX id -> name for every id touched below
  C  program 547 c[3]/c[4] reads verbatim (tools/mhxx/spk_sass.py)
  D  CBGPUParticleTex: 48B block bump-allocated inside the glyph draw
  E  CBGPUParticleTex: field-by-field fill of the 48 bytes (only writer)
  F  CBGPUParticleTex: id tag + (cpuAddr,size) into the deferred command slot
  G  CBViewProjection (0x16f): the ONE emitter in .text, matrix 0x00..0x3c only
  H  CBViewProjection: bump-alloc + 16-float payload + where those floats come from
  I  CBHDRFactor (0x177): the two emitters + the 4-float fill (PS c[3] candidate)
  J  the only code that stores the +0xb0..+0xc8 layout: a state-object ctor
  K  whole-.text census of every deferred-command tag for these ids
"""
import importlib.util
import re
import struct
import subprocess
import sys
from pathlib import Path
from struct import unpack_from as u

from capstone import CS_ARCH_ARM, CS_MODE_ARM, Cs

REPO = Path(__file__).resolve().parents[2]
CPU = REPO / "build/native-title-v243/native-cpu/members/" \
      "7dea1d84f3e64d1a79df8f7a4d7bdf063643e996de6cfab95e7c5d782f8b795e.cpu"
MFX = REPO / "references/repacks/switch_pack/updated/romfs/nativeNX/system/app_shader/AppShaderPackage.mfx"
NSO = REPO / "references/repacks/switch_pack/updated/exefs/main"
TOOL = REPO / "tools/mhxx/spk_sass.py"
B = 0x200000                              # guest address = NSO image offset + B
PYTHON = getattr(sys, "executable", None) or "python3"

p, m = Path(CPU).read_bytes(), Path(MFX).read_bytes()
_spec = importlib.util.spec_from_file_location("nso", REPO / "tools/aot/nso.py")
if _spec is None or _spec.loader is None:
    raise RuntimeError("cannot load tools/aot/nso.py")
_nso = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_nso)
IMG = bytes(_nso.Nso(str(NSO)).image)
md = Cs(CS_ARCH_ARM, CS_MODE_ARM)


def W(b, a):
    return u("<I", b, a)[0]


STEM = W(m, 0x10)


def f32(i):
    return struct.unpack("<f", struct.pack("<I", i))[0]


def name(i):
    t = STEM + W(m, W(m, 0x14 + 4 * i))
    return m[t:m.index(0, t)].decode("latin1")


def dis(a0, a1):
    return "\n".join(f"  {i.address:08x}  {i.bytes.hex():8s}  {i.mnemonic:<8} {i.op_str}"
                     for i in md.disasm(IMG[a0 - B:a1 - B], a0))


print("=== A. SPK binding descriptors: glyph 547 / twin 6240 / 2D control 3688")
META = 0x2C
for prog in (547, 6240, 3688):
    q = META + 0x4028 + 0x48 * prog
    desc = META + W(p, META) + 8 * W(p, q + 4)
    ids = META + W(p, META + 4) + 4 * W(p, q + 0x40)
    print(f"\nprogram {prog}: record 0x{q:x}  record+8=0x{W(p, q + 8):08x} "
          f"-> VS CB count = {W(p, q + 8) & 63}   desc table 0x{desc:x}")
    for k in range(W(p, q + 0x44)):
        w0, w1 = W(p, desc + 8 * k), W(p, desc + 8 * k + 4)
        print(f"  [{k}] w0={w0:08x} w1={w1:08x} len={w0 >> 16:4d}B ordinal={(w0 >> 6) & 0x3ff} "
              f"stageSlot={w0 & 63} | {name(W(p, ids + 4 * k))}")
print("\n  => 547: VS CB count 2 -> c3=CBGPUParticleTex(48B), c4=CBViewProjection(432B)"
      "     (matches the SASS offsets: c3 max 0x20, c4 max 0xc8)\n"
      "     CBHDRFactor(16B) has ordinal 2 >= 2 -> PS side, stageSlot 0 -> PS bank c3\n"
      "     3688 (2D): 4 CBs, ordinals/stageSlots 0..3 = banks c3..c6 = the frozen 2D map,\n"
      "     where CBViewProjection is ordinal 2 -> bank c5.  Same CB, different bank.")

print("\n=== B. MFX id -> name")
for i in (0x16f, 0x177, 0x17b, 0x2db, 0x2f5, 0x2f6, 0x33c, 0x3ca):
    print(f"  id {i:#06x} = {name(i)}")

print("\n=== C. program 547 constant reads verbatim")
done = subprocess.run([PYTHON, "-B", str(TOOL), "--spk", str(CPU), "--program", "547"],
                      capture_output=True, text=True)
if done.returncode:
    print(done.stderr)
    raise SystemExit(1)
for line in done.stdout.splitlines():
    if line.startswith("== "):
        s = re.search(r"codeOff (0x[0-9a-f]+)", line)
        print(f"--- stage codeOff {s.group(1) if s else '?'}")
    elif "c[" in line:
        print("   " + line)

print("\n=== D. CBGPUParticleTex 48B block: bump-allocated inside the glyph draw")
print("     allocator [[ctx+8]+0xbd8], +0x18 = block byte size; ctx+0x14 = ring cursor,")
print("     ctx+0x18 = ring end (bl 0xa82674 = advance/flush); new block -> ctx+0x19b4,")
print("     ctx+0x19b8 |= 1  (size word, bit0 = 'pending CPU->GPU copy')")
print(dis(0xD95110, 0xD95198))

print("\n=== E. CBGPUParticleTex 48B fill -- the ONLY writer of the 7 shader-read floats")
print("     E = arg0 + r5*0x68      (glyph batch record, 0x68B stride; the same record")
print("     also supplies the VS vertex stream at 0xd96014 and the IB at 0xd95f1c)")
print("     P = [E+0x24]  (atlas/font object)")
print("     CB+0x00,0x04 = f32(u32 [P+0xdc]), f32(u32 [P+0xe0])   (0 when P == 0)")
print("     CB+0x08,0x0c = raw [P+0xd4], [P+0xd8]                 (bit copy, read as float)")
print("     CB+0x10,0x14,0x18 = f32(s32 [E+0x28]), f32(s32 [E+0x2c]), f32(u32 [E+0x30])")
print("     CB+0x1c,0x20      = f32(u32 [E+0x34]), f32(u32 [E+0x38])")
print(dis(0xD9519C, 0xD95264))

print("\n=== F. deferred command slot for id 0x2f6 (table ctx+0xec+0x30c00, 12B/entry,")
print("     index ctx+0x64): tag = bfi #0,#0x1f (bits0..30 = MFX id, bit31 = valid),")
print("     then stmib {cpuAddr,size} = {ctx+0x19b4, ctx+0x19b8}; then counter += 1")
print(dis(0xD950B0, 0xD95110))

print("\n=== G. CBViewProjection id 0x16f: ONE emitter in all of .text; payload pair")
print("     = {ctx+0xd7c, ctx+0xd80}")
print(dis(0xB6BF74, 0xB6BFD0))

print("\n=== H. CBViewProjection block (allocator [[ctx+8]+0x5bc]) + the payload write")
print("     0xb6c054..0xb6c0cc writes CB+0x00..0x3c = ONE 4x4 matrix, nothing else;")
print("     CB+0x40..0x1af is never written by this emitter.")
print(dis(0xB6BFCC, 0xB6C0D0))
print("   the 16 floats come from sp+0x20..0x5c built earlier in the same function")
print("   (integer -> float divides: a projection/aspect matrix, 1.0f constant, etc.)")
print(dis(0xB6BD80, 0xB6BDCC))
print("   same module also tags id 0x33c (tBaseMap) -> shared per-draw state emitter:")
print(dis(0xB6C204, 0xB6C210))

print("\n=== I. CBHDRFactor id 0x177 (16B) -> PS bank c3 candidate")
print("     s16 = 1.0f; s20 = f32[r8+0x12c]; s18 = ([r8+0x50] == 0 ? 1.0f")
print("                                    : f32[r8 + [r4+0x168]*4 + 0xa4])")
print("     block from [[ctx+8]+0x5dc] -> ctx+0xdbc; template copy, then")
print("     CB+0x00 = 1/(s20*s18), CB+0x04 = s20*s18, CB+0x08 = 1/s18, CB+0x0c = s18")
print(dis(0xACEC2C, 0xACECC8))
print(dis(0xACECC8, 0xACED88))
print("   second emitter of the same id:")
print(dis(0xDD3A3C, 0xDD3AA8))

print("\n=== J. the only stores that produce the +0xb0..+0xc8 layout are a state-object")
print("     ctor (defaults, NOT a CB store): +0xb0/b4/b8 = 0.0, +0xc0 = 16.0,")
print("     +0xc4 = 0.125, +0xc8 = 0.35, plus a cur->shadow mirror at +0x13c..+0x14c")
print(dis(0xB6C874, 0xB6C894))
print("   " + "  ".join(f"{v:#010x}={f32(v):g}" for v in (0x41800000, 0x3e000000, 0x3eb33333)))
print(dis(0xB6C950, 0xB6C964))
print(dis(0xB6C9B0, 0xB6C9D8))

print("\n=== K. whole-.text census: every deferred-command tag for these ids")
TEXT_LO, TEXT_HI = B, B + len(IMG) - B
want = {0x16F: "CBViewProjection", 0x2F6: "CBGPUParticleTex", 0x2F5: "CBGPUParticleEx",
        0x2DB: "CBGUICoord", 0x3CA: "tGUIBaseMap", 0x33C: "tBaseMap", 0x177: "CBHDRFactor"}
tally = {k: [] for k in want}
tag_sites, mov_sites = [], []
start = TEXT_LO
while start < TEXT_HI:
    ok = False
    for i in md.disasm(IMG[start - B:min(TEXT_HI, start + 0x40000) - B], start):
        ok = True
        start = i.address + 4
        if i.mnemonic == "bfi":
            g = re.fullmatch(r"r(\d+), r(\d+), #0, #0x1f", i.op_str)
            if g:
                tag_sites.append((i.address, int(g.group(2))))
        elif i.mnemonic == "movw":
            g = re.fullmatch(r"r(\d+), #0x([0-9a-f]+)", i.op_str)
            if g:
                mov_sites.append((i.address, int(g.group(1)), int(g.group(2), 16)))
    if not ok:
        start += 4
for a, reg, rid in mov_sites:
    if rid in want and any(a < ta <= a + 0x40 and treg == reg for ta, treg in tag_sites):
        tally[rid].append(a)
for k in sorted(want):
    print(f"  id {k:#06x} {want[k]:18s} = {len(tally[k])} site(s): " + " ".join(hex(a) for a in tally[k]))

print("\n=== L. runtime confirmation points (one original glyph Draw is enough)")
print("  ctx+0x64 command index / ctx+0xec+0x30c00 command table (12B/entry)")
print("  0xd950ec  read [ctx+0x19b4] -> CBGPUParticleTex cpuAddr, [ctx+0x19b8] size|1; dump 48B")
print("  0xb6bfbc  read [ctx+0xd7c]  -> CBViewProjection cpuAddr, dump 432B (0x00-0x3c, 0xb0-0xc8)")
print("  0xacecb8  read [ctx+0xdbc]  -> CBHDRFactor cpuAddr, dump 16B")
print("  0xd960a8  bl 0xa82760 (index-count store [ctx+0x14c] at 0xd9606c) = the glyph Draw;")
print("            compare the GXP command's CB bases with the three cpuAddrs above:")
print("            PS bank == [ctx+0xdbc] -> c3 is CBHDRFactor;  == [ctx+0x19b4] -> shared 48B CB.")
