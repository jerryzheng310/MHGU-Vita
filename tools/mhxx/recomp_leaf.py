"""One pinned MHXX ARM leaf -> verified MHGURecomp lifter -> C; not a recompiler API.

No upstream generation/build/runtime is used. Generated game code stays under build/.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

# Must precede even the explicit upstream imports (also use python -B).
sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
CODE = ROOT / "references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin"
UPSTREAM = ROOT / "references/MHGURecomp"
SUPPORT = ROOT / "src/platform/vita/recomp-probe"
BUILD = ROOT / "build/recomp-probe"
COMMIT = "341bdba48a4cd870f7d4bd48a5f953543a49e6bf"
CODE_SHA = "961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018"
LEAF_SHA = "b1eced594cc96a167c31742cc8f88b4906dd3e7bd413358208221b09c4bd83f2"
UPSTREAM_SHA = {
    "neon": "1b117bda1879d0da5443f0c04fe4ce17dbdbe0bf826ebd5048f25251d30c9d19",
    "lifter": "ec7ad6e45a8c0f62addb3f931301e64098f9a423de77e835ce78864cbab67124",
}
START, END, OFFSET = 0xAC58F0, 0xAC5908, 0x9C58F0
WORDS = (0xE5901004, 0xE5900008, 0xE3A02000, 0xE0800001, 0xE5402001, 0xE12FFF1E)
BASE, SIZE, MASK, SENTINEL = 0x02000000, 0x1000, 0xF80F0000, 0x03000000
NEGATIVES = ["unregistered", "read_lower_guard", "read_upper_guard", "read_cross_boundary",
             "write_lower_guard", "write_upper_guard", "write_u32_wrap", "odd_lr_unsupported_thumb"]


class Rejected(ValueError):
    """A fail-closed input, interface, memory, or evidence boundary."""


def require(ok: bool, message: str) -> None:
    if not ok:
        raise Rejected(message)


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def dump(path: Path, data: Any) -> None:
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n")


def checked_build(out: Path) -> Path:
    out = out.resolve()
    require(out.is_relative_to(ROOT / "build"), "generated output must stay under project build/")
    out.mkdir(parents=True, exist_ok=True)
    return out


def validate_words(leaf: bytes) -> None:
    require(len(leaf) == 24 and START + len(leaf) == END, "unsupported leaf range")
    words = tuple(int.from_bytes(leaf[i:i+4], "little") for i in range(0, 24, 4))
    require(words == WORDS, "unsupported ARM opcode/mode/condition: exact six-instruction whitelist only")


def verify_sources(code: Path, upstream: Path) -> tuple[bytes, dict[str, Any]]:
    raw = code.read_bytes()
    require(len(raw) == 12996608 and sha(raw) == CODE_SHA, "original code hash/size mismatch")
    leaf = raw[OFFSET:OFFSET+24]
    require(sha(leaf) == LEAF_SHA, "source leaf hash mismatch")
    validate_words(leaf)
    head = subprocess.check_output(["git", "-C", str(upstream), "rev-parse", "HEAD"], text=True).strip()
    require(head == COMMIT, "upstream HEAD mismatch")
    hashes = {}
    for name, expected in UPSTREAM_SHA.items():
        disk = (upstream / "tools" / f"{name}.py").read_bytes()
        blob = subprocess.check_output(["git", "-C", str(upstream), "show", f"{COMMIT}:tools/{name}.py"])
        require(sha(disk) == expected == sha(blob), f"upstream {name} hash mismatch (disk/pinned blob)")
        hashes[name] = expected
    return leaf, {"code_sha256": sha(raw), "code_size": len(raw), "leaf_sha256": sha(leaf),
                  "start": START, "end": END, "file_offset": OFFSET, "upstream_commit": head,
                  "upstream_sha256": hashes}


def lift(leaf: bytes, upstream: Path) -> tuple[list[str], list[dict[str, Any]]]:
    validate_words(leaf)
    # Verify disk/pinned blobs before any import, including a direct call to this function.
    for name, expected in UPSTREAM_SHA.items():
        require(sha((upstream / "tools" / f"{name}.py").read_bytes()) == expected,
                f"upstream {name} hash mismatch before import")
    saved = {n: sys.modules.get(n) for n in ("neon", "lifter")}
    modules: dict[str, Any] = {}
    try:
        for name in ("neon", "lifter"):
            path = (upstream / "tools" / f"{name}.py").resolve()
            spec = importlib.util.spec_from_file_location(name, path)
            require(spec is not None and spec.loader is not None, "explicit import failed")
            assert spec is not None and spec.loader is not None
            module = importlib.util.module_from_spec(spec)
            sys.modules[name] = module  # lifter's sole import resolves to the verified neon.
            spec.loader.exec_module(module)
            require(module.__file__ is not None and Path(module.__file__).resolve() == path, "upstream module shadowing")
            modules[name] = module
        lifter = modules["lifter"].Lifter(leaf, START, START, END)
        body, records = [], []
        for i, word in enumerate(WORDS):
            pc = START + 4*i
            ins = lifter.lift(word, pc)
            validate_insn(ins, i)
            if ins.kind == "op":
                body.append(ins.code)  # Verbatim upstream emission, NOT reconstructed semantics.
            records.append({"pc": pc, "word": word, "kind": ins.kind, "cond": ins.cond,
                            "emitted_sha256": sha(ins.code.encode())})
        return body, records
    finally:
        for name, original in saved.items():
            if original is None:
                sys.modules.pop(name, None)
            else:
                sys.modules[name] = original


def validate_insn(ins: Any, index: int) -> None:
    require(0 <= index < 6, "unsupported instruction index")
    require(ins.kind == ("ret" if index == 5 else "op"), "unsupported lifter kind/retkind")
    require(ins.cond is None and ins.target is None and ins.reads_pc_table is None,
            "unsupported lifter conditional/target/table")
    require(isinstance(ins.code, str) and (ins.code == "" if index == 5 else bool(ins.code)),
            "unsupported lifter code interface")


def fixture(index: int) -> tuple[list[int], int, bytes]:
    b, a = divmod(index, 3)
    buf, n = [(BASE+0x400, 1), (BASE+0xFFC, 4), (BASE+0x500, 32)][b]
    regs = [0x91000000 + 0x010101*i for i in range(15)]
    regs[0], regs[13], regs[14] = BASE+0x100, BASE+0xE00, SENTINEL
    mem = bytearray(b"\xa5" * SIZE)
    mem[0x104:0x108], mem[0x108:0x10C] = n.to_bytes(4, "little"), buf.to_bytes(4, "little")
    return regs, [0, 0xF80F0000, 0xA0050000][a], bytes(mem)


def oracle(leaf: bytes) -> list[dict[str, Any]]:
    from unicorn import (
        UC_ARCH_ARM,
        UC_HOOK_CODE,
        UC_HOOK_MEM_WRITE,
        UC_MODE_ARM,
        UC_PROT_EXEC,
        UC_PROT_READ,
        UC_PROT_WRITE,
    )
    from unicorn import arm_const as arm
    from unicorn.unicorn import Uc, UcError
    result = []
    for i in range(9):
        uc = Uc(UC_ARCH_ARM, UC_MODE_ARM, arm.UC_CPU_ARM_11MPCORE)
        require(uc.ctl_get_cpu_model() == arm.UC_CPU_ARM_11MPCORE, "wrong oracle CPU model")
        uc.mem_map(BASE, SIZE, UC_PROT_READ | UC_PROT_WRITE)
        page = START & ~0xFFF
        uc.mem_map(page, 0x1000, UC_PROT_READ | UC_PROT_EXEC)
        uc.mem_write(START, leaf)  # Original bytes; no patch or skip.
        inputs, apsr, mem = fixture(i)
        uc.mem_write(BASE, mem)
        uc.reg_write(arm.UC_ARM_REG_CPSR, apsr | 0x10)  # ARM user, T=0.
        ids = [getattr(arm, f"UC_ARM_REG_R{r}") for r in range(13)] + [arm.UC_ARM_REG_SP, arm.UC_ARM_REG_LR]
        for reg, value in zip(ids, inputs, strict=True):
            uc.reg_write(reg, value)
        writes: list[dict[str, int]] = []
        steps: list[int] = []

        def on_write(_uc: Any, _access: int, addr: int, size: int, value: int, _data: Any,
                     records: list[dict[str, int]] = writes) -> None:
            records.append({"addr": addr, "size": size, "value": value})

        def on_code(_uc: Any, pc: int, _size: int, _data: Any, records: list[int] = steps) -> None:
            records.append(pc)

        uc.hook_add(UC_HOOK_MEM_WRITE, on_write)
        uc.hook_add(UC_HOOK_CODE, on_code)
        uc.emu_start(START, SENTINEL, count=16)
        cpsr = uc.reg_read(arm.UC_ARM_REG_CPSR)
        guards = []
        for guard in (BASE-0x1000, BASE+SIZE):
            try:
                uc.mem_read(guard, 1)
            except UcError:
                guards.append({"address": guard, "unmapped": True})
            else:
                raise Rejected("oracle guard unexpectedly mapped")
        require(steps == list(range(START, END, 4)), "oracle did not execute exact six instructions")
        require(uc.mem_read(START, 24) == leaf, "original code modified")
        result.append({"id": i, "input_r": inputs, "input_apsr": apsr, "input_memory": mem.hex(),
                       "r": [uc.reg_read(r) for r in ids], "apsr": cpsr & MASK,
                       "memory": bytes(uc.mem_read(BASE, SIZE)).hex(), "writes": writes,
                       "return": {"kind": "NormalReturn", "target": uc.reg_read(arm.UC_ARM_REG_PC),
                                  "t": (cpsr >> 5) & 1}, "guards": guards, "steps": steps,
                       "cpu_model": uc.ctl_get_cpu_model(), "cpsr": cpsr})
    return result


def render_emitted(body: list[str]) -> str:
    notice = (SUPPORT / "NOTICE").read_text()
    generated = "/*\n" + notice + "*/\n#include \"leaf_adapter.h\"\n"
    generated += "__attribute__((noinline)) Result execute_leaf(Cpu *c, Memory *m) {\n"
    generated += "Result out = {MemoryFault, 0, 0};\nm->fault=0; m->write_count=0;\n"
    generated += "if (c->r[14] & 1u) { out.kind=UnsupportedThumb; return out; }\n"
    generated += "if (setjmp(m->escape)) return out;\n"
    generated += "#define LD32(a) checked_ld32(m, (uint32_t)(a))\n#define ST8(a,v) checked_st8(m, (uint32_t)(a), (uint32_t)(v))\n"
    generated += "\n".join(body) + "\n"
    generated += "#undef LD32\n#undef ST8\nout.kind=NormalReturn; out.target=c->r[14]&~1u; out.t=0; return out;\n}\n"
    return generated


def generate(code: Path, upstream: Path, out: Path) -> dict[str, Any]:
    leaf, source = verify_sources(code, upstream)
    body, operations = lift(leaf, upstream)
    refs = oracle(leaf)
    out = checked_build(out)
    generated = render_emitted(body)
    (out / "leaf_generated.c").write_text(generated)
    # Vita expected values come from this independent Unicorn execution, never the C under test.
    h = "/* Synthetic fixture outputs captured from original-byte Unicorn ARM11 execution. */\n#include <stdint.h>\n"
    h += "const uint32_t oracle_r[9][15]={" + ",".join("{"+",".join(f"{r}u" for r in v["r"])+"}" for v in refs) + "};\n"
    for name, vals in (("oracle_apsr", [v["apsr"] for v in refs]),
                       ("oracle_target", [v["return"]["target"] for v in refs]),
                       ("oracle_t", [v["return"]["t"] for v in refs]),
                       ("oracle_write_addr", [v["writes"][0]["addr"] for v in refs])):
        h += f"const uint32_t {name}[9]={{" + ",".join(f"{x}u" for x in vals) + "};\n"
    h += "const uint8_t oracle_memory[9][4096]={" + ",".join("{"+",".join(str(b) for b in bytes.fromhex(v["memory"]))+"}" for v in refs) + "};\n"
    (out / "oracle_expected.c").write_text(h)
    dump(out / "oracle.json", refs)
    manifest = {"schema": 1, "scope": "opaque six-instruction ARM leaf only", "source": source,
                "operations": operations, "device_status": "DevicePending", "acceptedBootChanged": False,
                "generated_sha256": sha(generated.encode()), "oracle_expected_sha256": sha(h.encode()),
                "oracle_sha256": sha((out / "oracle.json").read_bytes())}
    dump(out / "manifest.json", manifest)
    return manifest


def validate_host(host: dict[str, Any], refs: list[dict[str, Any]]) -> list[dict[str, Any]]:
    require(host.get("suite_pass") is True, "C fixture suite failed")
    require(len(host["cases"]) == len(refs) == 9, "need exactly nine cross-product vectors")
    checks = []
    for got, ref in zip(host["cases"], refs, strict=True):
        fields = ["id", "input_r", "input_apsr", "input_memory", "r", "memory", "writes", "return"]
        for name in fields:
            require(got[name] == ref[name], f"vector {ref['id']} mismatch: {name}")
        require(got["apsr"] & MASK == ref["apsr"], "APSR mismatch")
        require(len(got["r"]) == 15 and len(bytes.fromhex(got["memory"])) == SIZE, "incomplete state")
        require(got["fault"] == 0 and got["fixture_pass"] is True, "C fault/fixture failure")
        require(len(ref["writes"]) == 1 and ref["writes"][0]["size"] == 1 and ref["writes"][0]["value"] == 0,
                "expected exactly one ST8 zero")
        regs, apsr, before = fixture(ref["id"])
        buf = int.from_bytes(before[0x108:0x10C], "little")
        n = int.from_bytes(before[0x104:0x108], "little")
        expected = regs.copy()
        expected[:3] = [((buf+n) & 0xFFFFFFFF), n, 0]
        memory = bytearray(before)
        memory[buf+n-1-BASE] = 0
        require(ref["input_r"] == regs and ref["input_apsr"] == apsr and ref["input_memory"] == before.hex(),
                "independent fixture mismatch")
        require(ref["r"] == expected and ref["apsr"] == apsr & MASK and ref["memory"] == memory.hex(),
                "oracle violates narrow ABI/full-window contract")
        require(ref["writes"] == [{"addr": buf+n-1, "size": 1, "value": 0}], "write-set contract mismatch")
        require(ref["return"] == {"kind": "NormalReturn", "target": regs[14] & ~1, "t": 0}, "actual PC/T mismatch")
        require(ref["guards"] == [{"address": BASE-0x1000, "unmapped": True},
                                  {"address": BASE+SIZE, "unmapped": True}], "guard validation missing")
        require(ref["steps"] == list(range(START, END, 4)) and ref["cpu_model"] == 6, "oracle execution evidence missing")
        checks.append({"id": ref["id"], "r0_r14": True, "apsr_mask": MASK, "apsr_match": True,
                       "full_window_bytes": SIZE, "memory_match": True, "write_set_match": True,
                       "guard_pages_unmapped": True, "pc_t_match": True, "unchanged_registers_match": True})
    require([v["name"] for v in host["negative"]] == NEGATIVES, "negative coverage missing")
    for i, negative in enumerate(host["negative"]):
        require(negative == {"name": NEGATIVES[i], "kind": "UnsupportedThumb" if i == 7 else "MemoryFault",
                             "writes": 0, "memory_unchanged": True, "pass": True}, "negative failed or side effects")
    return checks


def support_hashes() -> dict[str, str]:
    files = [Path(__file__), *[SUPPORT / n for n in
             ("leaf_adapter.h", "leaf_adapter.c", "fixtures.c", "host_main.c", "main.c", "NOTICE", "Makefile")]]
    return {str(p.relative_to(ROOT)): sha(p.read_bytes()) for p in files}


def test(code: Path, upstream: Path, out: Path) -> None:
    manifest = generate(code, upstream, out)
    out = out.resolve()
    command = ["cc", "-std=c11", "-O2", "-fno-lto", "-Wall", "-Wextra", "-Werror",
               "-I"+str(SUPPORT), "-I"+str(out), str(out / "leaf_generated.c"), str(out / "oracle_expected.c"),
               *[str(SUPPORT / n) for n in ("leaf_adapter.c", "fixtures.c", "host_main.c")],
               "-o", str(out / "leaf-host")]
    print("+", " ".join(command), flush=True)
    subprocess.run(command, check=True)
    run = subprocess.run([str(out / "leaf-host")], check=False, capture_output=True, text=True)
    (out / "host.json").write_text(run.stdout)
    (out / "host-stderr.txt").write_text(run.stderr)
    require(run.returncode == 0, f"host C exit {run.returncode}: {run.stderr}")
    host = json.loads(run.stdout)
    refs = json.loads((out / "oracle.json").read_text())
    checks = validate_host(host, refs)
    manifest.update({"host_status": "Passed", "host_command": command, "host_exit": run.returncode,
                     "checks": checks, "negative": host["negative"], "support_sha256": support_hashes(),
                     "host_sha256": sha((out / "host.json").read_bytes()),
                     "host_executable_sha256": sha((out / "leaf-host").read_bytes())})
    dump(out / "manifest.json", manifest)
    print("PASS: 9 original-byte ARM11 vs compiled lifter vectors; all r0..r14/APSR/4K/write/guard/PC/T; 8 C negatives")


def validate(code: Path, upstream: Path, out: Path) -> None:
    leaf, source = verify_sources(code, upstream)
    manifest = json.loads((out / "manifest.json").read_text())
    require(manifest["source"] == source, "manifest source mismatch")
    require(manifest["support_sha256"] == support_hashes(), "adapter/frontend dependency changed; regenerate")
    for name, key in (("leaf_generated.c", "generated_sha256"), ("oracle_expected.c", "oracle_expected_sha256"),
                      ("oracle.json", "oracle_sha256"), ("host.json", "host_sha256"),
                      ("leaf-host", "host_executable_sha256")):
        require(sha((out / name).read_bytes()) == manifest[key], f"artifact changed: {name}")
    body, operations = lift(leaf, upstream)
    require(manifest["operations"] == operations, "lifter operation provenance mismatch")
    require((out / "leaf_generated.c").read_text() == render_emitted(body),
            "generated body does not equal pinned lifter emission")
    refs = json.loads((out / "oracle.json").read_text())
    require(refs == oracle(leaf), "independent re-execution of original oracle differs")
    replay = subprocess.run([str((out / "leaf-host").resolve())], check=False, capture_output=True, text=True)
    require(replay.returncode == 0 and replay.stdout == (out / "host.json").read_text(),
            "compiled C replay differs from captured host report")
    require(manifest["checks"] == validate_host(json.loads((out / "host.json").read_text()), refs), "manifest checks mismatch")
    require(manifest["host_status"] == "Passed" and manifest["device_status"] == "DevicePending"
            and manifest["acceptedBootChanged"] is False, "status scope mismatch")
    print("PASS: independent manifest validator; pinned sources/dependencies/artifact hashes + fresh Unicorn oracle + all fields")


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("action", choices=("generate", "test", "validate"))
    p.add_argument("--code", type=Path, default=CODE, help="read-only original .code path")
    p.add_argument("--upstream", type=Path, default=UPSTREAM, help="read-only pinned upstream path")
    p.add_argument("--out", type=Path, default=BUILD)
    args = p.parse_args()
    try:
        if args.action == "generate":
            generate(args.code, args.upstream, args.out)
            print("Generated verified lifter body + independent Unicorn fixture oracle under build/ only")
        elif args.action == "test":
            test(args.code, args.upstream, args.out)
        else:
            validate(args.code, args.upstream, args.out)
    except (Rejected, OSError, subprocess.CalledProcessError, KeyError, ValueError) as exc:
        print(f"REJECT: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
