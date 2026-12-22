#!/usr/bin/env python3
"""Validate all keyboard presets and index.json in linux-keyboard-presets."""

from __future__ import annotations

import json
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KEYBOARDS_DIR = ROOT / "keyboards"
INDEX_PATH = ROOT / "index.json"
ID_RE = re.compile(r"^[0-9a-f]{4}_[0-9a-f]{4}$")
HEX4_RE = re.compile(r"^0x[0-9a-fA-F]{4}$")
ART_FILENAMES = ("art_base.png", "art_slot.png", "art_glow.png", "art_normal.png")


def png_size(path: Path) -> tuple[int, int]:
    with path.open("rb") as f:
        header = f.read(24)
    if len(header) < 24 or header[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a valid PNG")
    w, h = struct.unpack(">II", header[16:24])
    return w, h


def read_json(path: Path, label: str, errors: list[str]) -> tuple[bool, object]:
    """Parse a JSON file, recording the original error format on failure."""
    try:
        return True, json.loads(path.read_text(encoding="utf-8"))
    except Exception as exc:
        errors.append(f"{label}: invalid JSON ({exc})")
        return False, None


def validate_art_pack(kb_dir: Path, kid: str, errors: list[str]) -> None:
    art_files = [kb_dir / name for name in ART_FILENAMES]
    present_art = [p for p in art_files if p.is_file()]
    if not present_art:
        return

    if len(present_art) != len(art_files):
        missing = [p.name for p in art_files if not p.is_file()]
        errors.append(f"{kid}: incomplete art pack (missing {', '.join(missing)})")
    else:
        sizes = {}
        for p in art_files:
            try:
                sizes[p.name] = png_size(p)
            except Exception as exc:
                errors.append(str(exc))
        if len(set(sizes.values())) > 1:
            errors.append(f"{kid}: art pack PNG dimensions mismatch: {sizes}")

    rects_path = kb_dir / "keyrects.json"
    if not rects_path.is_file():
        errors.append(f"{kid}: art pack present but keyrects.json is missing")
        return
    parsed, rects = read_json(rects_path, f"{kid}/keyrects.json", errors)
    if parsed and (not isinstance(rects, dict) or not rects):
        errors.append(f"{kid}/keyrects.json: must be a non-empty object")


def main() -> int:
    errors: list[str] = []

    if not INDEX_PATH.is_file():
        print("ERROR: index.json missing", file=sys.stderr)
        return 1

    try:
        index_data = json.loads(INDEX_PATH.read_text(encoding="utf-8"))
    except Exception as exc:
        print(f"ERROR: invalid index.json: {exc}", file=sys.stderr)
        return 1

    if not isinstance(index_data, dict):
        print("ERROR: index.json must be a JSON object", file=sys.stderr)
        return 1

    index_entries = index_data.get("keyboards", [])
    if not isinstance(index_entries, list):
        print("ERROR: index.json 'keyboards' must be an array", file=sys.stderr)
        return 1
    index_by_id: dict[str, dict] = {}
    for entry in index_entries:
        if not isinstance(entry, dict):
            errors.append("index.json: keyboard entry must be an object")
            continue
        kid = entry.get("id", "")
        if not isinstance(kid, str) or not ID_RE.match(kid):
            errors.append(f"index.json: invalid id '{kid}' (expected lowercase <vid>_<pid>)")
            continue
        if kid in index_by_id:
            errors.append(f"index.json: duplicate id '{kid}'")
        index_by_id[kid] = entry
        raw_path = entry.get("path")
        if not isinstance(raw_path, str) or not raw_path.strip():
            errors.append(f"index.json: missing 'path' for '{kid}'")
            continue
        kb_dir = ROOT / raw_path
        if not kb_dir.is_dir():
            errors.append(f"index.json: path '{raw_path}' for '{kid}' does not exist")

    disk_dirs = sorted(p for p in KEYBOARDS_DIR.iterdir() if p.is_dir()) if KEYBOARDS_DIR.is_dir() else []
    for kb_dir in disk_dirs:
        kid = kb_dir.name
        if not ID_RE.match(kid):
            errors.append(f"{kb_dir.relative_to(ROOT)}: folder name must be lowercase <vid>_<pid>")
            continue
        if kid not in index_by_id:
            errors.append(f"{kb_dir.relative_to(ROOT)}: missing from index.json")

        manifest_path = kb_dir / "manifest.json"
        if not manifest_path.is_file():
            errors.append(f"{kid}: missing manifest.json")
            continue

        parsed, manifest = read_json(manifest_path, f"{kid}/manifest.json", errors)
        if not parsed:
            continue
        if not isinstance(manifest, dict):
            errors.append(f"{kid}/manifest.json: must be a JSON object")
            continue

        if manifest.get("id") != kid:
            errors.append(f"{kid}/manifest.json: id '{manifest.get('id')}' does not match folder '{kid}'")
        for field in ("name", "backend"):
            if not isinstance(manifest.get(field), str) or not manifest[field].strip():
                errors.append(f"{kid}/manifest.json: missing required string '{field}'")
        expected_vid, expected_pid = kid.split("_")
        for field, expected_hex in (("vendorId", f"0x{expected_vid}"), ("productId", f"0x{expected_pid}")):
            val = manifest.get(field, "")
            if not isinstance(val, str) or not HEX4_RE.match(val):
                errors.append(f"{kid}/manifest.json: '{field}' must be 0xXXXX (got '{val}')")
            elif val.lower() != expected_hex:
                errors.append(f"{kid}/manifest.json: '{field}' '{val}' does not match folder '{kid}'")

        layout_path = kb_dir / "layout.json"
        layout_slots: list[int] = []
        if layout_path.is_file():
            try:
                layout = json.loads(layout_path.read_text(encoding="utf-8"))
                if not isinstance(layout, dict):
                    errors.append(f"{kid}/layout.json: must be a JSON object")
                else:
                    keys = layout.get("keys", [])
                    if not isinstance(keys, list) or not keys:
                        errors.append(f"{kid}/layout.json: 'keys' must be a non-empty array")
                    else:
                        if isinstance(manifest.get("keys"), int) and manifest["keys"] != len(keys):
                            errors.append(
                                f"{kid}: manifest.keys ({manifest['keys']}) != layout.json key count ({len(keys)})"
                            )
                        seen_slots: set[int] = set()
                        for idx_k, k in enumerate(keys):
                            if not isinstance(k, dict):
                                errors.append(f"{kid}/layout.json: keys[{idx_k}] must be an object")
                                continue
                            slot = k.get("slot")
                            if slot is not None:
                                if not isinstance(slot, int) or slot < 1 or slot >= 144:
                                    errors.append(f"{kid}/layout.json: keys[{idx_k}] slot {slot} out of range 1..143")
                                elif slot in seen_slots:
                                    errors.append(f"{kid}/layout.json: duplicate slot {slot}")
                                else:
                                    seen_slots.add(slot)
                                    layout_slots.append(slot)
            except Exception as exc:
                errors.append(f"{kid}/layout.json: invalid JSON ({exc})")

        via_path = kb_dir / "via.json"
        if via_path.is_file():
            read_json(via_path, f"{kid}/via.json", errors)

        validate_art_pack(kb_dir, kid, errors)

        has_art = all((kb_dir / name).is_file() for name in ART_FILENAMES) and (kb_dir / "keyrects.json").is_file()
        if has_art and layout_slots:
            parsed_kr, kr = read_json(kb_dir / "keyrects.json", f"{kid}/keyrects.json", errors)
            if parsed_kr and isinstance(kr, dict):
                kr_slots = {int(k) for k in kr.keys() if str(k).isdigit()}
                missing_kr = sorted(set(layout_slots) - kr_slots)
                if missing_kr:
                    errors.append(f"{kid}: layout.json slots missing from keyrects.json: {missing_kr[:10]}")

        idx_entry = index_by_id.get(kid)
        if idx_entry is not None:
            for field in ("name", "backend"):
                if idx_entry.get(field) != manifest.get(field):
                    errors.append(
                        f"{kid}: index.json '{field}' ({idx_entry.get(field)!r}) != manifest ({manifest.get(field)!r})"
                    )
            for field in ("vendorId", "productId"):
                if str(idx_entry.get(field, "")).lower() != str(manifest.get(field, "")).lower():
                    errors.append(
                        f"{kid}: index.json '{field}' ({idx_entry.get(field)!r}) != manifest ({manifest.get(field)!r})"
                    )
            disk_flags = {
                "hasArtPack": has_art,
                "hasViaJson": via_path.is_file(),
                "hasLayoutJson": layout_path.is_file(),
            }
            for flag, actual in disk_flags.items():
                if flag in idx_entry and idx_entry[flag] != actual:
                    errors.append(f"{kid}: index.json '{flag}' is {idx_entry[flag]} but disk is {actual}")

    if errors:
        print("Preset validation FAILED:", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        return 1

    print(f"OK: validated {len(disk_dirs)} keyboard preset(s).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
