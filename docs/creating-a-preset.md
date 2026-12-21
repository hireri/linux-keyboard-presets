# Creating a Keyboard Art Pack (Nano Banana 3 Guide)

Turn a single top-down product photo of any keyboard into a pixel-aligned art pack for **Linux Keyboards** using **Nano Banana 3** and **Preset Lab** (`Ctrl+L` in Linux Keyboards) or `tools/build_art.py`.

---

## Only 2 Images Are Required

`build_art.py` automatically synthesizes pixel-perfect under-keycap glow (`art_glow.png`, with south/north/center LED bias) and 3D keycap bevel normals (`art_normal.png`) directly from your keycap layout — eliminating cross-layer drift.

- **Required (2 images):**
  1. `base.png` — clean unlit top-down keyboard cutout (transparent PNG)
  2. `idmap.png` — flat distinct colour per keycap on pure white/transparent (same exact framing & dimensions as `base.png`)
- **Optional (only if needed):**
  - `glow.png` — only needed for shine-through legends, pudding keycaps, or translucent cases
  - `normal.png` — only needed for unusual sculpted bevels
  - `keys.png` / `mask.png` — optional edge/gap refinement

---

## All-in-One Copy-Paste Prompt (Nano Banana 3)

Attach your clean top-down product photo (even unlit studio lighting, RGB off, no perspective tilt) and paste:

```text
From the attached top-down keyboard product photo, generate 2 separate, pixel-for-pixel aligned PNG images at the exact same resolution, framing, margins, and keycap positions (do not crop, resize, rotate, or shift any key between outputs):

1. `base.png` (Transparent PNG / RGBA): Clean cutout of the unlit keyboard chassis, keycaps, and knobs/badges on true transparency. Remove all desk background, drop shadows, and outer glow. Do not alter any keycap, legend, or colour.
2. `idmap.png` (Flat PNG): Unshaded per-key ID map at the EXACT same pixel coordinates as base.png. Make the background, keyboard case, knobs/badges, and all gaps between keys pure white (#FFFFFF) or transparent. Fill each individual keycap's full silhouette with one solid, flat, saturated colour — use a distinct hue from all adjacent keys so neighbours never merge (no gradients, no shading, no outlines, no halos, no legends).
```

*(For shine-through legends, pudding keycaps, or translucent cases, enable **"Also generate custom glow.png & normal.png"** in Preset Lab's Prompt Builder.)*

---

## Compiling & Installing

### Option A — In-App Preset Lab
1. Open **Linux Keyboards** and press **`Ctrl+L`**.
2. Choose your backend (`QMK / VIA` → import `via.json` to auto-fill Name, VID/PID, and Rows).
3. In **Source Layers**, drop in `base.png` and `idmap.png` (or click **Auto-fill from folder…**).
4. Click **Compile & Install**, then **Preview on stage**.

### Option B — Command Line
```bash
python3 tools/build_art.py keyboards/<vid>_<pid>
./install.sh <vid>_<pid>
```

---

## Troubleshooting

- **Keys skew or drift across rows**: `idmap.png` had slightly different margins/framing than `base.png`. Re-generate `idmap.png` with `base.png` attached as the direct reference so both images share identical pixel coordinates.
- **Key count mismatch**: Check `idmap.png` for two adjacent keys that merged into one colour blob, or a rotary knob/badge coloured like a keycap.
