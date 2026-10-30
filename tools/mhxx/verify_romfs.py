#!/usr/bin/env python3
"""Read-only RomFS file-index and content cross-checker (no extraction).

P0 scope, deliberately narrow:
  * The IVFC geometry is taken from verify_ivfc.parse_ivfc_header /
    derive_geometry (module import only, main() is never run); the inner
    filesystem is located at the derived level3_base (0x1000 on both samples).
    The inner FS must live inside [level3_base, level3_base + level3.size), so
    the trailing IVFC hash layers are never counted as file data.
  * The inner header (0x28 fields, as confirmed by
    references/repacks/3ds_pack/walk_romfs.py) gives the dir-hash/dir-meta/
    file-hash/file-meta ranges and the data-region offset; every range is
    checked against level3 before it is read, and the cached metadata total is
    capped (default 32MiB).  The image is never loaded whole.
  * Dir entries are 24 bytes, file entries 24 or 32 bytes (auto-detected, same
    layouts as walk_romfs.py).  Names are UTF-16LE with an even, in-bounds
    length.  The tree walk is iterative, guards cycles/duplicate references
    with visited-offset sets, checks the parent field of every entry, and caps
    entry count and depth.
  * Every indexed file is hashed twice, streaming (chunk <= 1MiB): the image
    byte range and the extracted file, then compared together with the size.
    Missing/extra/symlink entries in the extracted tree are reported.
  * The whole-image SHA-256 is recomputed and bound to docs/evidence/ivfc-full.json
    (that report's image sha plus its tree_pass/root_pass/overall_pass booleans
    and NCCH header sha references).  This is a binding, not a new IVFC re-run.

Nothing is written except --out; references/ and the extracted trees are read-only.
Exit codes: 0 all targets pass, 1 a target failed, 3 a target is unsupported
(layout outside the confirmed sample layout), 2 usage/input errors.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import struct
import sys
import time

# Importing verify_ivfc only defines functions (its main() is guarded), so the IVFC
# header parser and geometry derivation are reused without re-running the hash tree.
import verify_ivfc as iv

DESCRIPTION = "Read-only RomFS index/content cross-check against the extracted tree."
META_HEADER_MIN = 0x28
META_HEADER_MAX = 0x200
META_CACHE_MAX = 32 * 1024 * 1024
CHUNK = 1 << 20
DIR_ENTRY_LEN = 24
FILE_ENTRY_LAYOUTS = {
    32: {"parent": 0, "sibling": 4, "data": (8, 8), "size": (16, 8), "prev": 24, "nlen": 28},
    24: {"parent": 0, "sibling": 4, "data": (8, 4), "size": (12, 4), "prev": 16, "nlen": 20},
}
NAME_MAX_BYTES = 512
END = (-1, 0x7FFFFFFF)
ROOT_PARENTS = (-1, 0, 0x7FFFFFFF)
MAX_ENTRIES = 200000
MAX_DEPTH = 64
SAMPLE_LIMIT = 16
DEFAULT_IVFC_REPORT = "/root/MHGU-Vita/docs/evidence/ivfc-full.json"
SAMPLE_PACK_ROOT = "/root/MHGU-Vita/references/repacks/3ds_pack"

SCOPE = ("RomFS inner-filesystem index parsed from the image metadata; every file "
         "range hashed from the image and compared with the extracted tree; whole-image "
         "SHA-256 bound to the existing IVFC report.")
NOT_VERIFIED = [
    "IVFC level1/level2/level3 block hashes (bound from docs/evidence/ivfc-full.json, not re-run)",
    "NCCH signature / key bytes",
    "file semantics or formats inside the data (only bytes are compared)",
    "runtime / in-game behaviour",
]
SUPPORT_BOUNDARY = {
    "ivfc": "IVFC id 0x10000, three levels, as accepted by verify_ivfc.py",
    "inner_fs_offset": "derived IVFC level3_base",
    "inner_meta_header_size": f"[{META_HEADER_MIN:#x}, {META_HEADER_MAX:#x}]",
    "dir_entry_bytes": DIR_ENTRY_LEN,
    "file_entry_bytes": sorted(FILE_ENTRY_LAYOUTS, reverse=True),
    "names": "UTF-16LE, even length, no '/'), NUL, '' or '.'/'..'",
    "metadata_cache_max_default": META_CACHE_MAX,
    "anything_else": "explicit unsupported, never guessed",
}


class MetaError(Exception):
    """Inner RomFS header/metadata layout is out of bounds or inconsistent."""


def new_errors():
    return {"counts": {}, "samples": []}


def add_error(errors, kind, detail):
    errors["counts"][kind] = errors["counts"].get(kind, 0) + 1
    if len(errors["samples"]) < SAMPLE_LIMIT:
        errors["samples"].append({"kind": kind, "detail": detail})


def sha256_range(path, offset, size, chunk=CHUNK):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        handle.seek(offset)
        left = size
        while left:
            piece = handle.read(min(chunk, left))
            if not piece:
                raise iv.TruncatedInput(f"{path}: short read at {offset:#x}")
            digest.update(piece)
            left -= len(piece)
    return digest.hexdigest()


def sha256_file(path, chunk=CHUNK):
    digest = hashlib.sha256()
    size = 0
    with open(path, "rb") as handle:
        while True:
            piece = handle.read(chunk)
            if not piece:
                break
            digest.update(piece)
            size += len(piece)
    return digest.hexdigest(), size


def parse_inner_header(image, level3_base, level3_size, meta_cache_max=META_CACHE_MAX):
    """Parse the inner FS header at level3_base and cache dir/file meta blobs."""
    head = iv.read_at(image, level3_base, META_HEADER_MIN)
    meta_header_size = struct.unpack_from("<I", head, 0)[0]
    if not META_HEADER_MIN <= meta_header_size <= META_HEADER_MAX:
        raise iv.Unsupported(f"inner meta header size {meta_header_size:#x} outside "
                          f"[{META_HEADER_MIN:#x}, {META_HEADER_MAX:#x}]")
    if meta_header_size > level3_size:
        raise MetaError(f"inner meta header {meta_header_size:#x} exceeds level3 size {level3_size:#x}")
    meta = iv.read_at(image, level3_base, meta_header_size)
    names = ("dir_hash", "dir_meta", "file_hash", "file_meta")
    sections = {}
    for i, name in enumerate(names):
        offset, size = struct.unpack_from("<II", meta, 4 + 8 * i)
        sections[name] = {"offset": offset, "size": size,
                          "absolute_offset": level3_base + offset,
                          "end_in_level3": offset + size}
        if offset < meta_header_size:
            raise MetaError(f"{name} at {offset:#x} overlaps the {meta_header_size:#x}-byte header")
        if offset + size > level3_size:
            raise MetaError(f"{name} range [{offset:#x}, {offset + size:#x}) exceeds level3 size "
                            f"{level3_size:#x}")
    data_offset = struct.unpack_from("<I", meta, 0x24)[0]
    if data_offset < meta_header_size or data_offset >= level3_size:
        raise MetaError(f"data region offset {data_offset:#x} outside "
                        f"[{meta_header_size:#x}, {level3_size:#x})")
    ordered = sorted((sections[n]["offset"], sections[n]["offset"] + sections[n]["size"], n)
                     for n in names)
    for i in range(1, len(ordered)):
        if ordered[i][0] < ordered[i - 1][1]:
            raise MetaError(f"metadata regions overlap: {ordered[i - 1][2]} and {ordered[i][2]}")
    cached = meta_header_size + sum(s["size"] for s in sections.values())
    if cached > meta_cache_max:
        raise iv.Unsupported(f"metadata cache {cached} bytes exceeds cap {meta_cache_max}")
    dir_blob = iv.read_at(image, level3_base + sections["dir_meta"]["offset"],
                       sections["dir_meta"]["size"])
    file_blob = iv.read_at(image, level3_base + sections["file_meta"]["offset"],
                        sections["file_meta"]["size"])
    return {"level3_base": level3_base, "level3_size": level3_size,
            "meta_header_size": meta_header_size, "sections": sections,
            "data_offset_in_level3": data_offset,
            "data_absolute_offset": level3_base + data_offset,
            "data_room_bytes": level3_size - data_offset,
            "metadata_bytes_cached": cached,
            "hash_tables_interpreted": False,
            "dir_blob": dir_blob, "file_blob": file_blob}


def detect_file_entry_size(file_blob, data_room):
    """Pick the 32- or 24-byte file entry layout, validating the first entry."""
    if not file_blob:
        raise MetaError("file metadata region is empty")
    for cand in (32, 24):
        layout = FILE_ENTRY_LAYOUTS[cand]
        nlen = int.from_bytes(file_blob[layout["nlen"]:layout["nlen"] + 4], "little", signed=True)
        if not 0 < nlen <= NAME_MAX_BYTES or nlen % 2 or len(file_blob) < cand + nlen:
            continue
        try:
            name = file_blob[cand:cand + nlen].decode("utf-16-le", "strict")
        except UnicodeDecodeError:
            continue
        parent = int.from_bytes(file_blob[0:4], "little", signed=True)
        data_pos, data_w = layout["data"]
        size_pos, size_w = layout["size"]
        data_off = int.from_bytes(file_blob[data_pos:data_pos + data_w], "little")
        size = int.from_bytes(file_blob[size_pos:size_pos + size_w], "little")
        if (name and parent in ROOT_PARENTS and size > 0 and data_off + size <= data_room):
            return cand
    raise iv.Unsupported("cannot identify the file entry layout (neither 32 nor 24 bytes fits "
                      "the first file entry)")


def _word(blob, offset, pos, width, signed=True):
    return int.from_bytes(blob[offset + pos:offset + pos + width], "little", signed=signed)


def decode_dir(blob, off, errors, path_prefix, is_root=False):
    if off + DIR_ENTRY_LEN > len(blob):
        add_error(errors, "dir_entry_out_of_bounds", f"offset {off} >= blob {len(blob)}")
        return None
    nlen = _word(blob, off, 20, 4)
    # The root directory entry (offset 0) legitimately carries an empty name.
    name = None if is_root and nlen == 0 else decode_name(blob, off, DIR_ENTRY_LEN, nlen,
                                                          "dir", path_prefix, errors)
    return {"parent": _word(blob, off, 0, 4), "sibling": _word(blob, off, 4, 4),
            "child_dir": _word(blob, off, 8, 4), "child_file": _word(blob, off, 12, 4),
            "prev": _word(blob, off, 16, 4), "name": name}


def decode_file(blob, off, entry_size, errors, path_prefix):
    if off + entry_size > len(blob):
        add_error(errors, "file_entry_out_of_bounds", f"offset {off} >= blob {len(blob)}")
        return None
    layout = FILE_ENTRY_LAYOUTS[entry_size]
    data_pos, data_w = layout["data"]
    size_pos, size_w = layout["size"]
    nlen = _word(blob, off, layout["nlen"], 4)
    return {"parent": _word(blob, off, layout["parent"], 4),
            "sibling": _word(blob, off, layout["sibling"], 4),
            "data_offset": _word(blob, off, data_pos, data_w, False),
            "size": _word(blob, off, size_pos, size_w, False),
            "prev": _word(blob, off, layout["prev"], 4),
            "name": decode_name(blob, off, entry_size, nlen, "file", path_prefix, errors)}


def decode_name(blob, off, entry_len, nlen, kind, path, errors):
    if nlen < 0 or nlen > NAME_MAX_BYTES or off + entry_len + nlen > len(blob):
        add_error(errors, "name_length_out_of_bounds",
                  f"{kind} at {off} name_length {nlen} blob {len(blob)}")
        return None
    if nlen % 2:
        add_error(errors, "name_length_odd", f"{kind} at {off} name_length {nlen}")
        return None
    raw = blob[off + entry_len:off + entry_len + nlen]
    try:
        name = raw.decode("utf-16-le", "strict")
    except UnicodeDecodeError:
        add_error(errors, "name_not_utf16", f"{kind} at {off} bytes {raw[:16].hex()}")
        return None
    if not name or name in (".", "..") or "/" in name or "\x00" in name:
        add_error(errors, "illegal_name", f"{kind} at {off} name {name!r} path {path!r}")
        return None
    return name


def head_word(blob, off, pos, entry_len, kind, errors):
    """Signed word from a fixed entry head; the head must fit, otherwise it is an error."""
    if not 0 <= off <= len(blob) - entry_len:
        add_error(errors, f"{kind}_entry_out_of_bounds",
                  f"entry at {off} needs its head at +{pos} inside {entry_len} bytes, "
                  f"metadata is {len(blob)} bytes")
        return None
    return _word(blob, off, pos, 4)


def build_index(info, errors):
    """Iterate root children / sibling chains / child-file chains. No recursion.

    Only an END sentinel (-1 / 0x7FFFFFFF) may terminate a chain: a child_file,
    file sibling, child_dir or dir sibling pointer whose fixed entry head does not
    fit inside the metadata region is recorded as a structural error instead of
    being swallowed as an implicit end of list.  Directory and file names share one
    path namespace, so duplicate names, case-fold clashes and dir-vs-file clashes on
    the same path are all reported.
    """
    dir_blob, file_blob = info["dir_blob"], info["file_blob"]
    entry_size = info["file_entry_size"]
    data_room = info["data_room_bytes"]
    files, dirs = [], []
    seen_dirs, seen_files = set(), set()
    names: dict[str, tuple[str, str]] = {}
    fold_names: dict[str, tuple[str, str]] = {}

    def head_fits(blob, off, entry_len):
        return 0 <= off <= len(blob) - entry_len

    def claim(path, kind, detail):
        folded = path.casefold()
        other = names.get(path)
        if other is None:
            names[path] = (kind, detail)
        elif other[0] == kind:
            add_error(errors, "duplicate_path", f"{path} claimed twice: {other[1]} and {detail}")
        else:
            add_error(errors, "dir_file_path_conflict",
                      f"{path} used by {other[0]} ({other[1]}) and {kind} ({detail})")
        holder = fold_names.get(folded)
        if holder is None:
            fold_names[folded] = (kind, path)
        elif holder[1] != path:
            add_error(errors, "casefold_path_conflict",
                      f"{path} ({kind}) vs {holder[1]} ({holder[0]})")

    stack: list[tuple[int, tuple[str, ...], int, int | None]] = [(0, (), 0, None)]
    seen_dirs.add(0)
    while stack:
        doff, prefix, depth, parent_off = stack.pop()
        if len(dirs) + len(seen_dirs) > MAX_ENTRIES:
            raise iv.Unsupported(f"more than {MAX_ENTRIES} directory entries")
        if depth > MAX_DEPTH:
            raise iv.Unsupported(f"directory depth {depth} exceeds {MAX_DEPTH}")
        entry = decode_dir(dir_blob, doff, errors, "/".join(prefix), is_root=(doff == 0))
        if entry is None:
            continue
        here = prefix
        label = "/".join(here) or "(root)"
        if doff != 0:
            name = entry["name"]
            if name is None:
                continue
            here = prefix + (name,)
            label = "/".join(here)
            if entry["parent"] != (parent_off if parent_off is not None else -2):
                add_error(errors, "dir_parent_mismatch",
                          f"dir {label} at {doff} parent {entry['parent']} != {parent_off}")
            claim(label, "dir", f"dir@{doff}")
            dirs.append({"path": label, "offset": doff, "depth": depth})
        foff = entry["child_file"]
        field = "child_file"
        chain = set()
        while foff not in END:
            if not head_fits(file_blob, foff, entry_size):
                add_error(errors, "file_pointer_out_of_range",
                          f"{field} {foff} of dir {label} is not an END sentinel and its "
                          f"{entry_size}-byte entry does not fit in the {len(file_blob)}-byte "
                          f"file metadata")
                break
            if foff in chain:
                add_error(errors, "file_sibling_cycle", f"file offset {foff} revisited in the chain "
                                                        f"of {label}")
                break
            if foff in seen_files:
                add_error(errors, "file_duplicate_reference", f"file offset {foff} referenced twice")
                break
            chain.add(foff)
            seen_files.add(foff)
            if len(files) >= MAX_ENTRIES:
                raise iv.Unsupported(f"more than {MAX_ENTRIES} file entries")
            fe = decode_file(file_blob, foff, entry_size, errors, label)
            if fe is None:
                break
            if fe["parent"] != doff:
                add_error(errors, "file_parent_mismatch",
                          f"file {label + '/' + (fe['name'] or '?')} "
                          f"at {foff} parent {fe['parent']} != dir {doff}")
            if fe["name"] is not None:
                path = "/".join(here + (fe["name"],))
                claim(path, "file", f"file@{foff}")
                if fe["data_offset"] > data_room or fe["size"] > data_room - fe["data_offset"]:
                    add_error(errors, "file_range_out_of_level3",
                              f"{path} range [{fe['data_offset']:#x}, "
                              f"{fe['data_offset'] + fe['size']:#x}) exceeds level3 data room "
                              f"{data_room:#x}")
                else:
                    files.append({"path": path, "file_offset": foff, "dir_offset": doff,
                                  "size": fe["size"],
                                  "image_offset": info["data_absolute_offset"] + fe["data_offset"],
                                  "offset_in_level3": fe["data_offset"]})
            foff = fe["sibling"]
            field = "sibling"
        sub = entry["child_dir"]
        field = "child_dir"
        kids, chain = [], set()
        while sub not in END:
            if not head_fits(dir_blob, sub, DIR_ENTRY_LEN):
                add_error(errors, "dir_pointer_out_of_range",
                          f"{field} {sub} of dir {label} is not an END sentinel and its "
                          f"{DIR_ENTRY_LEN}-byte entry does not fit in the {len(dir_blob)}-byte "
                          f"directory metadata")
                break
            if sub in chain:
                add_error(errors, "dir_sibling_cycle", f"dir offset {sub} revisited in the sibling "
                                                       f"chain of {label}")
                break
            if sub in seen_dirs:
                add_error(errors, "dir_duplicate_reference", f"dir offset {sub} referenced twice")
                break
            chain.add(sub)
            seen_dirs.add(sub)
            kids.append(sub)
            sub = head_word(dir_blob, sub, 4, DIR_ENTRY_LEN, "dir", errors)
            field = "sibling"
            if sub is None:
                break
        for item in reversed(kids):
            stack.append((item, here, depth + 1, doff))
    return files, dirs


def find_range_overlaps(files, errors):
    """Report overlapping non-empty file ranges (empty files consume no bytes)."""
    overlaps = 0
    cursor = 0
    for item in sorted((x for x in files if x["size"] > 0),
                       key=lambda x: (x["offset_in_level3"], x["size"])):
        if item["offset_in_level3"] < cursor:
            overlaps += 1
            add_error(errors, "overlapping_file_ranges",
                      f"{item['path']} at {item['offset_in_level3']:#x} overlaps used space "
                      f"up to {cursor:#x}")
        cursor = max(cursor, item["offset_in_level3"] + item["size"])
    return overlaps


def scan_tree(tree_root, errors):
    """Collect the extracted tree without following symlinks; never writes."""
    root = os.path.abspath(tree_root)
    out = {}
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        for name in dirnames:
            full = os.path.join(dirpath, name)
            if os.path.islink(full):
                add_error(errors, "symlink_in_tree", f"{os.path.relpath(full, root)} (dir)")
        for name in filenames:
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            if os.path.islink(full):
                target = os.path.realpath(full)
                add_error(errors, "symlink_in_tree",
                          f"{rel} -> {target} escapes_tree={not target.startswith(root + os.sep)}")
                continue
            if not os.path.isfile(full):
                add_error(errors, "non_regular_entry", rel)
                continue
            out[rel] = full
    return out


def compare_files(image, tree_files, index_files, chunk, errors):
    """Hash every index range and its extracted counterpart, streaming."""
    stats = {"hashed": 0, "hash_mismatch": 0, "size_mismatch": 0, "missing_in_tree": 0,
             "bytes_hashed_image": 0, "bytes_hashed_disk": 0}
    for item in sorted(index_files, key=lambda x: x["image_offset"]):
        disk = tree_files.pop(item["path"], None)
        if disk is None:
            stats["missing_in_tree"] += 1
            item["disk_sha256"] = None
            item["match"] = False
            add_error(errors, "missing_in_tree", item["path"])
            continue
        if os.path.getsize(disk) != item["size"]:
            stats["size_mismatch"] += 1
            item["disk_sha256"] = None
            item["match"] = False
            add_error(errors, "size_mismatch",
                      f"{item['path']} image {item['size']} disk {os.path.getsize(disk)}")
            continue
        item["image_sha256"] = sha256_range(image, item["image_offset"], item["size"], chunk)
        disk_sha, disk_size = sha256_file(disk, chunk)
        item["disk_sha256"] = disk_sha
        stats["hashed"] += 1
        stats["bytes_hashed_image"] += item["size"]
        stats["bytes_hashed_disk"] += disk_size
        item["match"] = item["image_sha256"] == disk_sha
        if not item["match"]:
            stats["hash_mismatch"] += 1
            add_error(errors, "content_hash_mismatch",
                      f"{item['path']} image {item['image_sha256']} disk {disk_sha}")
    return stats


def load_ivfc_binding(report_path, label):
    """Read the existing IVFC report record for this label (no IVFC re-run)."""
    if not os.path.isfile(report_path):
        raise iv.Unsupported(f"IVFC report not found: {report_path}")
    with open(report_path) as handle:
        report = json.load(handle)
    matches = [t for t in report.get("targets", []) if t.get("label") == label]
    if not matches:
        raise iv.Unsupported(f"label {label!r} is not in {report_path}")
    target = matches[0]
    anchor = target.get("root_anchor", {})
    binding = {"ivfc_report_path": os.path.abspath(report_path),
               "ivfc_report_sha256": sha256_file(report_path)[0],
               "ivfc_record_overall_pass": bool(target.get("overall_pass")),
               "ivfc_record_tree_pass": bool(target.get("tree_pass")),
               "ivfc_record_root_pass": bool(target.get("root_pass")),
               "expected_image_sha256": target.get("image_sha256_whole_file"),
               "expected_image_size": target.get("image_size"),
               "ncch_header_sha256_first_0x200": anchor.get("ncch_header_sha256_first_0x200"),
               "ncch_declared_root_sha256": anchor.get("declared_root_sha256_at_0x1E0"),
               "ncch_path": target.get("ncch_path")}
    binding["ivfc_record_all_pass"] = bool(binding["ivfc_record_overall_pass"]
                                           and binding["ivfc_record_tree_pass"]
                                           and binding["ivfc_record_root_pass"])
    return binding


def verify_romfs_target(label, image, tree, ivfc_report, chunk=CHUNK,
                        meta_cache_max=META_CACHE_MAX):
    record = {"label": label, "image_path": os.path.abspath(image),
              "image_size": os.path.getsize(image), "tree_path": os.path.abspath(tree),
              "status": "failed", "overall_pass": False}
    errors = new_errors()
    files: list[dict] = []
    started = time.time()
    try:
        image_size = record["image_size"]
        header = iv.parse_ivfc_header(iv.read_at(image, 0, 0x60), image_size)
        geometry = iv.derive_geometry(header, image_size)
        level3 = header["levels"][2]
        record["ivfc"] = {"level3_base": geometry["level3_base"],
                          "level3_size": level3["size"],
                          "level3_end": geometry["level3_base"] + level3["size"],
                          "file_size": image_size,
                          "geometry_source": "verify_ivfc.parse_ivfc_header/derive_geometry"}
        info = parse_inner_header(image, geometry["level3_base"], level3["size"], meta_cache_max)
        info["file_entry_size"] = detect_file_entry_size(info["file_blob"], info["data_room_bytes"])
        record["inner_header"] = {k: v for k, v in info.items() if not k.endswith("_blob")}
        record["entry_sizes_bytes"] = {"dir": DIR_ENTRY_LEN, "file": info["file_entry_size"]}
        files, dirs = build_index(info, errors)
        record["range_overlap_count"] = find_range_overlaps(files, errors)
        tree_files = scan_tree(tree, errors)
        stats = compare_files(image, tree_files, files, chunk, errors)
        record["extra_in_tree"] = sorted(tree_files)[:SAMPLE_LIMIT]
        record["extra_in_tree_count"] = len(tree_files)
        files.sort(key=lambda item: item["path"])
        record["counts"] = {"directory_count": len(dirs), "file_count": len(files),
                            "bytes": sum(item["size"] for item in files),
                            "hashed": stats["hashed"], "missing_in_tree": stats["missing_in_tree"],
                            "extra_in_tree": len(tree_files),
                            "size_mismatch": stats["size_mismatch"],
                            "hash_mismatch": stats["hash_mismatch"]}
        record["bytes_hashed"] = {"image": stats["bytes_hashed_image"],
                                  "disk": stats["bytes_hashed_disk"]}
        record["image_sha256_whole_file"] = sha256_file(image, chunk)[0]
        record["ivfc_binding"] = load_ivfc_binding(ivfc_report, label)
        record["source_sha_match_ivfc"] = (record["image_sha256_whole_file"]
                                           == record["ivfc_binding"]["expected_image_sha256"]
                                           and image_size == record["ivfc_binding"]["expected_image_size"])
        record["structural_error_counts"] = errors["counts"]
        record["error_samples"] = errors["samples"]
        structural = sum(errors["counts"].values())
        record["overall_pass"] = bool(record["source_sha_match_ivfc"]
                                      and record["ivfc_binding"]["ivfc_record_all_pass"]
                                      and structural == 0
                                      and record["counts"]["hash_mismatch"] == 0
                                      and record["counts"]["file_count"] > 0)
        record["status"] = "pass" if record["overall_pass"] else "failed"
    except iv.Unsupported as exc:
        record["status"] = "unsupported"
        record["failure"] = str(exc)
    except MetaError as exc:
        record["status"] = "metadata_out_of_range"
        record["failure"] = str(exc)
    except iv.GeometryError as exc:
        record["status"] = "geometry_mismatch"
        record["failure"] = str(exc)
    except iv.TruncatedInput as exc:
        record["status"] = "truncated"
        record["failure"] = str(exc)
    record["structural_error_counts"] = errors["counts"]
    record["error_samples"] = errors["samples"]
    record["files"] = files
    record["seconds"] = round(time.time() - started, 3)
    return record


def default_targets(sample_root):
    return [("main", os.path.join(sample_root, "decrypted", "romfs.bin"),
             os.path.join(sample_root, "romfs")),
            ("manual", os.path.join(sample_root, "decrypted", "manual_romfs.bin"),
             os.path.join(sample_root, "manual"))]


def build_parser():
    parser = argparse.ArgumentParser(description=DESCRIPTION)
    parser.add_argument("--out", required=True, help="report path; must not be an input or tree file")
    parser.add_argument("--sample-pack-root", default=SAMPLE_PACK_ROOT)
    parser.add_argument("--targets", default="main,manual", help="comma separated batch targets")
    parser.add_argument("--ivfc-report", default=DEFAULT_IVFC_REPORT)
    parser.add_argument("--chunk", type=int, default=CHUNK, help="hash chunk size, max 1MiB")
    parser.add_argument("--meta-cache-max", type=int, default=META_CACHE_MAX)
    parser.add_argument("--indent", type=int, default=2)
    parser.add_argument("--no-file-index", action="store_true",
                        help="omit the per-file index from the report")
    return parser


def resolve_targets(args):
    wanted = [x.strip() for x in args.targets.split(",") if x.strip()]
    known = {name: (image, tree) for name, image, tree in default_targets(args.sample_pack_root)}
    unknown = [x for x in wanted if x not in known]
    if unknown:
        raise SystemExit(f"error: unknown targets {','.join(unknown)}")
    return [(name, known[name][0], known[name][1]) for name in wanted]


def main(argv=None) -> int:
    args = build_parser().parse_args(argv)
    if not 0 < args.chunk <= CHUNK:
        print(f"error: --chunk {args.chunk} must be in (0, {CHUNK}]", file=sys.stderr)
        return 2
    targets = resolve_targets(args)
    out_abs = os.path.abspath(args.out)
    for name, image, tree in targets:
        for path in (image, tree):
            if not os.path.exists(path):
                print(f"error: input not found ({name}): {path}", file=sys.stderr)
                return 2
        if os.path.abspath(image) == out_abs or os.path.abspath(tree) == out_abs:
            print(f"error: --out {args.out} is also an input", file=sys.stderr)
            return 2
        if os.path.commonpath([out_abs, os.path.abspath(tree)]) == os.path.abspath(tree):
            print(f"error: --out {args.out} is inside the extracted tree {tree}", file=sys.stderr)
            return 2
    if not os.path.isfile(args.ivfc_report):
        print(f"error: IVFC report not found: {args.ivfc_report}", file=sys.stderr)
        return 2
    if os.path.abspath(args.ivfc_report) == out_abs:
        print(f"error: --out {args.out} is the IVFC report input", file=sys.stderr)
        return 2

    report = {"tool": "verify_romfs.py", "schema_version": 1,
              "generated_utc": dt.datetime.now(dt.UTC).strftime("%Y-%m-%dT%H:%M:%SZ"),
              "mode": "read-only index and content cross-check",
              "scope": SCOPE, "support_boundary": SUPPORT_BOUNDARY,
              "not_verified": NOT_VERIFIED,
              "inputs": [{"label": name, "image": os.path.abspath(image),
                          "image_size": os.path.getsize(image),
                          "extracted_tree": os.path.abspath(tree),
                          "extracted_tree_entries": len(scan_tree(tree, new_errors()))}
                         for name, image, tree in targets],
              "ivfc_report": os.path.abspath(args.ivfc_report),
              "ivfc_report_sha256": sha256_file(args.ivfc_report)[0],
              "chunk_bytes": args.chunk, "meta_cache_max_bytes": args.meta_cache_max,
              "targets": []}
    for name, image, tree in targets:
        record = verify_romfs_target(name, image, tree, args.ivfc_report, args.chunk,
                                     args.meta_cache_max)
        if args.no_file_index:
            record["file_count_included_in_report"] = len(record.get("files") or [])
            record.pop("files", None)
        report["targets"].append(record)
        counts = record.get("counts", {})
        print(f"{name}: status={record['status']} files={counts.get('file_count')} "
              f"dirs={counts.get('directory_count')} bytes={counts.get('bytes')} "
              f"hash_mismatch={counts.get('hash_mismatch')} missing={counts.get('missing_in_tree')} "
              f"extra={counts.get('extra_in_tree')} size_mismatch={counts.get('size_mismatch')} "
              f"source_sha_match_ivfc={record.get('source_sha_match_ivfc')} "
              f"overall_pass={record['overall_pass']}")
    statuses = [t["status"] for t in report["targets"]]
    report["overall_pass"] = bool(statuses) and all(s == "pass" for s in statuses)
    report["any_unsupported"] = any(s == "unsupported" for s in statuses)
    report["image_sha256_by_label"] = {t["label"]: t.get("image_sha256_whole_file")
                                       for t in report["targets"]}

    with open(out_abs, "w") as handle:
        json.dump(report, handle, indent=args.indent, sort_keys=False)
        handle.write("\n")
    print(f"report: {out_abs} overall_pass={report['overall_pass']} statuses={statuses}")
    if report["overall_pass"]:
        return 0
    return 3 if report["any_unsupported"] and all(s in ("pass", "unsupported")
                                                  for s in statuses) else 1


if __name__ == "__main__":
    sys.exit(main())
