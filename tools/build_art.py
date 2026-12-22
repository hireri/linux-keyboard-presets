#!/usr/bin/env python3
"""Compile keyboard source layers into shader-ready Linux Keyboards preset textures.

Usage:
    python3 tools/build_art.py keyboards/<vid>_<pid>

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
import argparse
import json
import os
import sys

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


def load_source_layer(src_dir, filename, mode, size):
    path = os.path.join(src_dir, filename)
    if not os.path.exists(path):
        return None
    with Image.open(path) as img:
        return img.convert(mode).resize(size, Image.Resampling.LANCZOS)


def load_manifest(preset_dir):
    path = os.path.join(preset_dir, "manifest.json")
    if os.path.exists(path):
        try:
            with open(path) as f:
                data = json.load(f)
        except json.JSONDecodeError as exc:
            print(f"ERROR: invalid JSON in {path}: {exc}", file=sys.stderr)
            sys.exit(1)
        if not isinstance(data, dict):
            print(f"ERROR: {path} must contain a JSON object", file=sys.stderr)
            sys.exit(1)
        return data
    return {}


def save_manifest(preset_dir, manifest):
    path = os.path.join(preset_dir, "manifest.json")
    with open(path, "w") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")


def synthesize_normal_map(slotmap):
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


def synthesize_glow_core(slotmap, inside_body, led_orientation):
    """Synthesize a restrained, physically-inspired under-keycap glow core from slotmap."""
    d_out = ndi.distance_transform_edt(slotmap == 0).astype(np.float32)
    # Tight recessed switch-gap falloff so light hugs the crevice under keycap skirts
    # rather than flooding flat outer case bezels with uniform neon bars.
    gap = np.exp(-np.power(d_out / 3.4, 1.8)) * (slotmap == 0) * inside_body

    # Directional LED hotspot (south-facing = brighter under bottom edge of each key)
    shift_y = 0
    if led_orientation == "south":
        shift_y = 6
    elif led_orientation == "north":
        shift_y = -6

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


def main():
    parser = argparse.ArgumentParser(description="Build Linux Keyboards preset textures from source layers.")
    parser.add_argument("preset_dir", nargs="?", default=f"keyboards/{GALAXY70_ID}",
                        help="Path to preset folder (default: keyboards/05ac_024f)")
    args = parser.parse_args()

    preset_dir = os.path.abspath(args.preset_dir)
    src_dir = os.path.join(preset_dir, "source")
    manifest = load_manifest(preset_dir)
    dev_id = manifest.get("id", os.path.basename(preset_dir))
    led_orientation = str(manifest.get("ledOrientation", "south")).lower()

    base_path = os.path.join(src_dir, "base.png")
    idmap_path = os.path.join(src_dir, "idmap.png")
    for req in (base_path, idmap_path):
        if not os.path.exists(req):
            print(f"[{dev_id}] ERROR: missing required file {req}", file=sys.stderr)
            sys.exit(1)

    with Image.open(base_path) as base_img_file:
        base_raw = base_img_file.convert("RGBA")
    width = int(manifest.get("width", DEFAULT_WIDTH))
    height = int(manifest.get("height", 0))
    if height <= 0:
        height = max(128, int(round(width * base_raw.height / max(1, base_raw.width))))
        print(f"[{dev_id}] auto-computed size from base.png: {width}x{height}")

    base_img = base_raw.resize((width, height), Image.Resampling.LANCZOS)
    with Image.open(idmap_path) as idmap_img_file:
        idmap_img = idmap_img_file.convert("RGBA").resize((width, height), Image.Resampling.BILINEAR)

    size = (width, height)
    keys_img = load_source_layer(src_dir, "keys.png", "RGBA", size)
    glow_img = load_source_layer(src_dir, "glow.png", "RGBA", size)
    normal_img = load_source_layer(src_dir, "normal.png", "RGB", size)
    mask_img = load_source_layer(src_dir, "mask.png", "L", size)
    if mask_img is None:
        mask_img = load_source_layer(src_dir, "mask.jpeg", "L", size)

    idm_pixels = np.asarray(idmap_img).astype(np.int32)
    idm_rgb, idm_alpha = idm_pixels[..., :3], idm_pixels[..., 3]
    mask = (idm_alpha > 128) & (
        (idm_rgb.max(axis=-1) - idm_rgb.min(axis=-1) > 20) | (idm_rgb.mean(axis=-1) < 200)
    )
    label_map, label_count = ndi.label(mask)
    sizes = np.bincount(label_map.ravel())
    comps = [i for i in range(1, label_count + 1) if sizes[i] > MIN_KEY_COMPONENT_AREA]
    print(f"[{dev_id}] key components detected: {len(comps)}")
    if not comps:
        print(f"[{dev_id}] ERROR: no keycap blobs detected in idmap.png", file=sys.stderr)
        sys.exit(1)

    objects = ndi.find_objects(label_map)
    info = []
    for i in comps:
        bbox = objects[i - 1]
        ys, xs = np.nonzero(label_map[bbox] == i)
        cy = bbox[0].start + ys.mean()
        cx = bbox[1].start + xs.mean()
        info.append({"id": i, "cx": cx, "cy": cy,
                     "y0": bbox[0].start, "y1": bbox[0].stop, "x0": bbox[1].start, "x1": bbox[1].stop})
    info.sort(key=lambda key_info: key_info["cy"])

    use_g70 = (dev_id == GALAXY70_ID and len(comps) == GALAXY70_KEY_COUNT)
    num_rows = len(GALAXY70_SLOTS) if use_g70 else int(manifest.get("rows", 5))
    num_rows = max(1, min(num_rows, len(info)))
    ys = [key_info["cy"] for key_info in info]
    gaps = sorted(range(len(ys) - 1), key=lambda k: ys[k + 1] - ys[k], reverse=True)[:max(0, num_rows - 1)]
    bounds = sorted(gaps)
    rows = []
    start = 0
    for bound in bounds:
        rows.append(info[start:bound + 1])
        start = bound + 1
    rows.append(info[start:])
    rows = [row for row in rows if row]
    print(f"[{dev_id}] rows ({len(rows)}): {[len(row) for row in rows]}")

    if use_g70:
        expected_rows = [len(r) for r in GALAXY70_SLOTS]
        actual_rows = [len(r) for r in rows]
        if actual_rows != expected_rows:
            print(f"[{dev_id}] ERROR: Galaxy 70 row counts {actual_rows} do not match expected {expected_rows}", file=sys.stderr)
            sys.exit(1)

    slot_of_label = np.zeros(label_count + 1, dtype=np.uint8)
    rects = {}
    seq_slot = 1
    for row_index, row in enumerate(rows):
        row.sort(key=lambda key_info: key_info["cx"])
        for key_index, key_info in enumerate(row):
            if use_g70:
                slot = GALAXY70_SLOTS[row_index][key_index]
            else:
                slot = min(seq_slot, 143)
                seq_slot += 1
            slot_of_label[key_info["id"]] = slot
            x0, x1, y0, y1 = (
                key_info["x0"] / width, key_info["x1"] / width,
                key_info["y0"] / height, key_info["y1"] / height,
            )
            rects[slot] = [round(x0, 5), round(y0, 5), round(x1 - x0, 5), round(y1 - y0, 5)]

    raw_slotmap = slot_of_label[label_map]
    print(f"[{dev_id}] slots assigned: {len(rects)}")

    if keys_img is not None:
        key_distance, (nearest_y, nearest_x) = ndi.distance_transform_edt(raw_slotmap == 0, return_indices=True)
        nearest_slot = raw_slotmap[nearest_y, nearest_x]
        keys_pixels = np.asarray(keys_img)
        if keys_pixels[..., 3].min() < 250:
            keys_mask = keys_pixels[..., 3] > 128
        else:
            keys_mask = keys_pixels[..., :3].mean(axis=-1) < 245
        slotmap = np.where(keys_mask & (key_distance < 12.0), nearest_slot, np.uint8(0))
    else:
        print(f"[{dev_id}] keys.png omitted -> using idmap.png silhouette directly")
        slotmap = raw_slotmap

    distance_to_keys = ndi.distance_transform_edt(slotmap == 0).astype(np.float32)

    base_alpha = np.asarray(base_img)[..., 3].astype(np.float32) / 255.0
    if base_alpha.min() > 0.98:
        inside_body = np.ones((height, width), dtype=bool)
    else:
        inside_body = ndi.binary_erosion(base_alpha > 0.5, iterations=8)
    near_keys = (distance_to_keys < 24.0)

    if glow_img is not None:
        glow_pixels = np.asarray(glow_img).astype(np.float32)
        if glow_pixels[..., 3].min() < 250.0:
            glow_alpha = glow_pixels[..., 3] / 255.0
        else:
            print(f"[{dev_id}] glow.png is opaque -> deriving alpha from luminance")
            glow_alpha = glow_pixels[..., :3].max(axis=-1) / 255.0
        raw_core = np.clip(glow_alpha * near_keys, 0.0, 1.0)
    else:
        print(f"[{dev_id}] glow.png omitted -> synthesizing under-keycap glow ({led_orientation}-facing)")
        raw_core = synthesize_glow_core(slotmap, inside_body, led_orientation)

    if mask_img is not None:
        gap_from_mask = (1.0 - np.asarray(mask_img).astype(np.float32) / 255.0)
        gap_from_mask = np.clip((gap_from_mask - 0.15) / 0.70, 0.0, 1.0) * inside_body * near_keys
        raw_core = np.clip(np.maximum(raw_core, gap_from_mask * 0.90), 0.0, 1.0)

    gap_core = np.clip(ndi.gaussian_filter(raw_core, sigma=2.0) * (1.15 if glow_img is not None else 0.85), 0.0, 1.0)
    dist_in = ndi.distance_transform_edt(slotmap > 0).astype(np.float32)
    cap_rim_atten = np.where(slotmap > 0, np.exp(-dist_in / 4.5), 1.0)
    gap_core = np.clip(gap_core * cap_rim_atten, 0.0, 1.0)

    bloom_tight = ndi.gaussian_filter(gap_core, sigma=4.5)
    bloom_wide = ndi.gaussian_filter(gap_core, sigma=10.5)
    if glow_img is not None:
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

    if normal_img is None:
        print(f"[{dev_id}] normal.png omitted -> synthesizing keycap bevel normal map")
        normal_img = synthesize_normal_map(slotmap)

    base_img.save(os.path.join(preset_dir, "art_base.png"))
    slot_out = np.zeros((height, width, 3), dtype=np.uint8)
    slot_out[..., 0] = slotmap
    Image.fromarray(slot_out, "RGB").save(os.path.join(preset_dir, "art_slot.png"))
    Image.fromarray(glow_out, "RGB").save(os.path.join(preset_dir, "art_glow.png"))
    normal_img.save(os.path.join(preset_dir, "art_normal.png"))

    with open(os.path.join(preset_dir, "keyrects.json"), "w") as f:
        json.dump({str(k): rects[k] for k in sorted(rects)}, f)

    if manifest:
        manifest["width"] = width
        manifest["height"] = height
        manifest["keys"] = len(rects)
        save_manifest(preset_dir, manifest)

    print(f"[{dev_id}] compiled successfully -> {preset_dir}")


if __name__ == "__main__":
    main()
