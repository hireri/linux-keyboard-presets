# Creating a Keyboard Art Pack (Nano Banana Guide)

Turn a single top-down product photo of any keyboard into a pixel-aligned, photorealistic art pack for **Linux Keyboards** using Nano Banana (or any image-to-image model) and `tools/build_art.py`.

---

## Before You Start

1. **Use one clean, straight top-down product photo** with even, unlit studio lighting (RGB turned off, no perspective tilt, no harsh desk shadows).
2. **Attach `base.png` to every prompt below.** Never generate a layer from scratch — every output must preserve the exact canvas size, framing, and pixel alignment of `base.png`.
3. **Alpha vs. opaque PNGs:**
   - `base.png`, `keys.png`, `glow.png` → **Transparent PNG (RGBA)**. *(If your generator draws a fake grey-and-white checkerboard instead of real alpha, ask for a solid `#FFFFFF` or `#00FF00` background and key it out cleanly.)*
   - `idmap.png`, `normal.png` → **Opaque PNG** (or transparent outside the chassis).
   - `mask.jpeg` / `mask.png` *(optional)* → **Opaque B&W**.

---

## Step 0 — Fill Out the Keyboard Spec Form

Copy this block, fill in your keyboard's physical details, and paste it at the start of your Nano Banana session (or above the `glow.png` and `normal.png` prompts). This tells the model where light actually exits your board.

```text
KEYBOARD HARDWARE SPEC (follow strictly for all lighting & geometry passes):
- Model & layout:        [e.g. Epomaker Galaxy 70, 75% with rotary knob]
- LED orientation:       [south-facing (bottom edge of each key) | north-facing (top edge) | side-lit]
- Keycap type:           [opaque PBT/ABS (no light through tops) | shine-through legends | pudding (translucent skirts, opaque tops) | frosted/clear polycarbonate]
- Switch plate finish:   [white/reflective | frosted polycarbonate | brass/metallic | dark/black]
- Case material:         [opaque matte aluminum | opaque plastic | frosted acrylic / translucent polycarbonate]
- Extra hardware:        [e.g. top-right rotary knob (unlit), side accent strip (lit), none]
```

---

## Copy-Paste Nano Banana Prompts

Attach your clean product photo for Step 1, then attach the resulting `base.png` to Steps 2–6.

### 1. `base.png` — Clean cutout (RGBA)

```text
Remove the background completely from the attached top-down keyboard image and output a clean transparent PNG (RGBA) at the exact same resolution and framing. Keep only the keyboard chassis, keycaps, and any knobs or badges. Remove all desk surfaces, drop shadows, and outer glow. Do not crop, resize, rotate, or alter any keycap, legend, or colour.
```

### 2. `keys.png` — Isolated keycaps (RGBA)

```text
Using the attached base.png at the exact same resolution, framing, and pixel alignment, isolate ONLY the keycaps on a completely transparent background (RGBA PNG). Remove the entire keyboard case, bezel, plate, rotary knobs, badges, and gaps between keys so only the individual keycaps remain with crisp, accurate edges. Do not move, resize, redraw, or re-render any keycap or legend.
```

### 3. `idmap.png` — Flat per-key colour ID map (PNG)

```text
Using the attached base.png at the exact same resolution and pixel alignment, replace the image with a flat, unshaded per-key ID map. Make the background, keyboard case, knobs/badges, and all gaps between keys pure white (#FFFFFF) or transparent. Fill every individual keycap's full silhouette with one solid, flat, saturated colour — use a distinct hue from its neighbours so adjacent keys never share a colour. No gradients, no shading, no lighting, no anti-aliased halos, no outlines, and no text or legends. Do not move, resize, or merge any keys.
```

### 4. `glow.png` — White emissive light pass (RGBA)

Paste your filled-out **Keyboard Hardware Spec** from Step 0 right above this prompt so the model places hotspots accurately (e.g. bottom-biased for south-facing LEDs, lit legends for shine-through caps, or diffused walls for translucent cases).

```text
Using the attached base.png at the exact same resolution and pixel alignment, and following the KEYBOARD HARDWARE SPEC above, generate ONLY the white RGB lighting pass on a transparent background (RGBA PNG). Imagine every key's LED is set to pure white (#FFFFFF) at full brightness:
- Bias each key's brightest hotspot toward the specified LED orientation (bottom edge for south-facing, top edge for north-facing).
- Show soft white light peeking out of the switch gaps, reflecting off the switch plate, and wrapping onto the lower keycap skirts and inner case walls.
- Match the specified keycap type: keep flat keycap tops completely transparent for opaque keycaps; illuminate ONLY the legends for shine-through keycaps; illuminate translucent skirts/bodies for pudding or clear keycaps.
- Keep the outer background and any unlit hardware (knobs, badges) completely transparent.
- Pure white (#FFFFFF) with varying alpha only — no colour tint, no keyboard texture, no dark shadows. Do not shift or resize any key.
```

### 5. `normal.png` — Tangent-space normal map (PNG)

```text
Using the attached base.png at the exact same resolution and pixel alignment, generate a clean tangent-space normal map (OpenGL convention: +X right in Red, +Y up in Green, +Z toward camera in Blue). Flat case surfaces, switch gaps, and flat keycap top faces must be neutral flat blue (128, 128, 255). Every keycap's four sloped bevel walls, concave dish (if any), and the recessed inner case walls must encode smooth outward-tilting normals. No diffuse colour, no shadows, no lighting, no texture grain, and no legends. Keep pixel-for-pixel alignment with base.png.
```

### 6. `mask.png` — Gap-line sharpener *(optional)*

```text
Using the attached base.png at the exact same resolution and pixel alignment, output a clean black-and-white gap mask: pure black (#000000) ONLY in the dark recessed switch gaps between keycaps and around the inner case cutouts, and pure white (#FFFFFF) everywhere else (all keycaps and the outer case). No shading, no legends, no grey gradients.
```

---

## Compiling & Installing the Preset

Place the generated source files in `keyboards/<vid>_<pid>/source/`:

```text
keyboards/<vid>_<pid>/
├── manifest.json          # Metadata + optional "specs": { ... }
└── source/
    ├── base.png
    ├── keys.png
    ├── idmap.png
    ├── glow.png
    ├── normal.png
    └── mask.png           # optional
```

Then compile and install:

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

- **Glow cuts sharply at keycap edges**: Ensure `keys.png` is present and pixel-aligned to `base.png`; `build_art.py` snaps `idmap.png` onto `keys.png`'s silhouette to remove 1–2 px drift.
- **Key count mismatch**: Check `idmap.png` for two adjacent keys that merged into one colour blob, or a rotary knob/badge that got coloured like a keycap.
- **Inverted bevel highlights**: If `normal.png` came out in DirectX convention (`-Y` up), invert its Green channel (`255 - G`).
