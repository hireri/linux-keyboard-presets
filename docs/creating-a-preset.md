# Creating a Keyboard Art Pack (Nano Banana / Gemini Guide)

This guide explains how to turn a single top-down product photo of any keyboard into a pixel-aligned, photorealistic art pack for Linux Keyboards using **Nano Banana** (or any image-to-image model) and `tools/build_art.py`.

---

## The Golden Rules

Before generating anything:

1. **Start from one clean, straight top-down product image** (`base.png`) with even, unlit studio lighting (no RGB turned on, no harsh desk shadows, no perspective tilt).
2. **Always attach `base.png` as the image-to-image reference for every other layer.** Never generate a layer from scratch — every output must have the **exact same canvas dimensions, framing, and pixel alignment**.
3. **Transparent PNGs vs opaque PNGs — which should be which?**

   > *Can these be transparent PNGs?*
   > **Yes — and three of them *should* be!** Specifically:
   > - **`base.png`** → **Transparent PNG** (keyboard chassis cut out cleanly on alpha, no drop shadow or background) so the keyboard floats directly over any desktop theme (Darkly, Breeze, light or dark).
   > - **`keys.png`** → **Transparent PNG** (ONLY the keycaps isolated on alpha). This is critical: image-to-image `idmap` passes often drift by 1–2 px at keycap edges, so `tools/build_art.py` uses `idmap.png` only to label which key is which, and projects those labels onto `keys.png`'s pixel-exact alpha silhouette!
   > - **`glow.png`** → **Transparent PNG** (white emissive glow on alpha, transparent over the flat keycap centers and outside the case) — OR white-on-pure-black if your generator struggles with clean alpha edges (both work cleanly; alpha is preferred because it avoids dark fringing).
   > - **`normal.png`** → **Opaque PNG** (or transparent outside the chassis) with flat neutral `(128, 128, 255)` on flat surfaces. Tangent-space normal maps encode XYZ vectors in RGB, so transparency on gaps doesn't help and can cause premultiplied-alpha artefacts.
   > - **`idmap.png`** → **Opaque or transparent PNG** with flat unshaded colours per keycap on pure white or transparent background.
   > - **`mask.jpeg` / `mask.png`** *(optional)* → **Opaque B&W** (pure black lines in the switch gaps between keycaps on pure white). Helps sharpen the under-keycap gap core.

   *Tip if Nano Banana outputs a checkerboard instead of true alpha:* ask for a **solid pure white (`#FFFFFF`) or solid chroma-green (`#00FF00`) background** and knock it out cleanly in GIMP / Krita / Python, rather than letting the model paint a fake grey-and-white checkerboard!

---

## The Source Layers (`source/`)

Place all source files inside `keyboards/<vid>_<pid>/source/`:

| File | Format | Purpose |
|---|---|---|
| `base.png` | Transparent PNG (RGBA) | Unlit top-down keyboard with background removed |
| `keys.png` | Transparent PNG (RGBA) | Only the keycaps (same framing as `base.png`), used for pixel-exact key masks |
| `idmap.png` | PNG (RGBA) | Each keycap filled with one flat, distinct colour (used to assign LED slots) |
| `glow.png` | Transparent PNG (RGBA) | White under-keycap glow peeking out of switch gaps & lower bevels |
| `normal.png` | PNG (RGB/RGBA) | Tangent-space normal map of the case and keycap bevels |
| `mask.jpeg` *(optional)* | Greyscale/RGB | Crisp black lines along the switch gaps between keycaps on white |

---

## Refined Nano Banana Prompts

Attach your clean product photo (`base.png`) to every prompt below.

### Step 1 — `base.png` (Background removal)

> Remove the background completely from this top-down keyboard image and output a clean transparent PNG at the exact same resolution and framing. Keep only the keyboard chassis, keycaps, and any knobs/badges. Remove all desk surfaces, drop shadows, and outer glow. Do not crop, resize, rotate, or alter any keycap, legend, or colour.

### Step 2 — `keys.png` (Isolated keycaps layer)

> Using the attached `base.png` at the exact same resolution, framing, and pixel alignment, isolate ONLY the keycaps on a completely transparent background (PNG with alpha). Remove the entire keyboard case, bezel, plate, and gaps between keys so only the individual keycaps remain with crisp, accurate edges. Do not move, resize, redraw, or re-render any keycap or legend.

