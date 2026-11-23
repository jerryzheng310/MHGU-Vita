"""Glyph programs 547/6240: constant-bank identity (MFX name vs SASS bank) and IA coverage.

Read-only. Prints four blocks:
  A. program record + desc/ID array FILE offsets, per-entry binding ordinal / length / ID / MFX name
  B. the loader that converts record+4 and record+0x40 (proves the fields are type-independent)
  C. census over every program record: record+0x40/+0x44 really are (ID base, entry count)
  D. SASS bank extent vs declared CB length, and the 13 attribute reads vs the stride-32 IA layout

Run from the repository root:
  PYTHONPATH=build/vita-aot-deps/python-v1:tools/aot python3 -B tools/mhxx/spk_cb_identity.py
"""
import importlib.util
import itertools
import re
import subprocess
import sys
from pathlib import Path
from struct import unpack_from as u

from capstone import CS_ARCH_ARM, CS_MODE_ARM, Cs

_REPO_ROOT = Path(__file__).resolve().parents[2]
_NSO_PATH = _REPO_ROOT / "tools" / "aot" / "nso.py"
_NSO_SPEC = importlib.util.spec_from_file_location("mhxx_spk_nso", _NSO_PATH)
if _NSO_SPEC is None or _NSO_SPEC.loader is None:
    raise RuntimeError(f"cannot load nso module from {_NSO_PATH}")
_NSO_MODULE = importlib.util.module_from_spec(_NSO_SPEC)
_NSO_SPEC.loader.exec_module(_NSO_MODULE)
Nso = _NSO_MODULE.Nso

CPU = ("build/native-title-v243/native-cpu/members/"
       "7dea1d84f3e64d1a79df8f7a4d7bdf063643e996de6cfab95e7c5d782f8b795e.cpu")
MFX = "references/repacks/switch_pack/updated/romfs/nativeNX/system/app_shader/AppShaderPackage.mfx"
TOOL = "tools/mhxx/spk_sass.py"
META = 0x2C
PROGRAMS = (547, 6240, 731)
CONTROL = 3688                      # 2D variant whose CB names are already frozen
NPROG = 6311                        # SPK header u32@0x18
PYTHON = getattr(sys, "executable", None) or "python3"

p = Path(CPU).read_bytes()
m = Path(MFX).read_bytes()


def W(b, a):
    return u("<I", b, a)[0]


STEM = W(m, 0x10)


def mfx_name(i):
    at = W(m, 0x14 + 4 * i)
    t = STEM + W(m, at)
    return m[t:m.index(0, t)].decode("latin1")


def record(prog):
    q = META + 0x4028 + 0x48 * prog
    return {"prog": prog, "rec": q, "d4": W(p, q + 4), "f8": W(p, q + 8), "fc": W(p, q + 0xc),
            "vs": W(p, q + 0x20), "ps": W(p, q + 0x24), "i40": W(p, q + 0x40), "n44": W(p, q + 0x44),
            "desc": META + W(p, META) + 8 * W(p, q + 4), "ids": META + W(p, META + 4) + 4 * W(p, q + 0x40)}


print("=== A. glyph program records (SPK file offsets; metadata base 0x2c)")
print(f"desc pool base file 0x{META + W(p, META):x} (meta+0={W(p, META):#x}, stride 8)   "
      f"ID pool base file 0x{META + W(p, META + 4):x} (meta+4={W(p, META + 4):#x}, stride 4)")
for prog in PROGRAMS + (CONTROL,):
    r = record(prog)
    print(f"\nprogram {prog}: record file 0x{r['rec']:x}  +4={r['d4']}  +8={r['f8']:#x}  "
          f"+0xc={r['fc']:#x}  +0x20={r['vs']}  +0x24={r['ps']}  +0x40={r['i40']}  +0x44={r['n44']}")
    print(f"  desc array file 0x{r['desc']:x}  ID array file 0x{r['ids']:x}")
    for k in range(r["n44"]):
        w0 = W(p, r["desc"] + 8 * k)
        rid = W(p, r["ids"] + 4 * k)
        print(f"  [{k}] desc w0={w0:08x} ordinal={(w0 >> 6) & 1023} len={w0 >> 16:4d}B "
              f"low6={w0 & 63:2d} | id={rid:#x} {mfx_name(rid)}")

print("\n=== B. loader conversion of record+4 / record+0x40 (guest main, AArch32)")
s = Nso("references/repacks/switch_pack/updated/exefs/main")
B = 0x200000
md = Cs(CS_ARCH_ARM, CS_MODE_ARM)
for ins in md.disasm(bytes(s.image[0xee25ac - B:0xee25e0 - B]), 0xee25ac):
    print(f"  {ins.address:08x}  {ins.bytes.hex():8s} {ins.mnemonic:<6} {ins.op_str}")
