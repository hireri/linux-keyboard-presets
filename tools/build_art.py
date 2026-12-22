#!/usr/bin/env python3
"""Compile keyboard source layers into shader-ready Linux Keyboards preset textures.

Usage:
    python3 build_art.py keyboards/<vid>_<pid>

Required inputs (<preset>/source/):
  base.png        RGBA  unlit top-down keyboard cutout
  idmap.png       PNG   flat distinct colour per keycap on white/transparent

Optional inputs (<preset>/source/):
  keys.png        RGBA  isolated keycaps (snaps idmap edges if provided)
  glow.png        RGBA  custom white lighting pass (auto-synthesized if omitted)
  normal.png      RGB   tangent-space normal map (auto-synthesized if omitted)
  mask.png        L     B&W switch gap sharpener

Outputs (<preset>/):
  art_base.png    RGBA  base render, resized to target width/height
  art_slot.png    RGB   R = LED slot index (0 = no key)
  art_glow.png    RGB   R = tight gap core, G = multi-scale bloom, B = keycap skirt wrap
  art_normal.png  RGB   tangent-space normal map
  keyrects.json   per-slot bounding rect (normalised 0..1) for hit-testing & lightmap
"""
from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path

import numpy as np
from PIL import Image
from scipy import ndimage as ndi

GALAXY70_ID = "05ac_024f"
GALAXY70_KEY_COUNT = 82
DEFAULT_WIDTH = 1596
MIN_KEY_COMPONENT_AREA = 300

# Galaxy 70 (05ac_024f) physical row-to-LED-slot table (left to right, 6 rows = 82 keys).
GALAXY70_SLOTS = [
    [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 112],
    [19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 103, 117, 118],
    [37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 67, 119, 121],
    [55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 85],
    [73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 101],
    [91, 92, 93, 94, 95, 96, 98, 102, 100, 99],
]


def load_manifest(preset_dir: Path) -> dict:
    path = preset_dir / "manifest.json"
    if not path.exists():
        return {}
    try:
        with path.open() as manifest_file:
            data = json.load(manifest_file)
    except json.JSONDecodeError as exc:
        print(f"ERROR: invalid JSON in {path}: {exc}", file=sys.stderr)
        sys.exit(1)
    if not isinstance(data, dict):
        print(f"ERROR: {path} must contain a JSON object", file=sys.stderr)
        sys.exit(1)
    return data


def save_manifest(preset_dir: Path, manifest: dict) -> None:
    path = preset_dir / "manifest.json"
    with path.open("w") as manifest_file:
        json.dump(manifest, manifest_file, indent=2)
        manifest_file.write("\n")


def load_source_layer(source_dir: Path, filename: str, mode: str, size: tuple[int, int]) -> Image.Image | None:
    path = source_dir / filename
    if not path.exists():
        return None
    with Image.open(path) as img:
        return img.convert(mode).resize(size, Image.Resampling.LANCZOS)


