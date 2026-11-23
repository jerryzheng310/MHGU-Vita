#!/usr/bin/env python3
"""Frozen Maxwell SASS disassembler for the original MHGU Switch SPK (read-only).

Why this file exists: the 2D shader semantics in ``docs/formats/title-spk-key.md``
were derived with a throwaway ``python3 -c`` script whose only trace is the
decoded text under ``evidence/title-spk-real-gui-opcodes/``.  This tool freezes
the same opcode model plus the SPK navigation, so those conclusions (and every
later VS/PS reading) can be reproduced without re-deriving the encoding.

Input is one extracted SPK CPU member (``SPK\\0``); nothing but stdout/stderr is
written.  Layout (file offsets; metadata base ``0x2c``), as verified by
``inspect_title_spk.py`` and ``docs/formats/title-spk-key.md``:

  ``u32@0x24`` code bytes, ``u32@0x28`` code start (this title: ``0xdf20c``).
  ``meta+0x0c`` / ``meta+0x10``: metadata-relative VS / PS descriptor arrays,
  12 bytes each ``{flagsSize, unknown, codeOffset}``.
  ``meta+0x4028 + (program & 0x7fffffff) * 0x48``: program record;
  ``+0x20`` / ``+0x24`` select the VS / PS descriptor index.
  block = ``code_start + codeOffset``; whole block length = ``(flagsSize >> 12) * 4``.
  The instruction area starts at ``block + 0x8e8`` and ends at an unpredicated
  ``EXIT``.  Words are 64-bit; every 0x20-byte group is one control word
  (printed as ``CTL``, positional, not pattern-matched) plus three instructions.

Opcode model: bits 63..48 select the instruction, matched against the 16-bit
patterns of ``references/SUYU-GURecomp/.../maxwell.inc`` (the same table the
original evidence run parsed).  The table is embedded below so the tool does not
depend on the reference checkout; ``--reconcile PATH`` re-checks it.  An
unmatched top-16 value prints ``UNKNOWN(0x<raw>)`` instead of guessing a
mnemonic.  Mnemonics keep the ``maxwell.inc`` ``INST`` names (``MOV_cbuf``,
``ALD``, ``AST``, ``FFMA_cr``, ``FMUL_cbuf``, ``MUFU``, ``CTL``, ``EXIT``, ...)
so output stays comparable with the existing evidence.

Operand summaries use the field layouts of that same translator:
destination ``[0:8)``, srcA ``[8:16)``, guard ``[16:20)``, srcB register
``[20:28)``, constant-bank dword offset ``[20:34)`` with binding ``[34:39)``,
immediate20 ``[20:39)`` plus sign bit 56, immediate32 ``[20:52)``, srcC register
``[39:47)``, ALD/AST absolute attribute offset ``[20:30)`` and size ``[47:49)``,
IPA attribute ``[30:38)``, attribute number 32 == ``v0.x`` (Generic0X), position
attributes ``28..31``, ``*32I`` immediates ``[20:52)``, I2F signedness bit 13, F2F
rounding op ``[39:43)`` masked with 0x0b, RRO mode bit 39.  ``FSETP``/``ISETP``
print their 4-bit compare field from ``[28:32)`` with its raw index, because bits
51..48 are part of those opcodes and the reference translator does not model the
placement; read the name as a hint.  Summaries are printed only for opcodes whose
layout is implemented here; every other recognised opcode prints its mnemonic with
no operands rather than a guess.

Usage:
  spk_sass.py --spk ROOT.cpu --program 3688 [--program 547 ...] [--stage vs|ps|both]
  spk_sass.py --spk ROOT.cpu --block 0x104f550 [--label VS] [--header-size 0x8e8]
  spk_sass.py --reconcile references/SUYU-GURecomp/src/shader_recompiler/frontend/maxwell/maxwell.inc
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import struct

META = 0x2C
PROGRAM_SIZE = 0x48
DESC_SIZE = 12
HEADER_SIZE = 0x8E8          # block header: instruction area starts here
CTL_GROUP_WORDS = 4          # 0x20 bytes: 1 control word + 3 instructions
DEFAULT_MAX_WORDS = 0x800
ATTR_POSITION_BASE = 28      # PositionX == 28 .. PositionW == 31
ATTR_GENERIC_BASE = 32       # Generic0X == 32
ATTR_GENERIC_LAST = 32 + 64 * 4
COMPONENTS = "xyzw"
DESCRIPTION = "Maxwell SASS disassembler for the original MHGU Switch SPK (read-only)"

# Frozen ``INST(name, cute, encode)`` patterns (bits 63..48, '-' = don't care).
# Generated from references/SUYU-GURecomp maxwell.inc; verify with --reconcile.
OPCODES = """
CCTLT:1110101111110--0 AL2P:1110111110100--- ALD:1110111111011--- AST:1110111111110---
B2R:1111000010111--- BAR:1111000010101--- BFE_cbuf:0100110000000--- BFE_reg:0101110000000---
BFI_cr:0100101111110--- BFI_rc:0101001111110--- BFI_reg:0101101111110---
CS2R:0101000011001--- CSET:0101000010011--- CSETP:0101000010100---
DADD_cbuf:0100110001110--- DADD_reg:0101110001110--- DEPBAR:1111000011110---
DMNMX_cbuf:0100110001010--- DMNMX_reg:0101110001010--- DMUL_cbuf:0100110010000---
DMUL_reg:0101110010000--- F2F_cbuf:0100110010101--- F2F_reg:0101110010101---
F2I_cbuf:0100110010110--- F2I_reg:0101110010110--- FADD_cbuf:0100110001011---
FADD_reg:0101110001011--- FCHK_cbuf:0100110010001--- FCHK_reg:0101110010001---
FLO_cbuf:0100110000110--- FLO_reg:0101110000110--- FMNMX_cbuf:0100110001100---
FMNMX_reg:0101110001100--- FMUL_cbuf:0100110001101--- FMUL_reg:0101110001101---
FSWZADD:0101000011111--- HADD2_reg:0101110100010--- HFMA2_reg:0101110100000---
HMUL2_reg:0101110100001--- HSET2_reg:0101110100011--- HSETP2_reg:0101110100100---
I2F_cbuf:0100110010111--- I2F_reg:0101110010111--- I2I_cbuf:0100110011100---
I2I_reg:0101110011100--- IADD_cbuf:0100110000010--- IADD_reg:0101110000010---
IDP_imm:0101001111011--- IDP_reg:0101001111111--- IMNMX_cbuf:0100110000100---
IMNMX_reg:0101110000100--- IMUL_cbuf:0100110000111--- IMUL_reg:0101110000111---
ISBERD:1110111111010--- ISCADD_cbuf:0100110000011--- ISCADD_reg:0101110000011---
LDC:1110111110010--- LDG:1110111011010--- LDL:1110111101000--- LDS:1110111101001---
LEA_hi_reg:0101101111011--- LEA_lo_reg:0101101111010--- LEPC:0101000011010---
LOP3_reg:0101101111100--- LOP_cbuf:0100110001000--- LOP_reg:0101110001000---
MEMBAR:1110111110011--- MOV_cbuf:0100110010011--- MOV_reg:0101110010011---
MUFU:0101000010000--- NOP:0101000010110--- OUT_cbuf:1110101111100---
OUT_reg:1111101111100--- P2R_cbuf:0100110011101--- P2R_imm:0011100011101---
P2R_reg:0101110011101--- PIXLD:1110111111101--- POPC_cbuf:0100110000001---
POPC_reg:0101110000001--- PSET:0101000010001--- PSETP:0101000010010--- R2B:1111000011000---
R2P_cbuf:0100110011110--- R2P_reg:0101110011110--- RED:1110101111111---
RRO_cbuf:0100110010010--- RRO_reg:0101110010010--- S2R:1111000011001---
SEL_cbuf:0100110010100--- SEL_reg:0101110010100--- SHFL:1110111100010---
SHF_l_reg:0101101111111--- SHF_r_reg:0101110011111--- SHL_cbuf:0100110001001---
SHL_reg:0101110001001--- SHR_cbuf:0100110000101--- SHR_reg:0101110000101---
STG:1110111011011--- STL:1110111101010--- STP:1110111010100--- STS:1110111101011---
SYNC:1111000011111--- TMML:1101111101011--- TMML_b:1101111101100--- TXA:1101111101000---
TXQ:1101111101001--- TXQ_b:1101111101010--- VOTE:0101000011011--- VOTE_vtg:0101000011100---
VSETP:0101000011110--- ATOM_cas:111011101111---- BFE_imm:0011100-00000---
BFI_imm:0011011-11110--- BPT:111000111010---- BRA:111000100100---- BRK:111000110100----
BRX:111000100101---- CAL:111000100110---- CONT:111000110101---- DADD_imm:0011100-01110---
DFMA_cr:010010110111---- DFMA_rc:010100110111---- DFMA_reg:010110110111----
DMNMX_imm:0011100-01010--- DMUL_imm:0011100-10000--- DSETP_cbuf:010010111000----
DSETP_reg:010110111000---- EXIT:111000110000---- F2F_imm:0011100-10101---
F2I_imm:0011100-10110--- FADD_imm:0011100-01011--- FCHK_imm:0011100-10001---
FCMP_cr:010010111010---- FCMP_rc:010100111010---- FCMP_reg:010110111010----
FLO_imm:0011100-00110--- FMNMX_imm:0011100-01100--- FMUL_imm:0011100-01101---
FSETP_cbuf:010010111011---- FSETP_reg:010110111011---- GETCRSPTR:111000101100----
GETLMEMBASE:111000101101---- I2F_imm:0011100-10111--- I2I_imm:0011100-11100---
IADD3_cbuf:010011001100---- IADD3_reg:010111001100---- IADD_imm:0011100-00010---
ICMP_cr:010010110100---- ICMP_rc:010100110100---- ICMP_reg:010110110100----
IDE:111000111001---- IMNMX_imm:0011100-00100--- IMUL_imm:0011100-00111---
ISCADD_imm:0011100-00011--- ISETP_cbuf:010010110110---- ISETP_reg:010110110110----
ISET_cbuf:010010110101---- ISET_reg:010110110101---- JCAL:111000100010----
JMP:111000100001---- JMX:111000100000---- KIL:111000110011---- LEA_lo_cbuf:010010111101----
LEA_lo_imm:0011011-11010--- LONGJMP:111000110001---- LOP_imm:0011100-01000---
MOV32I:000000010000---- MOV_imm:0011100-10011--- OUT_imm:1111011-11100---
PBK:111000101010---- PCNT:111000101011---- PEXIT:111000100011---- PLONGJMP:111000101000----
POPC_imm:0011100-00001--- PRET:111000100111---- PRMT_cr:010010111100----
PRMT_rc:010100111100---- PRMT_reg:010110111100---- R2P_imm:0011100-11110---
RAM:111000111000---- RET:111000110010---- RRO_imm:0011100-10010--- RTT:111000110110----
SAM:111000110111---- SEL_imm:0011100-10100--- SETCRSPTR:111000101110----
SETLMEMBASE:111000101111---- SHF_l_imm:0011011-11111--- SHF_r_imm:0011100-11111---
SHL_imm:0011100-01001--- SHR_imm:0011100-00101--- SSY:111000101001---- CCTL:11101111011-----
CCTLL:11101111100----- DFMA_imm:0011011-0111---- DSETP_imm:0011011-1000----
FCMP_imm:0011011-1010---- FSETP_imm:0011011-1011---- IADD3_imm:0011100-1100----
ICMP_imm:0011011-0100---- ISETP_imm:0011011-0110---- ISET_imm:0011011-0101----
PRMT_imm:0011011-1100---- SULD:11101011000----- SURED:11101011010----- SUST:11101011001-----
TEX_b:1101111010------ TLD4_b:1101111011------ TXD:1101111000------ TXD_b:1101111001------
XMAD_reg:0101101100------ DSET_cbuf:010010010------- DSET_reg:010110010-------
FFMA_cr:010010011------- FFMA_rc:010100011------- FFMA_reg:010110011-------
IMADSP_cr:010010101------- IMADSP_rc:010100101------- IMADSP_reg:010110101-------
IMAD_cr:010010100------- IMAD_rc:010100100------- IMAD_reg:010110100-------
SUATOM:111010100------- SUATOM_cas:111010101------- TLD4S:11011111-0------
VABSDIFF4:010100000------- XMAD_imm:0011011-00------ XMAD_rc:010100010-------
ATOM:11101101-------- ATOMS:11101100-------- ATOMS_cas:11101110--------
DSET_imm:0011001-0------- FFMA_imm:0011001-1------- FMUL32I:00011110--------
FSET_cbuf:01001000-------- FSET_reg:01011000-------- HADD2_cbuf:0111101-1-------
HADD2_imm:0111101-0------- HMUL2_cbuf:0111100-1------- HMUL2_imm:0111100-0-------
HSET2_cbuf:0111110-1------- HSET2_imm:0111110-0------- HSETP2_cbuf:0111111-1-------
HSETP2_imm:0111111-0------- IMADSP_imm:0011010-1------- IMAD_imm:0011010-0-------
IMUL32I:00011111-------- IPA:11100000-------- TLD:11011100-------- TLD_b:11011101--------
VABSDIFF:01010100-------- VMAD:01011111-------- VSHL:01010111-------- VSHR:01010110--------
FSET_imm:0011000--------- HADD2_32I:0010110--------- HFMA2_32I:0010100---------
HMUL2_32I:0010101--------- IADD32I:0001110--------- LOP3_cbuf:0000001---------
VMNMX:0011101--------- VSET:0100000--------- XMAD_cr:0100111---------
FADD32I:000010---------- FFMA32I:000011---------- HFMA2_cr:01110---1-------
HFMA2_imm:01110---0------- HFMA2_rc:01100---1------- IMAD32I:100000----------
ISCADD32I:000101---------- LEA_hi_cbuf:000110---------- LOP32I:000001----------
LOP3_imm:001111---------- TEXS:1101-00--------- TLD4:110010---------- TLDS:1101-01---------
VADD:001000---------- TEX:11000----------- LD:100------------- ST:101-------------
"""


class SpkError(Exception):
    """Bad input file, bad CLI combination, or a block that cannot be located."""


def fail(message: str) -> None:
    os.write(2, f"spk_sass: {message}\n".encode())


def note(message: str) -> None:
    print(message)


def fld(raw: int, lo: int, width: int) -> int:
    return (raw >> lo) & ((1 << width) - 1)


def embedded_table() -> dict[str, str]:
    table = {}
    for item in OPCODES.split():
        name, _, bits = item.partition(":")
        table[name] = bits
    return table


def patterns() -> list[tuple[int, int, str]]:
    """(mask, value, mnemonic) sorted by fixed-bit count descending, like Decode()."""
    out = []
    for name, bits in embedded_table().items():
        if len(bits) != 16:
            raise SpkError(f"{name} pattern has {len(bits)} bits, expected 16")
        mask = value = 0
        for char in bits:
            mask <<= 1
            value <<= 1
            if char != "-":          # '0' and '1' are both fixed bits
                mask |= 1
                if char == "1":
                    value |= 1
        out.append((mask, value, name))
    if not out:
        raise SpkError("embedded opcode table is empty")
    out.sort(key=lambda item: bin(item[0]).count("1"), reverse=True)
    return out


def match(table: list[tuple[int, int, str]], raw: int) -> str:
    top = raw >> 48
    for mask, value, name in table:
        if (top & mask) == value:
            return name
    return ""


def reconcile(inc_path: str) -> tuple[int, list[str]]:
    """Compare the embedded table with a maxwell.inc; return (count, diffs)."""
    with open(inc_path, encoding="utf-8") as handle:
        text = handle.read()
    live = {}
    for name, bits in re.findall(r'INST\((\w+),\s*"[^"]+",\s*"([-01 ]+)"\)', text):
        live[name] = bits.replace(" ", "")
    frozen = embedded_table()
    diffs = [f"only in {inc_path}: {name} {live[name]}" for name in sorted(set(live) - set(frozen))]
    diffs += [f"only embedded: {name} {frozen[name]}" for name in sorted(set(frozen) - set(live))]
    diffs += [f"pattern differs: {name} inc={live[name]} embedded={frozen[name]}"
              for name in sorted(set(live) & set(frozen)) if live[name] != frozen[name]]
    return len(live), diffs


# --------------------------------------------------------------- SPK navigation

class Spk:
    """Read-only view of one SPK file: header, program records, descriptor tables."""

    def __init__(self, raw: bytes, path: str):
        self.raw = raw
        self.path = path
        if len(raw) < META or raw[:4] != b"SPK\0":
            raise SpkError(f"{path}: not a SPK file")
        self.programs, self.vs_count, self.ps_count = struct.unpack_from("<3H", raw, 0x0A)
        self.code_bytes, self.code_start = struct.unpack_from("<2I", raw, 0x24)
        if self.code_start < META or self.code_start + self.code_bytes != len(raw):
            raise SpkError(f"{path}: code segment does not cover the file")
        self.tables = {
            "VS": (META + struct.unpack_from("<I", raw, META + 0x0C)[0], self.vs_count),
            "PS": (META + struct.unpack_from("<I", raw, META + 0x10)[0], self.ps_count),
        }
        for kind, (base, count) in self.tables.items():
            if base < META or base + count * DESC_SIZE > len(raw):
                raise SpkError(f"{path}: {kind} descriptor array outside the file")
        self.program_offset = META + 0x4028
        if self.program_offset + self.programs * PROGRAM_SIZE > len(raw):
            raise SpkError(f"{path}: program records outside the file")

    def program(self, index: int) -> dict:
        program = index & 0x7FFFFFFF
        if program >= self.programs:
            raise SpkError(f"program {program} >= {self.programs}")
        entry = self.program_offset + program * PROGRAM_SIZE
        vs_index, ps_index = struct.unpack_from("<2I", self.raw, entry + 0x20)
        return {"program": program, "record_offset": entry,
                "stages": {"VS": self.block("VS", vs_index), "PS": self.block("PS", ps_index)}}

    def block(self, kind: str, index: int) -> dict:
        base, count = self.tables[kind]
        if index >= count:
            raise SpkError(f"{kind} descriptor index {index} >= {count}")
        flags, unknown, code_offset = struct.unpack_from("<3I", self.raw, base + index * DESC_SIZE)
        words = flags >> 12
        if not words:
            raise SpkError(f"{kind} descriptor {index} has zero size")
        block_offset = self.code_start + code_offset
        size_bytes = words * 4
        if block_offset + size_bytes > self.code_start + self.code_bytes:
            raise SpkError(f"{kind} descriptor {index} block outside the code segment")
        return {"kind": kind, "descriptor": index, "flags_size": flags, "unknown": unknown,
                "code_offset": code_offset, "block_offset": block_offset,
                "size_bytes": size_bytes}


# ------------------------------------------------------------- operand summaries

def reg(value: int) -> str:
    return "RZ" if value == 255 else f"R{value}"


def attr_text(first: int, count: int) -> str:
    if ATTR_POSITION_BASE <= first <= 31 and first + count <= 32:
        return f"pos.{COMPONENTS[first - ATTR_POSITION_BASE:first - ATTR_POSITION_BASE + count]}"
    if first < ATTR_GENERIC_BASE or first + count > ATTR_GENERIC_LAST:
        return f"attr[{first}..{first + count - 1}]"
    generic = (first - ATTR_GENERIC_BASE) // 4
    comp = (first - ATTR_GENERIC_BASE) % 4
    return f"v{generic}.{COMPONENTS[comp:comp + count]}"


def cbuf(raw: int) -> str:
    return f"c[{fld(raw, 34, 5)}][0x{fld(raw, 20, 14) * 4:x}]"


def f32(bits: int) -> str:
    value = struct.unpack("<f", struct.pack("<I", bits))[0]
    if value != value or value in (float("inf"), float("-inf")):
        return f"{bits:#x}"
    return f"{value:g}"


def imm20(raw: int) -> str:
    bits = (fld(raw, 20, 19) << 12) | (fld(raw, 56, 1) << 31)
    return f"#0x{bits:08x}({f32(bits)})"


def imm32(raw: int) -> str:
    bits = fld(raw, 20, 32)
    return f"0x{bits:08x}({f32(bits)})"


def src_b(raw: int, kind: str) -> str:
    """Second operand for the reg / cbuf / imm suffix families."""
    if kind == "reg":
        return reg(fld(raw, 20, 8))
    if kind == "cbuf":
        return cbuf(raw)
    return imm20(raw)


def attribute_text(raw: int, store: bool) -> str:
    offset = fld(raw, 20, 10)
    count = SIZES[fld(raw, 47, 2)]
    text = f"{attr_text(offset // 4, count)}{' <- ' if store else ' -> '}{reg(fld(raw, 0, 8))}"
    if offset % 4:
        text += f"(unaligned 0x{offset:x})"
    if fld(raw, 8, 8) != 255:
        text += f" idx={reg(fld(raw, 8, 8))}"
    if fld(raw, 39, 8) != 255:
        text += f" vert={reg(fld(raw, 39, 8))}"
    if fld(raw, 31, 1):
        text += " patch"
    return text


SIZES = {0: 1, 1: 2, 2: 3, 3: 4}
MUFU_OPS = ["cos", "sin", "ex2", "lg2", "rcp", "rsq", "rcp64h", "rsq64h", "sqrt"]
IPA_INTERP = ["pass", "mul", "const", "sc"]
FMUL_SCALE = {0: "", 1: "*0.5", 2: "*0.25", 3: "*0.125", 4: "*8", 5: "*4", 6: "*2"}
BOPS = ("and", "or", "xor")


F2F_OPS = {0: "mov", 3: "pass", 8: "round", 9: "floor", 10: "ceil", 11: "trunc"}
RRO_MODES = ("sin", "ex2")
CMP_OPS = ("f", "lt", "eq", "le", "gt", "ne", "ge", "t")


def summarize(name: str, raw: int) -> str:
    """Operand summary for implemented layouts; '' when the layout is not modelled."""
    if name.endswith("32I"):
        base, suffix = name[:-3], "32I"
    else:
        base, _, suffix = name.partition("_")
    if base == "ALD":
        return attribute_text(raw, False)
    if base == "AST":
        return attribute_text(raw, True)
    if base == "MOV" and suffix == "32I":
        return f"{reg(fld(raw, 0, 8))} = {imm32(raw)}"
    if base == "MOV":
        return f"{reg(fld(raw, 0, 8))} = {src_b(raw, suffix or 'reg')}"
    if base == "FMUL":
        neg = "-" if fld(raw, 48, 1) else ""
        sat = ".sat" if fld(raw, 50, 1) else ""
        scale = FMUL_SCALE.get(fld(raw, 41, 3), f"*sc{fld(raw, 41, 3)}")
        b = imm32(raw) if suffix == "32I" else f"{neg}{src_b(raw, suffix)}"
        return f"{reg(fld(raw, 0, 8))} = {reg(fld(raw, 8, 8))}{scale} * {b}{sat}"
    if base == "FADD":
        neg_a = "-" if fld(raw, 48, 1) else ""
        neg_b = "-" if fld(raw, 45, 1) else ""
        sat = ".sat" if fld(raw, 50, 1) else ""
        b = imm32(raw) if suffix == "32I" else src_b(raw, suffix)
        return f"{reg(fld(raw, 0, 8))} = {neg_a}{reg(fld(raw, 8, 8))} {neg_b}+ {b}{sat}"
    if base == "FFMA":
        neg_b = "-" if fld(raw, 48, 1) else ""
        neg_c = "-" if fld(raw, 49, 1) else ""
        sat = ".sat" if fld(raw, 50, 1) else ""
        if suffix == "32I":
            b, c = imm32(raw), reg(fld(raw, 0, 8))
        elif suffix == "imm":
            b, c = imm20(raw), reg(fld(raw, 39, 8))
        elif suffix == "cr":
            b, c = cbuf(raw), reg(fld(raw, 39, 8))
        elif suffix == "rc":
            b, c = reg(fld(raw, 39, 8)), cbuf(raw)
        else:
            b, c = reg(fld(raw, 20, 8)), reg(fld(raw, 39, 8))
        return (f"{reg(fld(raw, 0, 8))} = {reg(fld(raw, 8, 8))} * {neg_b}{b} "
                f"+ {neg_c}{c}{sat}")
    if base == "FMNMX":
        kind = "max" if fld(raw, 42, 1) else "min"
        neg_a = "-" if fld(raw, 48, 1) else ""
        neg_b = "-" if fld(raw, 45, 1) else ""
        return (f"{reg(fld(raw, 0, 8))} = {kind}({neg_a}{reg(fld(raw, 8, 8))}, "
                f"{neg_b}{src_b(raw, suffix)})")
    if base == "MUFU":
        code = fld(raw, 20, 4)
        op = MUFU_OPS[code] if code < len(MUFU_OPS) else f"op{code}"
        src = reg(fld(raw, 8, 8))
        if fld(raw, 46, 1):
            src = f"|{src}|"
        if fld(raw, 48, 1):
            src = f"-{src}"
        return f"{reg(fld(raw, 0, 8))} = {op}({src}){'.sat' if fld(raw, 50, 1) else ''}"
    if base == "IPA":
        return (f"{reg(fld(raw, 0, 8))} = ipa({attr_text(fld(raw, 30, 8), 1)} "
                f"from {reg(fld(raw, 20, 8))}, {IPA_INTERP[fld(raw, 54, 2)]}"
                f"{',sat' if fld(raw, 51, 1) else ''}"
                f"{',idx' if fld(raw, 38, 1) else ''})")
    if base == "TEXS":
        second = "" if fld(raw, 28, 8) == 255 else "." + reg(fld(raw, 28, 8))
        return (f"{reg(fld(raw, 0, 8))}{second} = tex[{fld(raw, 36, 8)}]({reg(fld(raw, 8, 8))})")
    if base == "I2F":
        kind = f"{'s' if fld(raw, 13, 1) else 'u'}{8 << fld(raw, 10, 2)}"
        neg = "-" if fld(raw, 45, 1) else ""
        return f"{reg(fld(raw, 0, 8))} = i2f({kind}, {neg}{src_b(raw, suffix)})"
    if base == "F2F":
        op = F2F_OPS.get(fld(raw, 39, 4) & 0x0B, f"op{fld(raw, 39, 4)}")
        return f"{reg(fld(raw, 0, 8))} = f2f.{op}({src_b(raw, suffix)})"
    if base == "RRO":
        return f"{reg(fld(raw, 0, 8))} = rro.{RRO_MODES[fld(raw, 39, 1)]}({src_b(raw, suffix)})"
    if base in ("FSETP", "ISETP"):
        # The 4-bit compare field cannot live in bits 51..48 (opcode pattern there),
        # so it is read from bits 28..31; the name is only a hint, printed with its index.
        cmp_op = CMP_OPS[fld(raw, 28, 4) & 7]
        return (f"P{fld(raw, 3, 3)}/P{fld(raw, 0, 3)} = "
                f"{reg(fld(raw, 8, 8))} {cmp_op}[{fld(raw, 28, 4)}] {src_b(raw, suffix)}"
                f"{f' {BOPS[fld(raw, 45, 2)]} P{fld(raw, 39, 3)}' if fld(raw, 39, 3) != 7 else ''}")
    if base == "EXIT":
        return f"guard={fld(raw, 16, 4)}"
    if base == "KIL":
        return f"kill p{fld(raw, 32, 3)}"
    return ""


# ------------------------------------------------------------------ disassembly

_TABLE: list[tuple[int, int, str]] | None = None


def decode_table() -> list[tuple[int, int, str]]:
    global _TABLE
    if _TABLE is None:
        _TABLE = patterns()
    return _TABLE


def disassemble(raw: bytes, offset: int, limit: int, max_words: int):
    """Yield (file_offset, word, mnemonic, summary) for one instruction area.

    Words at position 0 of each 0x20-byte group are control words: they are not
    opcodes and are printed as ``CTL`` (the recorded-evidence convention).  Stops
    after an unpredicated EXIT (guard field 7), at ``limit``, or after
    ``max_words`` words, whichever comes first.
    """
    table = decode_table()
    exit_seen = False
    words = 0
    while offset + 8 <= limit and words < max_words:
        word = struct.unpack_from("<Q", raw, offset)[0]
        if words % CTL_GROUP_WORDS == 0:
            mnemonic, summary = "CTL", ""
        else:
            mnemonic = match(table, word)
            if mnemonic:
                summary = summarize(mnemonic, word)
            else:
                mnemonic, summary = f"UNKNOWN(0x{word:016x})", ""
            exit_seen = mnemonic == "EXIT" and fld(word, 16, 4) == 7
        yield offset, word, mnemonic, summary
        offset += 8
        words += 1
        if exit_seen:
            return


def emit(raw: bytes, block: dict, label: str, header_size: int, max_words: int) -> bool:
    """Print one block like the recorded evidence; return whether EXIT was reached."""
    start = block["block_offset"] + header_size
    size = block.get("size_bytes")
    limit = block["block_offset"] + size if size else len(raw)
    note(f"== {label} 0x{start:x}")
    exit_end = None
    for offset, word, mnemonic, summary in disassemble(raw, start, limit, max_words):
        note(f"{offset - start:03x} {word:016x} {mnemonic:<15}" + (f"  {summary}" if summary else ""))
        if mnemonic == "EXIT" and fld(word, 16, 4) == 7:
            exit_end = offset + 8
    if exit_end is None:
        note(f"# no unpredicated EXIT before 0x{limit:x} (max_words=0x{max_words:x}); "
             "not claiming a boundary")
        return False
    note(f"bytes through unpredicated EXIT {exit_end - start} "
         f"{hashlib.sha256(raw[start:exit_end]).hexdigest()}")
    return True


def parse_int(text: str) -> int:
    try:
        return int(text, 0)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"not an integer: {text}") from exc


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=DESCRIPTION)
    parser.add_argument("--spk", help="SPK file (extracted .cpu member)")
    parser.add_argument("--program", action="append", type=parse_int, default=[],
                        help="program index; resolves record +0x20/+0x24 to the VS/PS blocks")
    parser.add_argument("--block", action="append", type=parse_int, default=[],
                        help="raw block file offset; use --header-size 0 to pass an instruction-area offset")
    parser.add_argument("--label", action="append", default=[],
                        help="label for --block, in the same order (default block0x...)")
    parser.add_argument("--stage", choices=("both", "vs", "ps"), default="both")
    parser.add_argument("--header-size", type=parse_int, default=HEADER_SIZE,
                        help=f"bytes from block start to the instruction area (default 0x{HEADER_SIZE:x})")
    parser.add_argument("--max-words", type=parse_int, default=DEFAULT_MAX_WORDS)
    parser.add_argument("--reconcile", metavar="MAXWELL.INC",
                        help="check the embedded opcode table against maxwell.inc and exit")
    args = parser.parse_args(argv)

    if args.reconcile:
        count, diffs = reconcile(args.reconcile)
        for line in diffs:
            note(line)
        note(f"reconcile: inc_entries={count} embedded_entries={len(embedded_table())} "
             f"diffs={len(diffs)}")
        return 1 if diffs else 0

    if not args.spk:
        parser.error("--spk is required unless --reconcile is used")
    if not args.program and not args.block:
        parser.error("give --program and/or --block")
    if args.label and len(args.label) != len(args.block):
        parser.error("--label count must match --block count")
    try:
        with open(args.spk, "rb") as handle:
            raw = handle.read()
        spk = Spk(raw, args.spk)
    except (OSError, SpkError) as exc:
        fail(str(exc))
        return 2

    ok = True
    try:
        for index in args.program:
            info = spk.program(index)
            note(f"# program {info['program']} record=0x{info['record_offset']:x}")
            for kind in ("VS", "PS"):
                if args.stage != "both" and args.stage != kind.lower():
                    continue
                block = info["stages"][kind]
                note(f"# {kind} desc={block['descriptor']} flagsSize=0x{block['flags_size']:x} "
                     f"codeOffset=0x{block['code_offset']:x} block=0x{block['block_offset']:x} "
                     f"size={block['size_bytes']}")
                ok &= emit(raw, block, kind, args.header_size, args.max_words)
        for position, offset in enumerate(args.block):
            label = args.label[position] if args.label else f"block0x{offset:x}"
            note(f"# {label} block=0x{offset:x} header=0x{args.header_size:x}")
            ok &= emit(raw, {"block_offset": offset, "size_bytes": len(raw) - offset},
                       label, args.header_size, args.max_words)
    except SpkError as exc:
        fail(str(exc))
        return 2
    return 0 if ok else 3


if __name__ == "__main__":
    raise SystemExit(main())
