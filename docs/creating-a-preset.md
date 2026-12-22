# Creating a Keyboard Preset and Art Pack

A preset lets Linux Keyboards detect a board's layout, capabilities, and optional art pack without changing C++ code.

## 1. Layout and manifest (required)

Create `keyboards/<vid>_<pid>/` using lowercase 4-digit hex USB IDs.

- `manifest.json`: `id`, `name`, `vendorId`, `productId`, `backend` (`via`, `bytetech_he`, `galaxy70`, or `logitech_hidpp`), plus optional `hid`, `capabilities`, and `specs`. See [`keyboards/372e_103e/manifest.json`](../keyboards/372e_103e/manifest.json) for a Hall-Effect example.
- `layout.json` (for preset-driven backends like `bytetech_he`) or `via.json` (for QMK/VIA boards).

Even without any PNG art pack, `manifest.json` plus `layout.json` or `via.json` is enough for the generic vector keyboard renderer and full protocol controls.

## 2. Art pack layers (optional)

`tools/build_art.py` generates under-keycap glow (`art_glow.png`) and keycap bevel normals (`art_normal.png`) directly from your keycap map, so you only need 2 source images:

- `base.png`: unlit top-down keyboard cutout (transparent RGBA PNG)
- `idmap.png`: flat distinct colour per keycap on pure white or transparent, at the exact same dimensions and framing as `base.png`

Optional overrides if needed:
- `glow.png`: for shine-through legends, pudding keycaps, or translucent cases
- `normal.png`: for unusual sculpted bevels
- `keys.png` / `mask.png`: edge or gap refinement

### Prompt for generating the 2 source layers

Attach a clean, unlit top-down product photo (RGB off, no perspective tilt) and paste:

```text
From the attached top-down keyboard product photo, generate 2 separate, pixel-for-pixel aligned PNG images at the exact same resolution, framing, margins, and keycap positions (do not crop, resize, rotate, or shift any key between outputs):

1. `base.png` (Transparent PNG / RGBA): Clean cutout of the unlit keyboard chassis, keycaps, and knobs/badges on true transparency. Remove all desk background, drop shadows, and outer glow. Do not alter any keycap, legend, or colour.
2. `idmap.png` (Flat PNG): Unshaded per-key ID map at the EXACT same pixel coordinates as base.png. Make the background, keyboard case, knobs/badges, and all gaps between keys pure white (#FFFFFF) or transparent. Fill each individual keycap's full silhouette with one solid, flat, saturated colour — use a distinct hue from all adjacent keys so neighbours never merge (no gradients, no shading, no outlines, no halos, no legends).
```

## 3. Compiling and installing

### In-app Preset Lab
1. Open Linux Keyboards and press `Ctrl+L`.
2. Choose your backend (for `QMK / VIA`, import `via.json` to prefill Name, VID/PID, and Rows).
3. In Source Layers, drop in `base.png` and `idmap.png` (or click Auto-fill from folder).
4. Click Compile & Install, then Preview on stage.

### Command line
```bash
python3 tools/build_art.py keyboards/<vid>_<pid>
python3 tools/validate_presets.py
./install.sh <vid>_<pid>
```

## Troubleshooting

- Keys skew or drift across rows: `idmap.png` has different margins or framing than `base.png`. Regenerate `idmap.png` using `base.png` directly as the reference image so coordinates match pixel for pixel.
- Key count mismatch: check `idmap.png` for two adjacent keys sharing a colour blob, or a knob/badge coloured like a keycap.