def synthesize_normal_map(slotmap: np.ndarray) -> Image.Image:
    """Synthesize a clean OpenGL tangent-space normal map from keycap bevels."""
    dist_in = ndi.distance_transform_edt(slotmap > 0).astype(np.float32)
    # Smooth heightfield: flat top plateau with curved 10px bevel walls around each keycap
    bevel_px = 10.0
    height = np.clip(dist_in / bevel_px, 0.0, 1.0)
    height = height * height * (3.0 - 2.0 * height)  # smoothstep
    height = ndi.gaussian_filter(height, sigma=1.2)

    gy, gx = np.gradient(height)
    strength = 2.6
    nx = -gx * strength
    ny = gy * strength  # OpenGL +Y up
    nz = np.ones_like(nx)
    norm = np.sqrt(nx * nx + ny * ny + nz * nz) + 1e-6
    nx /= norm
    ny /= norm
    nz /= norm

    out = np.zeros((slotmap.shape[0], slotmap.shape[1], 3), dtype=np.uint8)
    out[..., 0] = np.clip((nx * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    out[..., 1] = np.clip((ny * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    out[..., 2] = np.clip((nz * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    return Image.fromarray(out, "RGB")


def synthesize_glow_core(slotmap: np.ndarray, inside_body: np.ndarray, led_orientation: str) -> np.ndarray:
    """Synthesize a restrained, physically-inspired under-keycap glow core from slotmap."""
    d_out = ndi.distance_transform_edt(slotmap == 0).astype(np.float32)
    # Tight recessed switch-gap falloff so light hugs the crevice under keycap skirts
    # rather than flooding flat outer case bezels with uniform neon bars.
    gap = np.exp(-np.power(d_out / 3.4, 1.8)) * (slotmap == 0) * inside_body

    # Directional LED hotspot (south-facing = brighter under bottom edge of each key)
    shift_y = {"south": 6, "north": -6}.get(led_orientation, 0)

    if shift_y != 0:
        shifted_keys = np.roll(slotmap > 0, shift_y, axis=0)
        if shift_y > 0:
            shifted_keys[:shift_y, :] = False
        else:
            shifted_keys[shift_y:, :] = False
        led_bias = ndi.gaussian_filter(shifted_keys.astype(np.float32), sigma=3.0)
        gap = np.clip(gap * (0.28 + 0.72 * led_bias), 0.0, 1.0)
    else:
        gap = gap * 0.65

    return gap


def detect_key_components(idmap: Image.Image) -> tuple[np.ndarray, int, list[dict]]:
    """Label keycap blobs in the idmap and describe each component's bounds/centroid."""
    pixels = np.asarray(idmap).astype(np.int32)
    rgb, alpha = pixels[..., :3], pixels[..., 3]
    mask = (alpha > 128) & ((rgb.max(axis=-1) - rgb.min(axis=-1) > 20) | (rgb.mean(axis=-1) < 200))
    labels, label_count = ndi.label(mask)
    sizes = np.bincount(labels.ravel())
    component_ids = [label for label in range(1, label_count + 1) if sizes[label] > MIN_KEY_COMPONENT_AREA]

    component_slices = ndi.find_objects(labels)
    components = []
    for component_id in component_ids:
        bounds = component_slices[component_id - 1]
        ys, xs = np.nonzero(labels[bounds] == component_id)
        components.append({
            "id": component_id,
            "cx": bounds[1].start + xs.mean(),
            "cy": bounds[0].start + ys.mean(),
            "y0": bounds[0].start,
            "y1": bounds[0].stop,
            "x0": bounds[1].start,
            "x1": bounds[1].stop,
        })
    return labels, label_count, components


def group_components_into_rows(components: list[dict], row_count: int) -> list[list[dict]]:
    """Split components into rows at the largest vertical centroid gaps."""
    by_center_y = sorted(components, key=lambda entry: entry["cy"])
    centers_y = [entry["cy"] for entry in by_center_y]
    split_indices = sorted(
        sorted(range(len(centers_y) - 1), key=lambda i: centers_y[i + 1] - centers_y[i], reverse=True)[
            :max(0, row_count - 1)
        ]
    )
    rows = []
    start = 0
    for split in split_indices:
        rows.append(by_center_y[start:split + 1])
        start = split + 1
    rows.append(by_center_y[start:])
    return [row for row in rows if row]


def assign_slots(rows: list[list[dict]], label_count: int, use_galaxy70_table: bool,
                 width: int, height: int) -> tuple[np.ndarray, dict[int, list[float]]]:
    """Map each labelled component onto a LED slot and compute normalised key rects."""
    slot_of_label = np.zeros(label_count + 1, dtype=np.uint8)
    rects: dict[int, list[float]] = {}
    next_slot = 1
    if use_galaxy70_table:
        expected_rows = [len(r) for r in GALAXY70_SLOTS]
        actual_rows = [len(r) for r in rows]
        if actual_rows != expected_rows:
            print(f"ERROR: Galaxy 70 row counts {actual_rows} do not match expected {expected_rows}", file=sys.stderr)
            sys.exit(1)
    for row_index, row in enumerate(rows):
        for key_index, component in enumerate(sorted(row, key=lambda entry: entry["cx"])):
            if use_galaxy70_table:
                slot = GALAXY70_SLOTS[row_index][key_index]
            else:
                slot = min(next_slot, 143)
                next_slot += 1
            slot_of_label[component["id"]] = slot
            x0, x1 = component["x0"] / width, component["x1"] / width
            y0, y1 = component["y0"] / height, component["y1"] / height
            rects[slot] = [round(x0, 5), round(y0, 5), round(x1 - x0, 5), round(y1 - y0, 5)]
    return slot_of_label, rects


def build_slotmap(raw_slotmap: np.ndarray, keys_layer: Image.Image | None, device_id: str) -> np.ndarray:
    if keys_layer is None:
        print(f"[{device_id}] keys.png omitted -> using idmap.png silhouette directly")
        return raw_slotmap

    edge_distance, (nearest_y, nearest_x) = ndi.distance_transform_edt(raw_slotmap == 0, return_indices=True)
    nearest_slot = raw_slotmap[nearest_y, nearest_x]
    keys_array = np.asarray(keys_layer)
    if keys_array[..., 3].min() < 250:
        keys_mask = keys_array[..., 3] > 128
    else:
        keys_mask = keys_array[..., :3].mean(axis=-1) < 245
    return np.where(keys_mask & (edge_distance < 12.0), nearest_slot, np.uint8(0))


def main() -> None:
    parser = argparse.ArgumentParser(description="Build Linux Keyboards preset textures from source layers.")
    parser.add_argument("preset_dir", nargs="?", default=f"keyboards/{GALAXY70_ID}",
                        help="Path to preset folder (default: keyboards/05ac_024f)")
    args = parser.parse_args()

    preset_dir = Path(os.path.abspath(args.preset_dir))
    source_dir = preset_dir / "source"
    manifest = load_manifest(preset_dir)
    device_id = manifest.get("id", preset_dir.name)
    led_orientation = str(manifest.get("ledOrientation", "south")).lower()

    base_path = source_dir / "base.png"
    idmap_path = source_dir / "idmap.png"
    for required_path in (base_path, idmap_path):
        if not required_path.exists():
            print(f"[{device_id}] ERROR: missing required file {required_path}", file=sys.stderr)
            sys.exit(1)

    with Image.open(base_path) as base_img_file:
        base_raw = base_img_file.convert("RGBA")
    width = int(manifest.get("width", DEFAULT_WIDTH))
    height = int(manifest.get("height", 0))
    if height <= 0:
        height = max(128, int(round(width * base_raw.height / max(1, base_raw.width))))
        print(f"[{device_id}] auto-computed size from base.png: {width}x{height}")

    size = (width, height)
    base = base_raw.resize(size, Image.Resampling.LANCZOS)
    with Image.open(idmap_path) as idmap_img_file:
        idmap = idmap_img_file.convert("RGBA").resize(size, Image.Resampling.BILINEAR)

    keys_layer = load_source_layer(source_dir, "keys.png", "RGBA", size)
    glow_layer = load_source_layer(source_dir, "glow.png", "RGBA", size)
    normal_layer = load_source_layer(source_dir, "normal.png", "RGB", size)
    mask_layer = load_source_layer(source_dir, "mask.png", "L", size)
    if mask_layer is None:
        mask_layer = load_source_layer(source_dir, "mask.jpeg", "L", size)

    labels, label_count, components = detect_key_components(idmap)
    print(f"[{device_id}] key components detected: {len(components)}")
    if not components:
        print(f"[{device_id}] ERROR: no keycap blobs detected in idmap.png", file=sys.stderr)
        sys.exit(1)

    use_galaxy70_table = (device_id == GALAXY70_ID and len(components) == GALAXY70_KEY_COUNT)
    row_count = len(GALAXY70_SLOTS) if use_galaxy70_table else int(manifest.get("rows", 5))
    row_count = max(1, min(row_count, len(components)))
    rows = group_components_into_rows(components, row_count)
    print(f"[{device_id}] rows ({len(rows)}): {[len(row) for row in rows]}")

    slot_of_label, rects = assign_slots(rows, label_count, use_galaxy70_table, width, height)
    raw_slotmap = slot_of_label[labels]
    print(f"[{device_id}] slots assigned: {len(rects)}")

    slotmap = build_slotmap(raw_slotmap, keys_layer, device_id)

    distance_from_key = ndi.distance_transform_edt(slotmap == 0).astype(np.float32)

    base_alpha = np.asarray(base)[..., 3].astype(np.float32) / 255.0
    if base_alpha.min() > 0.98:
        inside_body = np.ones((height, width), dtype=bool)
    else:
        inside_body = ndi.binary_erosion(base_alpha > 0.5, iterations=8)
    near_keys = (distance_from_key < 24.0)

    if glow_layer is not None:
        glow_array = np.asarray(glow_layer).astype(np.float32)
        if glow_array[..., 3].min() < 250.0:
            glow_alpha = glow_array[..., 3] / 255.0
        else:
            print(f"[{device_id}] glow.png is opaque -> deriving alpha from luminance")
            glow_alpha = glow_array[..., :3].max(axis=-1) / 255.0
        raw_core = np.clip(glow_alpha * near_keys, 0.0, 1.0)
    else:
        print(f"[{device_id}] glow.png omitted -> synthesizing under-keycap glow ({led_orientation}-facing)")
        raw_core = synthesize_glow_core(slotmap, inside_body, led_orientation)

    if mask_layer is not None:
        gap_from_mask = (1.0 - np.asarray(mask_layer).astype(np.float32) / 255.0)
        gap_from_mask = np.clip((gap_from_mask - 0.15) / 0.70, 0.0, 1.0) * inside_body * near_keys
        raw_core = np.clip(np.maximum(raw_core, gap_from_mask * 0.90), 0.0, 1.0)

    gap_core = np.clip(ndi.gaussian_filter(raw_core, sigma=2.0) * (1.15 if glow_layer is not None else 0.85), 0.0, 1.0)
    dist_in = ndi.distance_transform_edt(slotmap > 0).astype(np.float32)
    cap_rim_atten = np.where(slotmap > 0, np.exp(-dist_in / 4.5), 1.0)
    gap_core = np.clip(gap_core * cap_rim_atten, 0.0, 1.0)

    bloom_tight = ndi.gaussian_filter(gap_core, sigma=4.5)
    bloom_wide = ndi.gaussian_filter(gap_core, sigma=10.5)
    if glow_layer is not None:
        bloom = np.clip((bloom_tight * 1.25 + bloom_wide * 0.72) * (base_alpha > 0.1), 0.0, 1.0)
    else:
        bloom = np.clip((bloom_tight * 0.80 + bloom_wide * 0.42) * (base_alpha > 0.1), 0.0, 1.0)

    edge_ramp = np.clip(dist_in / 3.0, 0.0, 1.0)
    edge_wrap = np.where(slotmap > 0, edge_ramp * np.exp(-dist_in / 11.0), 0.0)
    edge_wrap = np.clip(edge_wrap, 0.0, 1.0)

    glow_out = np.zeros((height, width, 3), dtype=np.uint8)
    glow_out[..., 0] = (gap_core * 255.0).astype(np.uint8)
    glow_out[..., 1] = (bloom * 255.0).astype(np.uint8)
    glow_out[..., 2] = (edge_wrap * 255.0).astype(np.uint8)

    if normal_layer is None:
        print(f"[{device_id}] normal.png omitted -> synthesizing keycap bevel normal map")
        normal_layer = synthesize_normal_map(slotmap)

    base.save(preset_dir / "art_base.png")
    slot_out = np.zeros((height, width, 3), dtype=np.uint8)
    slot_out[..., 0] = slotmap
    Image.fromarray(slot_out, "RGB").save(preset_dir / "art_slot.png")
    Image.fromarray(glow_out, "RGB").save(preset_dir / "art_glow.png")
    normal_layer.save(preset_dir / "art_normal.png")

    with (preset_dir / "keyrects.json").open("w") as keyrects_file:
        json.dump({str(slot): rects[slot] for slot in sorted(rects)}, keyrects_file)

    if manifest:
        manifest["width"] = width
        manifest["height"] = height
        manifest["keys"] = len(rects)
        save_manifest(preset_dir, manifest)

    print(f"[{device_id}] compiled successfully -> {preset_dir}")


if __name__ == "__main__":
    main()
