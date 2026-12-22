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


def png_size(path: Path) -> tuple[int, int]:
    with path.open("rb") as f:
        header = f.read(24)
    if len(header) < 24 or header[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a valid PNG")
    w, h = struct.unpack(">II", header[16:24])
    return w, h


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

    index_entries = index_data.get("keyboards", [])
    index_by_id: dict[str, dict] = {}
    for entry in index_entries:
        kid = entry.get("id", "")
        if not ID_RE.match(kid):
            errors.append(f"index.json: invalid id '{kid}' (expected lowercase <vid>_<pid>)")
            continue
        if kid in index_by_id:
            errors.append(f"index.json: duplicate id '{kid}'")
        index_by_id[kid] = entry
        kb_dir = ROOT / entry.get("path", "")
        if not kb_dir.is_dir():
            errors.append(f"index.json: path '{entry.get('path')}' for '{kid}' does not exist")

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

        try:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"{kid}/manifest.json: invalid JSON ({exc})")
            continue

        if manifest.get("id") != kid:
            errors.append(f"{kid}/manifest.json: id '{manifest.get('id')}' does not match folder '{kid}'")
        for field in ("name", "backend"):
            if not isinstance(manifest.get(field), str) or not manifest[field].strip():
                errors.append(f"{kid}/manifest.json: missing required string '{field}'")
        for field in ("vendorId", "productId"):
            val = manifest.get(field, "")
            if not isinstance(val, str) or not HEX4_RE.match(val):
                errors.append(f"{kid}/manifest.json: '{field}' must be 0xXXXX (got '{val}')")

        layout_path = kb_dir / "layout.json"
        if layout_path.is_file():
            try:
                layout = json.loads(layout_path.read_text(encoding="utf-8"))
                keys = layout.get("keys", [])
                if not isinstance(keys, list) or not keys:
                    errors.append(f"{kid}/layout.json: 'keys' must be a non-empty array")
            except Exception as exc:
                errors.append(f"{kid}/layout.json: invalid JSON ({exc})")

        via_path = kb_dir / "via.json"
        if via_path.is_file():
            try:
                json.loads(via_path.read_text(encoding="utf-8"))
            except Exception as exc:
                errors.append(f"{kid}/via.json: invalid JSON ({exc})")

        art_files = [kb_dir / f for f in ("art_base.png", "art_slot.png", "art_glow.png", "art_normal.png")]
        present_art = [p for p in art_files if p.is_file()]
        if present_art:
            if len(present_art) != 4:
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
            else:
                try:
                    rects = json.loads(rects_path.read_text(encoding="utf-8"))
                    if not isinstance(rects, dict) or not rects:
                        errors.append(f"{kid}/keyrects.json: must be a non-empty object")
                except Exception as exc:
                    errors.append(f"{kid}/keyrects.json: invalid JSON ({exc})")

    if errors:
        print("Preset validation FAILED:", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        return 1

    print(f"OK: validated {len(disk_dirs)} keyboard preset(s).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