### Step 3 — `idmap.png` (Per-key flat colour ID map)

> Using the attached `base.png` at the exact same resolution and pixel alignment, replace the image with a flat, unshaded per-key ID map. Make the background, keyboard case, and all gaps between keys pure white (`#FFFFFF`) or transparent. Fill every individual keycap's full silhouette with one solid, flat, saturated colour — use a distinct hue from its neighbours so adjacent keys never share a colour. No gradients, no shading, no lighting, no anti-aliased halos, no outlines, and no text or legends. Do not move, resize, or merge any keys.

*Why this works:* `build_art.py` finds each connected colour blob, groups them into rows by centroid Y, sorts left-to-right by centroid X, and projects the resulting slot IDs onto `keys.png`'s exact alpha mask. Colours do **not** need specific hex codes—adjacent keys just need to be clearly separated.

### Step 4 — `glow.png` (Under-keycap emissive glow)

> Using the attached `base.png` at the exact same resolution and pixel alignment, generate ONLY the white under-keycap RGB glow pass on a transparent background (RGBA PNG). Imagine every key has a bright white LED underneath its switch: show soft white light peeking out of the gaps between keycaps, wrapping gently around the sloped lower edges/skirts of each keycap, and spilling softly onto the inner walls of the case cutout. Keep the flat top faces of the keycaps completely transparent (no light shining through the opaque keycap centers) and keep the outer background transparent. Pure white (`#FFFFFF`) with varying alpha only — no colour tint, no keyboard texture, no legends. Do not shift or resize any key.

*Note:* If Nano Banana produces a white-on-black image instead of transparent RGBA, that's easy to convert—just use luminance as the alpha channel.

### Step 5 — `normal.png` (Tangent-space normal map)

> Using the attached `base.png` at the exact same resolution and pixel alignment, generate a clean tangent-space normal map (OpenGL convention: +X right in Red, +Y up in Green, +Z toward camera in Blue). Flat case surfaces, gaps, and flat keycap top faces must be neutral flat blue (`128, 128, 255`). Every keycap's four sloped bevel walls and the recessed inner case walls must encode smooth outward-tilting normals. No diffuse colour, no shadows, no lighting, no texture grain, and no legends. Keep pixel-for-pixel alignment with `base.png`.

### Step 6 — `mask.jpeg` *(optional gap-line sharpener)*

> Using the attached `base.png` at the exact same resolution and pixel alignment, output a clean black-and-white gap mask: pure black (`#000000`) ONLY in the dark recessed switch gaps between keycaps and around the case cutouts, and pure white (`#FFFFFF`) everywhere else (all keycaps and the outer case). No shading, no legends, no grey gradients.

---

## Compiling the Preset

Once your layers are in `keyboards/<vid>_<pid>/source/`:

1. Create `keyboards/<vid>_<pid>/manifest.json` (see [`examples/sample-60-percent/manifest.json`](../examples/sample-60-percent/manifest.json)).
2. Run the texture compiler:
   ```bash
   python3 tools/build_art.py keyboards/<vid>_<pid>
   ```
   This generates:
   - `art_base.png` — resized RGBA base render (`1596×640` or your target aspect ratio)
   - `art_slot.png` — R channel = LED slot ID, pixel-aligned to `keys.png`
   - `art_glow.png` — packed 3-channel lighting map (`R` = tight gap core, `G` = multi-scale bloom, `B` = smoothly ramped keycap skirt wrap)
   - `art_normal.png` — resized tangent-space normal map
   - `keyrects.json` — normalised `[x, y, w, h]` hit-test and lightmap rectangles per slot
3. Install and test in Linux Keyboards:
   ```bash
   ./install.sh <vid>_<pid>
   cd ../linux-keyboards && ./run.sh
   ```

## Common Issues & Fixes

- **Glow cuts sharply along keycap edges**: Make sure `keys.png` is present and pixel-aligned to `base.png`—`build_art.py` uses `keys.png` to eliminate 1–2 px `idmap.png` drift.
- **Key count mismatch in `build_art.py`**: Check that no two adjacent keys in `idmap.png` bled together into one blob, and that rotary knobs or badges aren't coloured like keycaps.
- **Inverted bevel highlights**: If `normal.png` came out in DirectX convention (`-Y` up), invert its Green channel (`255 - G`).
