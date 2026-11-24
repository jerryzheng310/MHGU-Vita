"""Build the project-owned offline GXM shaders for the title glyph (TGPUParticle) draw.

This is the glyph counterpart of tools/vita/build_title_gui_gxp.py.  It takes the two tracked
Cg sources, runs the local SceShaccCg host adapter once per stage, verifies the resulting GXP
container and the reflection contract this project's caller ABI depends on, and writes an
isolated output directory containing only the two .gxp files and manifest.json.  An optional
header is written exclusively and is never allowed to overwrite an existing file.

The reflection contract is stricter than a size check, because title_frame_draw_glyph uploads
the two vertex constant blocks verbatim into one reserved default uniform buffer:

  u_particle   float4[3]   reflected at float slot 0    ->  48 bytes = CBGPUParticleTex
  u_view_proj  float4[27]  reflected at float slot 12   -> 432 bytes = CBViewProjection
  VS default uniform block                              -> 480 bytes, exactly
  u_hdr        float4      reflected at float slot 0    ->  16 bytes = CBHDRFactor
  PS default uniform block                              ->  16 bytes, exactly

With those registers the uploaded bytes land at the same bank offsets the original shader read
(c3 = CBGPUParticleTex, c4 = CBViewProjection, PS c3[0x0] = CBHDRFactor), so the caller does not
need to repack anything.  A drift in either register, element count or default-block size is a
refusal, not a warning.

The tool embeds no Switch shader bytecode and no original resource bytes.  It does not claim a
device binding: the shader comments name the uniforms a caller must supply per draw.

Example:
  python3 -B tools/vita/build_title_glyph_gxp.py \\
      --compiler /root/test/WineVita/toolchains/shacc_host.py \\
      --out build/native-title-v243/title-glyph-gxp-v1 \\
      --header src/platform/vita/title_glyph_gxp.h

A failed build keeps the new output directory and any partial .gxp files, plus a failure
manifest, for inspection.  The header is written only after both stages compiled and passed the
reflection checks.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import platform
import re
import struct
import subprocess
from pathlib import Path
from typing import Any

SCHEMA = "mhgu-vita-title-glyph-gxp/1"
TOOL_VERSION = "1.0.0"
HEADER_GUARD = "MHGU_VITA_TITLE_GLYPH_GXP_H"

# One entry per float uniform: declared components, declared array elements (None for a scalar
# uniform), the float slot GXP reflection must report, and the float count the uniform occupies
# (= components * elements).  Four times that float count is the byte block the caller uploads
# verbatim, so this table is also the upload contract.
STAGES: tuple[dict[str, Any], ...] = (
    {
        "stage": "vertex",
        "source": "title_glyph_v.cg",
        "gxp": "title_glyph_v.gxp",
        "symbol": "title_glyph_v_gxp",
        "attributes": ("in_pos", "in_color", "in_sprite", "in_corner"),
        "float_uniforms": {
            "u_particle": {"components": 4, "elements": 3, "register": 0, "floats": 12},
            "u_view_proj": {"components": 4, "elements": 27, "register": 12, "floats": 108},
        },
        "samplers": (),
        "default_uniform_bytes": 480,
    },
    {
        "stage": "fragment",
        "source": "title_glyph_f.cg",
        "gxp": "title_glyph_f.gxp",
        "symbol": "title_glyph_f_gxp",
        "attributes": (),
        "float_uniforms": {
            "u_hdr": {"components": 4, "elements": 1, "register": 0, "floats": 4},
        },
        "samplers": ("tex",),
        "default_uniform_bytes": 16,
    },
)

# Source-level declarations the caller's ABI relies on.  GXP reflection reports a vec4 slot for
# a scalar or vector uniform, so the declaration is the only place the source contract is
# written down; checking it keeps "the uploaded block equals the declared block" explicit.
UNIFORM_DECLARATIONS: dict[str, dict[str, tuple[str, int | None]]] = {
    "vertex": {
        "u_particle": ("float4", 3),
        "u_view_proj": ("float4", 27),
    },
    "fragment": {
        "tex": ("sampler2D", None),
        "u_hdr": ("float4", None),
    },
}

SIGNATURE_PATTERNS: dict[str, tuple[tuple[str, str], ...]] = {
    "vertex": (
        (r"\bfloat3\s+in_pos\s*:\s*POSITION\b", "in_pos float3 POSITION"),
        (r"\bfloat4\s+in_color\s*:\s*COLOR0\b", "in_color float4 COLOR0"),
        (
            r"\bfloat4\s+in_sprite\s*:\s*TEXCOORD0\b",
            "in_sprite float4 TEXCOORD0 (IA R16G16B16A16_UINT at offset 16)",
        ),
        (
            r"\bfloat2\s+in_corner\s*:\s*TEXCOORD1\b",
            "in_corner float2 TEXCOORD1 (IA R16G16_SNORM at offset 24)",
        ),
        (r"\bfloat4\s+out_pos\s*:\s*POSITION\b", "out_pos float4 POSITION"),
        (r"\bfloat2\s+out_uv\s*:\s*TEXCOORD0\b", "out_uv float2 TEXCOORD0"),
        (r"\bfloat4\s+out_color\s*:\s*TEXCOORD1\b", "out_color float4 TEXCOORD1"),
    ),
    "fragment": (
        (r"\bfloat2\s+in_uv\s*:\s*TEXCOORD0\b", "in_uv float2 TEXCOORD0"),
        (r"\bfloat4\s+in_color\s*:\s*TEXCOORD1\b", "in_color float4 TEXCOORD1"),
        (r"\bfloat4\s+out_color\s*:\s*COLOR\b", "out_color float4 COLOR"),
    ),
}

UNIFORM_RE = re.compile(
    r"\buniform\s+(?P<type>[A-Za-z_]\w*(?:\s+[A-Za-z_]\w*)?)\s+"
    r"(?P<name>[A-Za-z_]\w*)(?:\s*\[\s*(?P<count>\d+)\s*\])?"
)
PARAM_NAME_RE = re.compile(r"[A-Za-z_]\w*(?:\[\d+\])?")
ARRAY_SUFFIX_RE = re.compile(r"\[\d+\]$")


class BuildError(Exception):
    """A deterministic refusal, not a partial success."""


def python_executable() -> str:
    # /proc/self/exe is the actual interpreter running this tracked tool on the Linux build
    # host; the fallback keeps --help working on other hosts.
    proc_exe = Path("/proc/self/exe")
    if proc_exe.exists():
        return str(proc_exe.resolve())
    return "python3"


def write_stderr(message: str) -> None:
    os.write(2, (message + "\n").encode("utf-8", "backslashreplace"))


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def display_path(path: Path, root: Path) -> str:
    resolved = path.resolve()
    try:
        return resolved.relative_to(root).as_posix()
    except ValueError:
        return resolved.as_posix()


def repo_root() -> Path:
    return Path(__file__).resolve().parents[2]


def is_within(path: Path, parent: Path) -> bool:
    try:
        path.resolve().relative_to(parent.resolve())
        return True
    except ValueError:
        return False


def strip_cg_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", " ", text)


def check_source_contract(stage: str, text: str) -> None:
    code = strip_cg_comments(text)
    errors: list[str] = []

    declarations: dict[str, tuple[str, int | None]] = {}
    for match in UNIFORM_RE.finditer(code):
        name = match.group("name")
        if name in declarations:
            errors.append(f"duplicate uniform declaration {name}")
            continue
        count = match.group("count")
        declarations[name] = (match.group("type"), int(count) if count else None)

    expected = UNIFORM_DECLARATIONS[stage]
    for name, (ctype, count) in expected.items():
        if name not in declarations:
            errors.append(f"missing uniform declaration {name}")
            continue
        actual_type, actual_count = declarations[name]
        if actual_type != ctype or actual_count != count:
            errors.append(
                f"uniform {name} declared as"
                f" {actual_type}{'[' + str(actual_count) + ']' if actual_count else ''},"
                f" expected {ctype}{'[' + str(count) + ']' if count else ''}"
            )
    for name in sorted(set(declarations) - set(expected)):
        errors.append(f"unexpected uniform declaration {name}")

    for pattern, description in SIGNATURE_PATTERNS[stage]:
        if re.search(pattern, code) is None:
            errors.append(f"missing signature contract: {description}")

    if errors:
        raise BuildError("; ".join(errors))


def _read_u32(data: bytes, offset: int) -> int:
    if offset < 0 or offset + 4 > len(data):
        raise BuildError(f"GXP is truncated at offset {offset:#x}")
    return struct.unpack_from("<I", data, offset)[0]


def parse_gxp(data: bytes) -> dict[str, Any]:
    if len(data) < 0x68:
        raise BuildError(f"GXP is too short ({len(data)} bytes)")
    if data[:4] != b"GXP\0":
        raise BuildError("GXP magic is missing")

    # gxp_writer.cpp stores the stage flag at kOffFlags (0x14), not 0x1c (texunit0);
    # kFragmentFlag is bit 0, so the exact stage bit is bit 0 of the +0x14 word.
    stage_flags = _read_u32(data, 0x14) & 1
    count = _read_u32(data, 0x24)
    table_relative = _read_u32(data, 0x28)
    if count > 256:
        raise BuildError(f"GXP parameter count is unreasonable ({count})")
    table = 0x28 + table_relative
    if table < 0x68 or table + 16 * count > len(data):
        raise BuildError(
            f"GXP parameter table is out of bounds (count={count},"
            f" table={table:#x}, file={len(data)} bytes)"
        )

    params: list[dict[str, Any]] = []
    for index in range(count):
        entry = table + 16 * index
        name_offset, kind, width, semantic, flags, elements, register = (
            struct.unpack_from("<iBBBBII", data, entry)
        )
        name_start = entry + name_offset
        if name_start < entry or name_start >= len(data):
            raise BuildError(f"GXP parameter {index} has an invalid name offset")
        name_end = data.find(b"\0", name_start)
        if name_end < 0:
            raise BuildError(f"GXP parameter {index} name is unterminated")
        try:
            name = data[name_start:name_end].decode("ascii")
        except UnicodeDecodeError as exc:
            raise BuildError(f"GXP parameter {index} name is not ASCII") from exc
        if PARAM_NAME_RE.fullmatch(name) is None:
            raise BuildError(f"GXP parameter {index} has an invalid name {name!r}")
        if elements == 0 or elements > 1024:
            raise BuildError(f"GXP parameter {name} has invalid element count")
        width_components = width & 0x0F
        if width_components == 0:
            raise BuildError(f"GXP parameter {name} has zero register width")
        params.append(
            {
                "name": name,
                "kind": kind,
                "kind_nibble": kind & 0x0F,
                "width": width,
                "width_components": width_components,
                "semantic": semantic,
                "flags": flags,
                "elements": elements,
                "slot_components": width_components * elements,
                "register": register,
            }
        )

    return {
        "magic": "GXP",
        "version_hex": data[4:8].hex(),
        "stage_flags": stage_flags,
        "parameter_count": count,
        "parameter_table_offset": table,
        "default_uniform_bytes": 4 * _read_u32(data, 0x64),
        "logical_size_bytes": _read_u32(data, 8),
        "params": params,
    }


def verify_gxp_contract(
    stage: str, spec: dict[str, Any], header: dict[str, Any]
) -> None:
    expected_bit = 0 if stage == "vertex" else 1
    if (header["stage_flags"] & 1) != expected_bit:
        raise BuildError(
            f"GXP stage flags {header['stage_flags']:#x} do not encode {stage}"
        )

    params: list[dict[str, Any]] = header["params"]
    by_base: dict[str, list[dict[str, Any]]] = {}
    for param in params:
        base = ARRAY_SUFFIX_RE.sub("", param["name"])
        by_base.setdefault(base, []).append(param)

    errors: list[str] = []
    allowed = (
        set(spec["attributes"]) | set(spec["float_uniforms"]) | set(spec["samplers"])
    )
    for name in sorted(set(by_base) - allowed):
        errors.append(f"unexpected GXP parameter {name}")

    for name in spec["attributes"]:
        records = by_base.get(name, [])
        if len(records) != 1:
            errors.append(f"attribute {name} has {len(records)} reflection records")
            continue
        record = records[0]
        if record["kind_nibble"] != 0:
            errors.append(f"attribute {name} is not kind 0 (got {record['kind']})")
        if record["elements"] != 1:
            errors.append(f"attribute {name} is not scalar (elements)")
        if record["width_components"] != 4:
            errors.append(
                f"attribute {name} reflection slot is not vec4"
                f" (width={record['width_components']})"
            )

    for name, contract in spec["float_uniforms"].items():
        records = by_base.get(name, [])
        if len(records) != 1:
            errors.append(f"uniform {name} has {len(records)} reflection records")
            continue
        record = records[0]
        if record["kind_nibble"] != 1:
            errors.append(f"uniform {name} is not kind 1 (got {record['kind']})")
        if record["width_components"] != contract["components"]:
            errors.append(
                f"uniform {name} reflects {record['width_components']} components,"
                f" expected {contract['components']}"
            )
        if record["elements"] != contract["elements"]:
            errors.append(
                f"uniform {name} reflects {record['elements']} elements,"
                f" expected {contract['elements']}"
            )
        if record["register"] != contract["register"]:
            errors.append(
                f"uniform {name} reflects float slot {record['register']},"
                f" expected {contract['register']}"
            )
        if record["slot_components"] != contract["floats"]:
            errors.append(
                f"uniform {name} covers {record['slot_components']} floats,"
                f" expected {contract['floats']}"
            )
        end = record["register"] + record["slot_components"]
        if end * 4 > header["default_uniform_bytes"]:
            errors.append(
                f"uniform {name} spans to byte {end * 4} outside the default block"
                f" ({header['default_uniform_bytes']} bytes)"
            )

    for name in spec["samplers"]:
        records = by_base.get(name, [])
        if len(records) != 1:
            errors.append(f"sampler {name} has {len(records)} reflection records")
            continue
        record = records[0]
        if record["kind_nibble"] != 2:
            errors.append(f"sampler {name} is not kind 2 (got {record['kind']})")
        if record["elements"] != 1:
            errors.append(f"sampler {name} is not scalar (elements)")
        if record["register"] != 0:
            errors.append(f"sampler {name} reflects unit {record['register']}, want 0")

    # Exact, not minimum: the caller uploads the original constant blocks verbatim into this
    # one reserved buffer, so a larger block would mean bytes the caller never writes and a
    # smaller one would mean an upload that does not fit.
    if header["default_uniform_bytes"] != spec["default_uniform_bytes"]:
        errors.append(
            f"GXP default uniform block is {header['default_uniform_bytes']} bytes,"
            f" expected exactly {spec['default_uniform_bytes']}"
        )

    if errors:
        raise BuildError("; ".join(errors))


def parse_compiler_stdout(stdout: str) -> tuple[str | None, dict[str, Any] | None]:
    version: str | None = None
    for line in stdout.splitlines():
        if line.strip().startswith("SceShaccCg"):
            version = line.strip()
            break
    payload: dict[str, Any] | None = None
    brace = stdout.find("{")
    if brace >= 0:
        try:
            parsed = json.loads(stdout[brace:])
        except json.JSONDecodeError:
            parsed = None
        if isinstance(parsed, dict):
            payload = parsed
    return version, payload


def run_compiler(
    compiler: Path,
    source: Path,
    stage: str,
    gxp_path: Path,
    root: Path,
    timeout: float | None,
) -> dict[str, Any]:
    command = [
        python_executable(),
        "-B",
        str(compiler),
        str(source),
        "--stage",
        stage,
        "--out",
        str(gxp_path),
    ]
    environment = os.environ.copy()
    environment["PYTHONDONTWRITEBYTECODE"] = "1"
    try:
        completed = subprocess.run(
            command,
            cwd=str(root),
            env=environment,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            timeout=timeout,
            check=False,
        )
    except FileNotFoundError as exc:
        raise BuildError(f"compiler not found: {compiler}") from exc
    except subprocess.TimeoutExpired as exc:
        raise BuildError(f"compiler timed out after {timeout} seconds") from exc

    version, payload = parse_compiler_stdout(completed.stdout)
    if completed.returncode != 0:
        detail = (completed.stderr or completed.stdout).strip()
        raise BuildError(
            f"compiler exited {completed.returncode}"
            + (f": {detail[-2000:]}" if detail else "")
        )
    if version is None or not version.startswith("SceShaccCg"):
        raise BuildError("compiler did not report a SceShaccCg version")
    if payload is None:
        raise BuildError("compiler stdout did not contain the expected JSON result")
    if not gxp_path.is_file():
        raise BuildError("compiler produced no GXP file")

    return {
        "command": command,
        "compiler_version": version,
        "reported_bytes": payload.get("bytes"),
        "diagnostics": payload.get("diagnostics"),
    }


def compile_stage(
    spec: dict[str, Any],
    compiler: Path,
    root: Path,
    source_dir: Path,
    out_dir: Path,
    result: dict[str, Any],
    timeout: float | None,
) -> None:
    source = (source_dir / spec["source"]).resolve()
    if not source.is_file():
        raise BuildError(f"source file not found: {source}")
    result["source"] = display_path(source, root)
    try:
        source_bytes = source.read_bytes()
        source_text = source_bytes.decode("utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        raise BuildError(f"could not read source {source}: {exc}") from exc
    result["source_sha256"] = sha256_bytes(source_bytes)
    result["declared_uniforms"] = UNIFORM_DECLARATIONS[spec["stage"]]
    result["uniform_contract"] = spec["float_uniforms"]
    check_source_contract(spec["stage"], source_text)

    gxp_path = out_dir / spec["gxp"]
    compiler_result = run_compiler(
        compiler,
        source,
        spec["stage"],
        gxp_path,
        root,
        timeout,
    )
    if sha256_file(source) != result["source_sha256"]:
        raise BuildError(f"source changed while compiling: {source}")
    result.update(
        {
            "command": compiler_result["command"],
            "compiler_version": compiler_result["compiler_version"],
            "reported_bytes": compiler_result["reported_bytes"],
            "diagnostics": compiler_result["diagnostics"],
        }
    )

    data = gxp_path.read_bytes()
    result["gxp_sha256"] = sha256_bytes(data)
    result["gxp_bytes"] = len(data)
    if result["reported_bytes"] != len(data):
        raise BuildError(
            f"compiler reported {result['reported_bytes']} bytes but wrote {len(data)}"
        )

    header = parse_gxp(data)
    result["gxp_version_hex"] = header["version_hex"]
    result["gxp_stage_flags"] = header["stage_flags"]
    result["gxp_logical_size_bytes"] = header["logical_size_bytes"]
    result["default_uniform_bytes"] = header["default_uniform_bytes"]
    result["params"] = header["params"]
    verify_gxp_contract(spec["stage"], spec, header)

    result["status"] = "ok"
    result["_gxp_data"] = data


def public_result(result: dict[str, Any]) -> dict[str, Any]:
    return {key: value for key, value in result.items() if not key.startswith("_")}


def render_header(results: list[dict[str, Any]]) -> str:
    lines = [
        "/* Offline SceShaccCg 3.0; project-owned title glyph (TGPUParticle) sources.",
        " * Generated by tools/vita/build_title_glyph_gxp.py; do not edit.",
        " * No Switch shader bytecode or original resource bytes are embedded. */",
        f"#ifndef {HEADER_GUARD}",
        f"#define {HEADER_GUARD}",
        "",
    ]
    for result in results:
        data: bytes = result["_gxp_data"]
        lines.append(f"/* {result['source']} SHA-256 {result['source_sha256']}")
        lines.append(
            f" * GXP SHA-256 {result['gxp_sha256']},"
            f" default uniform block {result['default_uniform_bytes']} bytes */"
        )
        lines.append(
            "static const unsigned char"
            f" {result['symbol']}[] __attribute__((aligned(16))) = {{"
        )
        for offset in range(0, len(data), 12):
            chunk = ", ".join(f"0x{value:02x}" for value in data[offset : offset + 12])
            lines.append(f"    {chunk},")
        lines.append("};")
        lines.append("")
    lines.append(f"#endif /* {HEADER_GUARD} */")
    return "\n".join(lines) + "\n"


def write_exclusive(path: Path, data: bytes) -> None:
    # O_EXCL is the overwrite guard; a partial file is intentionally retained for diagnosis if
    # the write itself fails.
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL
    descriptor = os.open(path, flags, 0o644)
    with os.fdopen(descriptor, "wb") as handle:
        handle.write(data)


def write_manifest(out_dir: Path, manifest: dict[str, Any]) -> None:
    path = out_dir / "manifest.json"
    text = json.dumps(manifest, indent=2, sort_keys=True) + "\n"
    write_exclusive(path, text.encode("utf-8"))


def build(args: argparse.Namespace) -> dict[str, Any]:
    root = repo_root()
    source_dir = (
        args.source_dir.resolve()
        if args.source_dir is not None
        else root / "src" / "platform" / "vita" / "shaders"
    )
    compiler = args.compiler.resolve()
    out_dir = args.out.resolve()
    header = args.header.resolve() if args.header is not None else None

    if not compiler.is_file():
        raise BuildError(f"compiler not found: {compiler}")
    for spec in STAGES:
        source = source_dir / spec["source"]
        if not source.is_file():
            raise BuildError(f"source file not found: {source}")
    if out_dir.exists():
        raise BuildError(f"output directory already exists: {out_dir}")
    if header is not None:
        if os.path.lexists(header):
            raise BuildError(f"header already exists, refusing to overwrite: {header}")
        if is_within(header, out_dir):
            raise BuildError("header must not be inside the isolated output directory")

    try:
        compiler_sha = sha256_file(compiler)
    except OSError as exc:
        raise BuildError(f"could not read compiler {compiler}: {exc}") from exc

    manifest: dict[str, Any] = {
        "schema": SCHEMA,
        "tool": {
            "name": Path(__file__).name,
            "version": TOOL_VERSION,
            "sha256": sha256_file(Path(__file__).resolve()),
        },
        "status": "started",
        "compiler": {
            "path": display_path(compiler, root),
            "sha256": compiler_sha,
            "python": display_path(Path(python_executable()), root),
            "python_version": platform.python_version(),
        },
        "header": None,
        "stages": [],
    }

    out_created = False
    results: list[dict[str, Any]] = []
    try:
        out_dir.mkdir(parents=True, exist_ok=False)
        out_created = True
        for spec in STAGES:
            result: dict[str, Any] = {
                "stage": spec["stage"],
                "status": "pending",
                "source": spec["source"],
                "gxp": spec["gxp"],
                "symbol": spec["symbol"],
            }
            results.append(result)
            try:
                compile_stage(
                    spec,
                    compiler,
                    root,
                    source_dir,
                    out_dir,
                    result,
                    args.timeout,
                )
            except BuildError as exc:
                result["status"] = "failed"
                result["error"] = str(exc)
                raise

        if header is not None:
            header_text = render_header(results)
            try:
                write_exclusive(header, header_text.encode("ascii"))
            except FileExistsError as exc:
                manifest["header"] = {
                    "path": display_path(header, root),
                    "status": "failed",
                    "error": "already exists",
                }
                raise BuildError(
                    f"header appeared while building, refusing to overwrite: {header}"
                ) from exc
            except OSError as exc:
                manifest["header"] = {
                    "path": display_path(header, root),
                    "status": "failed",
                    "error": str(exc),
                }
                raise BuildError(f"could not write header {header}: {exc}") from exc
            manifest["header"] = {
                "path": display_path(header, root),
                "sha256": sha256_file(header),
                "bytes": header.stat().st_size,
            }

        manifest["status"] = "ok"
        manifest["stages"] = [public_result(result) for result in results]
        write_manifest(out_dir, manifest)
    except (BuildError, OSError) as exc:
        manifest["status"] = "failed"
        manifest["error"] = str(exc)
        manifest["stages"] = [public_result(result) for result in results]
        if out_created and out_dir.is_dir():
            try:
                write_manifest(out_dir, manifest)
            except OSError as manifest_exc:
                write_stderr(
                    "build_title_glyph_gxp: warning: could not write failure"
                    f" manifest: {manifest_exc}"
                )
        if isinstance(exc, OSError):
            raise BuildError(str(exc)) from exc
        raise

    return manifest


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--compiler",
        required=True,
        type=Path,
        help="path to the local SceShaccCg host adapter (shacc_host.py)",
    )
    parser.add_argument(
        "--out",
        required=True,
        type=Path,
        help="new, absent output directory for the two .gxp files and manifest.json",
    )
    parser.add_argument(
        "--header",
        type=Path,
        default=None,
        help=(
            "optional explicit header path; created exclusively and never overwritten"
            " (normally src/platform/vita/title_glyph_gxp.h)"
        ),
    )
    parser.add_argument(
        "--source-dir",
        type=Path,
        default=None,
        help="directory holding the two .cg sources (default: project shaders)",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=None,
        help="optional seconds allowed for each compiler invocation (default: no timeout)",
    )
    args = parser.parse_args(argv)
    if args.timeout is not None and args.timeout <= 0:
        parser.error("--timeout must be positive")
    return args


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        manifest = build(args)
    except BuildError as exc:
        write_stderr(f"build_title_glyph_gxp: ERROR: {exc}")
        return 1

    print(f"OK {args.out.resolve() / 'manifest.json'}")
    for result in manifest["stages"]:
        print(
            f"{result['stage']}: {result['gxp']} {result['gxp_bytes']} bytes"
            f" sha256={result['gxp_sha256']} params={len(result['params'])}"
            f" default_uniform_bytes={result['default_uniform_bytes']}"
            f" logical_size_bytes={result['gxp_logical_size_bytes']}"
        )
    if manifest["header"] is not None:
        print(
            f"header: {manifest['header']['path']}"
            f" sha256={manifest['header']['sha256']}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