print("  # movw r8,#0x4068 = record0+0x40; [r2,#-0x3c] = record0+4; scales 8 and 4;")
print("  # no test of record+8 / record+0xc anywhere in the loop (blo #0xee25b4, add r8,r8,#0x48)")
loop = "\n".join(f"{i.mnemonic} {i.op_str}" for i in md.disasm(bytes(s.image[0xee25a8 - B:0xee2768 - B]), 0xee25a8))
body = loop[loop.index("blo"):]
print(f"  # loop body touches record+8/+0xc as data only: "
      f"{'NONE' if not re.search(r'#0x(8|c)\b', body) else 'found'}; "
      f"count u16 = [sp,#0x2a], header u32@0x18 = {W(p, 0x18)}")

print("\n=== C. census of all program records (record+0x40 = ID base, record+0x44 = entry count)")
spans, bad_name, empty, bad_len, entries = set(), 0, 0, 0, 0
for prog in range(NPROG):
    r = record(prog)
    if r["n44"] == 0:
        empty += 1
        continue
    if not r["n44"] <= 40 or r["ids"] + 4 * r["n44"] > len(p):
        bad_len += 1
        continue
    entries += r["n44"]
    for k in range(r["n44"]):
        try:
            mfx_name(W(p, r["ids"] + 4 * k))
        except Exception:
            bad_name += 1
    spans.add((r["i40"], r["i40"] + r["n44"]))
spans = sorted(spans)
partial = sum(1 for a, b in zip(spans, spans[1:], strict=False) if a[0] < b[0] < a[1])
print(f"  records={NPROG} empty(n44=0)={empty} out_of_range={bad_len} entries_checked={entries} "
      f"unresolved_ids={bad_name}")
print(f"  distinct id spans={len(spans)} partially_overlapping_pairs={partial} "
      f"(0 means every span is either identical to, or fully disjoint from, every other one)")

print("\n=== D. SASS bank extent vs declared CB length; attribute coverage")
done = subprocess.run([PYTHON, "-B", TOOL, "--spk", CPU]
                      + sum([["--program", str(x)] for x in PROGRAMS], []),
                      capture_output=True, text=True)
if done.returncode:
    print(done.stderr)
    raise SystemExit(1)

sections, meta, cur = [], {}, None
for line in done.stdout.splitlines():
    if line.startswith("# program"):
        meta = {"program": int(line.split()[2])}
    elif line.startswith("# "):
        kind, _, rest = line[2:].partition(" desc=")
        fields = dict(re.findall(r"(\w+)=([0-9a-fx]+)", rest))
        meta[kind] = int(fields["block"], 16)
    elif line.startswith("== "):
        label, addr = line[3:].rsplit(" 0x", 1)
        cur = {"program": meta["program"], "stage": label, "banks": {}, "ald": [], "ast": []}
        sections.append(cur)
    elif re.match(r"^[0-9a-f]{3} [0-9a-f]{16} \S+", line) and cur is not None:
        off, raw, rest = line.split(None, 2)
        raw = int(raw, 16)
        text = rest.strip()
        for bank, dword in re.findall(r"c\[(\d+)\]\[0x([0-9a-f]+)\]", text):
            cur["banks"].setdefault(int(bank), 0)
            cur["banks"][int(bank)] = max(cur["banks"][int(bank)], int(dword, 16))
        head = text.split()
        if head and head[0] == "ALD":
            cur["ald"].append(text.split()[1])
        elif head and head[0] == "AST":
            cur["ast"].append(text.split()[1])

ATTR0, POS0 = 0x80, 0x70
NAMES = "xyzw"


def attr_off(name):
    head, comp = name.split(".")
    if head.startswith("pos"):
        return POS0 + 4 * NAMES.index(comp)
    return ATTR0 + 0x10 * int(head[1:]) + 4 * NAMES.index(comp)


IA = [(0, "R32G32B32_SFLOAT-ish position", 3), (12, "R8G8B8A8_UNORM colour", 4),
      (16, "R16G16B16A16_UINT", 4), (24, "R16G16_SNORM", 2), (28, "R32_SFLOAT", 1)]
