# Creating a Keyboard Art Pack (Nano Banana 3 Guide)

Turn a single top-down product photo of any keyboard into a pixel-aligned, photorealistic art pack for **Linux Keyboards** using **Nano Banana 3** (multi-image output) and **Preset Lab** (`Ctrl+L` in Linux Keyboards) or `tools/build_art.py`.

---

## Before You Start

1. **Start from one clean, straight top-down product photo** with even, unlit studio lighting (RGB off, no perspective tilt, no harsh desk shadows).
2. **Fill in the `KEYBOARD HARDWARE SPEC` lines at the top of the prompt below** so the lighting pass matches your board's real LEDs, keycaps, plate, and case.
3. **Alpha note:** `base.png`, `keys.png`, and `glow.png` should be transparent PNGs (RGBA). *(If `glow.png` comes out white-on-black instead of transparent, `build_art.py` automatically converts luminance to alpha.)*

---

## All-in-One Copy-Paste Prompt (Nano Banana 3)

Attach your clean top-down product photo, fill in the `[...]` fields at the top, and paste this entire block into Nano Banana 3:

```text
KEYBOARD HARDWARE SPEC (follow strictly for all lighting & geometry passes):
- Model & layout:        [e.g. Epomaker Galaxy 70, 75% with rotary knob]
- LED orientation:       [south-facing (bottom edge of each key) | north-facing (top edge) | side-lit]
- Keycap type:           [opaque PBT/ABS (no light through tops) | shine-through legends | pudding (translucent skirts, opaque tops) | frosted/clear polycarbonate]
- Switch plate finish:   [white/reflective | frosted polycarbonate | brass/metallic | dark/black]
- Case material:         [opaque matte aluminum | opaque plastic | frosted acrylic / translucent polycarbonate]
- Extra hardware:        [e.g. top-right rotary knob (unlit), side accent strip (lit), none]

From the attached top-down keyboard product photo, generate 5 separate, pixel-for-pixel aligned PNG images at the exact same resolution, framing, and keycap positions (do not crop, resize, rotate, or shift any key between outputs):

1. `base.png` (Transparent PNG / RGBA): Clean cutout of the unlit keyboard chassis, keycaps, and knobs/badges on true transparency. Remove all desk background, drop shadows, and outer glow. Do not alter any keycap, legend, or colour.
2. `keys.png` (Transparent PNG / RGBA): ONLY the individual keycaps isolated on true transparency with crisp, accurate edges. Remove the case, bezel, plate, knobs, badges, and all gaps between keys.
3. `idmap.png` (Flat PNG): Unshaded per-key ID map. Make the background, case, knobs/badges, and all gaps pure white (#FFFFFF) or transparent. Fill each keycap's full silhouette with one solid, flat, saturated colour using a distinct hue from all adjacent keys (no gradients, shading, outlines, halos, or legends).
4. `glow.png` (Transparent PNG / RGBA): ONLY the pure white (#FFFFFF) RGB lighting pass with varying alpha, strictly following the KEYBOARD HARDWARE SPEC above. Imagine every key's LED is set to full-brightness white: bias each key's hotspot toward the specified LED orientation (bottom edge for south-facing, top edge for north-facing), show soft white light peeking out of switch gaps and reflecting off the plate/lower skirts/inner case walls, and match the specified keycap type (opaque tops stay fully transparent; shine-through lights only legends; pudding/clear lights skirts or bodies). Keep outer background and unlit hardware transparent; no colour tint, no keyboard texture, no dark shadows.
5. `normal.png` (Opaque PNG): Clean OpenGL tangent-space normal map (+X right in Red, +Y up in Green, +Z toward camera in Blue). Flat case surfaces, gaps, and flat keycap tops must be neutral flat blue (128, 128, 255); all four sloped keycap bevels, concave dishes, and recessed inner case walls must encode smooth outward-tilting normals. No diffuse colour, lighting, shadows, grain, or legends.
```

*(Optional 6th layer: if you want sharper switch-gap cores, ask for `mask.png` — pure black `#000000` only in the recessed switch gaps between keycaps and around inner case cutouts, pure white `#FFFFFF` everywhere else.)*

---

## Compiling & Installing the Preset

### Option A — In-App Preset Lab (Recommended)
1. Open **Linux Keyboards** and press **`Ctrl+L`** (or click the **Preset Lab** button).
2. Fill in Step 1 (or pick your plugged-in USB keyboard from **Detected HID**).
3. In Step 3 (**Source Layers**), click **Auto-fill from folder…** and select the folder where you saved the 5 PNGs.
4. Click **Compile & Install**, then **Preview on stage** (and **Export clean PR bundle…** when ready to contribute).

### Option B — Command Line
Place the generated PNGs in `keyboards/<vid>_<pid>/source/` alongside `manifest.json`, then run:

```bash
python3 tools/build_art.py keyboards/<vid>_<pid>
./install.sh <vid>_<pid>
```

`build_art.py` outputs the runtime files directly into `keyboards/<vid>_<pid>/`:
- `art_base.png` — resized RGBA base render
- `art_slot.png` — pixel-exact LED slot map (`R` = slot ID, snapped onto `keys.png`)
- `art_glow.png` — 3-channel packed lighting map (`R` = gap core, `G` = multi-scale bloom, `B` = skirt edge-wrap)
- `art_normal.png` — resized tangent-space normal map
- `keyrects.json` — normalised `[x, y, w, h]` hit-test and optical lightmap rectangles

---

## Troubleshooting

- **Glow cuts sharply at keycap edges**: Ensure `keys.png` is pixel-aligned to `base.png`; `build_art.py` snaps `idmap.png` onto `keys.png`'s silhouette to remove 1–2 px drift.
- **Key count mismatch**: Check `idmap.png` for two adjacent keys that merged into one colour blob, or a rotary knob/badge that got coloured like a keycap.
- **Inverted bevel highlights**: If `normal.png` came out in DirectX convention (`-Y` up), invert its Green channel (`255 - G`).
