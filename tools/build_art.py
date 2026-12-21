#!/usr/bin/env python3
"""Compile raw keyboard source layers into shader-ready Linux Keyboards preset textures.

Usage:
    python3 tools/build_art.py keyboards/05ac_024f

Inputs  (<preset>/source/): base.png, keys.png, idmap.png, glow.png, normal.png, [mask.png|mask.jpeg]
Outputs (<preset>/):
  art_base.png    RGBA  base render, downscaled to target width/height
  art_slot.png    RGB   R = LED slot index (0 = no key), pixel-aligned to keys.png
  art_glow.png    RGB   R = tight gap core, G = multi-scale bloom, B = keycap skirt wrap
  art_normal.png  RGB   tangent-space normal map, downscaled
  keyrects.json   per-slot bounding rect (normalised 0..1) for hit-testing & lightmap
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image
from scipy import ndimage as ndi

# Galaxy 70 (05ac_024f) physical row-to-LED-slot table (left to right, 6 rows = 82 keys).
# For VIA/generic keyboards without a custom slot map, sequential slots 1..N are assigned.
GALAXY70_SLOTS = [
    [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 112],
    [19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 103, 117, 118],
    [37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 67, 119, 121],
    [55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 85],
    [73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 101],
    [91, 92, 93, 94, 95, 96, 98, 102, 100, 99],
]


def load_manifest(preset_dir):
    path = os.path.join(preset_dir, "manifest.json")
    if os.path.exists(path):
        with open(path) as f:
            return json.load(f)
    return {}


def save_manifest(preset_dir, manifest):
    path = os.path.join(preset_dir, "manifest.json")
    with open(path, "w") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")


def main():
    parser = argparse.ArgumentParser(description="Build Linux Keyboards preset textures from source layers.")
    parser.add_argument("preset_dir", nargs="?", default="keyboards/05ac_024f",
                        help="Path to preset folder (default: keyboards/05ac_024f)")
    args = parser.parse_args()

    preset_dir = os.path.abspath(args.preset_dir)
    src_dir = os.path.join(preset_dir, "source")
    manifest = load_manifest(preset_dir)
    dev_id = manifest.get("id", os.path.basename(preset_dir))

    base_path = os.path.join(src_dir, "base.png")
    if not os.path.exists(base_path):
        print(f"[{dev_id}] ERROR: missing {base_path}", file=sys.stderr)
        sys.exit(1)

    base_raw = Image.open(base_path).convert("RGBA")
    W = int(manifest.get("width", 1596))
    H = int(manifest.get("height", 0))
    if H <= 0:
        H = max(128, int(round(W * base_raw.height / max(1, base_raw.width))))
        print(f"[{dev_id}] auto-computed height from base.png aspect ratio: {W}x{H}")

    base = base_raw.resize((W, H), Image.Resampling.LANCZOS)
    keys = Image.open(os.path.join(src_dir, "keys.png")).convert("RGBA").resize((W, H), Image.Resampling.LANCZOS)
    idm = Image.open(os.path.join(src_dir, "idmap.png")).convert("RGBA").resize((W, H), Image.Resampling.BILINEAR)
    nrm = Image.open(os.path.join(src_dir, "normal.png")).convert("RGB").resize((W, H), Image.Resampling.LANCZOS)
    glw = Image.open(os.path.join(src_dir, "glow.png")).convert("RGBA").resize((W, H), Image.Resampling.LANCZOS)

    mask_path = os.path.join(src_dir, "mask.png")
    if not os.path.exists(mask_path):
        mask_path = os.path.join(src_dir, "mask.jpeg")
    msk = Image.open(mask_path).convert("L").resize((W, H), Image.Resampling.LANCZOS) if os.path.exists(mask_path) else None

    a = np.asarray(idm).astype(np.int32)
    rgb, al = a[..., :3], a[..., 3]
    mask = (al > 128) & ((rgb.max(axis=-1) - rgb.min(axis=-1) > 20) | (rgb.mean(axis=-1) < 200))
    lab, n = ndi.label(mask)
    sizes = np.bincount(lab.ravel())
    comps = [i for i in range(1, n + 1) if sizes[i] > 300]
    print(f"[{dev_id}] key components detected: {len(comps)}")
    if not comps:
        print(f"[{dev_id}] ERROR: no keycap blobs detected in idmap.png", file=sys.stderr)
        sys.exit(1)

    objs = ndi.find_objects(lab)
    info = []
    for i in comps:
        sl = objs[i - 1]
        ys, xs = np.nonzero(lab[sl] == i)
        cy = sl[0].start + ys.mean()
        cx = sl[1].start + xs.mean()
        info.append({"id": i, "cx": cx, "cy": cy,
                     "y0": sl[0].start, "y1": sl[0].stop, "x0": sl[1].start, "x1": sl[1].stop})
    info.sort(key=lambda d: d["cy"])

    # Cluster into rows by largest vertical centroid gaps
    use_g70 = (dev_id == "05ac_024f" and len(comps) == 82)
    num_rows = len(GALAXY70_SLOTS) if use_g70 else int(manifest.get("rows", 5))
    num_rows = max(1, min(num_rows, len(info)))
    ys = [d["cy"] for d in info]
    gaps = sorted(range(len(ys) - 1), key=lambda k: ys[k + 1] - ys[k], reverse=True)[:max(0, num_rows - 1)]
    bounds = sorted(gaps)
    rows = []
    start = 0
    for b in bounds:
        rows.append(info[start:b + 1])
        start = b + 1
    rows.append(info[start:])
    rows = [r for r in rows if r]
    print(f"[{dev_id}] rows ({len(rows)}): {[len(r) for r in rows]}")

    slot_of_lab = np.zeros(n + 1, dtype=np.uint8)
    rects = {}
    seq_slot = 1
    for r_idx, r in enumerate(rows):
        r.sort(key=lambda d: d["cx"])
        for k_idx, d in enumerate(r):
            if use_g70:
                slot = GALAXY70_SLOTS[r_idx][k_idx]
            else:
                slot = min(seq_slot, 143)
                seq_slot += 1
            slot_of_lab[d["id"]] = slot
            x0, x1, y0, y1 = d["x0"] / W, d["x1"] / W, d["y0"] / H, d["y1"] / H
            rects[slot] = [round(x0, 5), round(y0, 5), round(x1 - x0, 5), round(y1 - y0, 5)]

    raw_slotmap = slot_of_lab[lab]
    print(f"[{dev_id}] slots assigned: {len(rects)}")

    # Project slot IDs onto keys.png alpha so boundaries match base.png pixel-for-pixel
    d_id, (iy_id, ix_id) = ndi.distance_transform_edt(raw_slotmap == 0, return_indices=True)
    nearest_slot = raw_slotmap[iy_id, ix_id]
    keys_arr = np.asarray(keys)
    if keys_arr[..., 3].min() < 250:
        keys_mask = keys_arr[..., 3] > 128
    else:
        print(f"[{dev_id}] note: keys.png has no alpha channel, using non-white mask")
        keys_mask = keys_arr[..., :3].mean(axis=-1) < 245
    keys_opa = keys_mask & (d_id < 12.0)
    slotmap = np.where(keys_opa, nearest_slot, np.uint8(0))

    d1 = ndi.distance_transform_edt(slotmap == 0).astype(np.float32)

    base_alpha = np.asarray(base)[..., 3].astype(np.float32) / 255.0
    if base_alpha.min() > 0.98:
        inside_body = np.ones((H, W), dtype=bool)
    else:
        inside_body = ndi.binary_erosion(base_alpha > 0.5, iterations=8)
    near_keys = (d1 < 24.0)

    glw_arr = np.asarray(glw).astype(np.float32)
    if glw_arr[..., 3].min() < 250.0:
        ga = glw_arr[..., 3] / 255.0
    else:
        print(f"[{dev_id}] note: glow.png is opaque, deriving alpha from luminance")
        ga = glw_arr[..., :3].max(axis=-1) / 255.0

    if msk is not None:
        gap_from_mask = (1.0 - np.asarray(msk).astype(np.float32) / 255.0)
        gap_from_mask = np.clip((gap_from_mask - 0.15) / 0.70, 0.0, 1.0) * inside_body * near_keys
        raw_core = np.clip(np.maximum(ga * near_keys, gap_from_mask * 0.90), 0.0, 1.0)
    else:
        raw_core = np.clip(ga * near_keys, 0.0, 1.0)

    gap_core = np.clip(ndi.gaussian_filter(raw_core, sigma=2.4) * 1.15, 0.0, 1.0)
    dist_in = ndi.distance_transform_edt(slotmap > 0).astype(np.float32)
    cap_rim_atten = np.where(slotmap > 0, np.exp(-dist_in / 5.0), 1.0)
    gap_core = np.clip(gap_core * cap_rim_atten, 0.0, 1.0)

    bloom_tight = ndi.gaussian_filter(gap_core, sigma=5.0)
    bloom_wide = ndi.gaussian_filter(gap_core, sigma=11.5)
    bloom = np.clip((bloom_tight * 1.25 + bloom_wide * 0.72) * (base_alpha > 0.1), 0.0, 1.0)

    edge_ramp = np.clip(dist_in / 3.0, 0.0, 1.0)
    edge_wrap = np.where(slotmap > 0, edge_ramp * np.exp(-dist_in / 11.0), 0.0)
    edge_wrap = np.clip(edge_wrap, 0.0, 1.0)

    glow_out = np.zeros((H, W, 3), dtype=np.uint8)
    glow_out[..., 0] = (gap_core * 255.0).astype(np.uint8)
    glow_out[..., 1] = (bloom * 255.0).astype(np.uint8)
    glow_out[..., 2] = (edge_wrap * 255.0).astype(np.uint8)

    base.save(os.path.join(preset_dir, "art_base.png"))
    slot_out = np.zeros((H, W, 3), dtype=np.uint8)
    slot_out[..., 0] = slotmap
    Image.fromarray(slot_out, "RGB").save(os.path.join(preset_dir, "art_slot.png"))
    Image.fromarray(glow_out, "RGB").save(os.path.join(preset_dir, "art_glow.png"))
    nrm.save(os.path.join(preset_dir, "art_normal.png"))

    with open(os.path.join(preset_dir, "keyrects.json"), "w") as f:
        json.dump({str(k): rects[k] for k in sorted(rects)}, f)

    # Keep manifest dimensions & key count in sync
    if manifest:
        manifest["width"] = W
        manifest["height"] = H
        manifest["keys"] = len(rects)
        save_manifest(preset_dir, manifest)

    print(f"[{dev_id}] compiled successfully -> {preset_dir}")


if __name__ == "__main__":
    main()