for section in sections:
    r = record(section["program"])
    cbs = []
    for k in range(r["n44"]):
        w0 = W(p, r["desc"] + 8 * k)
        rid = W(p, r["ids"] + 4 * k)
        nm = mfx_name(rid)
        if nm.startswith("CB"):
            cbs.append((k, nm, w0 >> 16))
    print(f"\nprogram {section['program']} {section['stage']}: banks read "
          f"{ {b: hex(o) for b, o in sorted(section['banks'].items())} }")
    for bank, maxoff in sorted(section["banks"].items()):
        if bank < 3:
            print(f"    c[{bank}][0..0x{maxoff:x}] = driver/system bank, not in the parameter list")
            continue
        slot = bank - 3
        if slot < len(cbs):
            pos, nm, size = cbs[slot]
            fits = maxoff + 4 <= size
            print(f"    c[{bank}] -> CB list #{pos} {nm} ({size}B) [list-order rule; proven for VS], "
                  f"max read offset 0x{maxoff:x} {'FITS' if fits else 'TOO BIG -> impossible'}"
                  + ("" if section["stage"] == "VS" else "  (PS: ordinal is stage-local, see NOTES)"))
        else:
            print(f"    c[{bank}] -> no CB at list position {slot}")
    if section["stage"] == "PS" and cbs:
        maxoff = max([o for b, o in section["banks"].items() if b == 3] or [0])
        vs_n = r["f8"] & 63
        cands = [f"{nm}({size}B)" for _, nm, size in cbs if size >= maxoff + 4]
        print(f"    PS c3 size candidates (>= {maxoff + 4}B): {' '.join(cands)}")
        print(f"    VS-owned CBs (record+8 low6={vs_n}): "
              f"{' '.join(nm for _, nm, _ in cbs[:vs_n])}; not VS-owned (so PS-referenced): "
              f"{' '.join(nm for _, nm, _ in cbs[vs_n:]) or 'none'}")
    if section["stage"] == "VS":
        need = {b: o + 4 for b, o in section["banks"].items() if b >= 3}
        maps = [dict(zip(need, combo, strict=True)) for combo in itertools.permutations(cbs, len(need))
                if all(combo[i][2] >= need[b] for i, b in enumerate(sorted(need)))]
        print(f"    size-only solve over banks {sorted(need)}: {len(maps)} assignment(s) fit; "
              + ("unique -> " + ", ".join(f"c[{b}]={maps[0][b][1]}({maps[0][b][2]}B)"
                                          for b in sorted(need)) if len(maps) == 1 else
                 "ambiguous by size alone -> "
                 + " | ".join(", ".join(f"c[{b}]={v[1]}" for b, v in sorted(sorted_by_bank))
                               for sorted_by_bank in (m.items() for m in maps))))
        for bank, maxoff in sorted((b, o) for b, o in section["banks"].items() if b >= 3):
            too_small = [f"{nm}({size}B)" for _, nm, size in cbs if size < maxoff + 4]
            if too_small:
                print(f"    VS c[{bank}] cannot be any CB smaller than {maxoff + 4}B: "
                      f"excluded {' '.join(too_small)}")
    ald = sorted({attr_off(a) for a in section["ald"]})
    if ald:
        groups = {}
        for off in ald:
            groups.setdefault(off & ~0xF, []).append(off)
        print(f"    ALD reads {len(ald)} attribute dwords 0x{min(ald):x}..0x{max(ald):x} "
              f"(skipped {[hex(x) for x in sorted(set(range(min(ald), max(ald) + 4, 4)) - set(ald))]}): "
              + ", ".join(f"v{(g - ATTR0) // 16}=[{','.join(hex(o - g) for o in os)}]"
                          for g, os in sorted(groups.items())))
        comps = [len(os) for _, os in sorted(groups.items())]
        print(f"    component counts per attribute {comps} vs IA elements "
              f"{[c for _, _, c in IA]} (byte offsets {[o for o, _, _ in IA]}, stride 32)")
    ast = sorted({attr_off(a) for a in section["ast"]})
    if ast:
        print(f"    AST writes {len(ast)} dwords: "
              + " ".join(f"{'pos' if o < ATTR0 else 'v' + str((o - ATTR0) // 16)}.{NAMES[(o // 4) % 4]}"
                         for o in ast))

print("\n=== NOTES")
print("  * record+8 low6 = number of CBs the VS owns (547/6240: 2, 731: 3, 2D 3688: 4);")
print("    the CB entries after that count are not VS-referenced (so CBHDRFactor is not in the VS).")
print("  * 2D control 3688: VS c3..c6 = CBGUIMatrix/CBGUIGlobal/CBViewProjection/CBGUICoord (frozen in")
print("    docs/formats/title-spk-key.md + evidence/title-spk-gui-uniform-identity-v3) proves bank = 3 +")
print("    stage-local CB ordinal, and that the PS numbers its own ordinals (2D PS c3 = CBGUICoord).")
print("  * therefore the glyph PS c3 identity is NOT fixed by the descriptor list: the program owns")
print("    3 CB entries, the VS owns 2, so CBHDRFactor is the PS's only non-shared CB, but a shared CB")
print("    could still hold PS ordinal 0 (4035 shows a PS-only CB sitting at PS c4, not c3).")
print("  * desc w0 bits[0:6) is still unexplained: it copies the ordinal on the VS-owned CB entries but")
print("    is 0/1 on PS-only, sampler and texture entries; the CB naming above does not use it.")
print("  * attribute slots are shader-static, the element->attribute-index binding and the per-stream")
print("    base addresses are command-state (IA) writes: static evidence can only show that the 13")
print("    reads fit one stride-32 layout with component counts 3/4/4/2 and that no slot >= v4/0xc0")
print("    is read, i.e. a second stream could be bound but could never be read by this VS.")

ia_rec = 0x4c8c
print(f"\nIAGPUParticle record 0x{ia_rec:x}: +0xc>>16 = {W(m, ia_rec + 0xc) >> 16:#x} = "
      f"{mfx_name(W(m, ia_rec + 0xc) >> 16)} (name id 0x52 = {mfx_name(0x52)})")
