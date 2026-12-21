# Linux Keyboard Presets

Community keyboard art packs and VIA layout definitions for [Linux Keyboards](../linux-keyboards).

When Linux Keyboards detects a keyboard, it looks up its `<vid>_<pid>` folder in `~/.local/share/linux-keyboards/keyboards/`. If a preset is installed, the app renders the photorealistic shader keyboard with per-key underglow; otherwise it automatically falls back to its built-in generic vector keyboard.

## Installing Presets

Install every preset in this repo:
```bash
./install.sh --all
```

Or install a single keyboard by `vid_pid`:
```bash
./install.sh 05ac_024f
```

This copies the runtime files (`manifest.json`, `art_*.png`, `keyrects.json`, and optional `via.json`) into `~/.local/share/linux-keyboards/keyboards/<vid>_<pid>/`.

## Available Keyboards

| ID (`vid_pid`) | Keyboard | Backend | Art Pack | VIA JSON |
|---|---|---|---|---|
| `05ac_024f` | Epomaker Galaxy 70 | `galaxy70` | Yes | — |

## How a Preset Works

Each keyboard lives under `keyboards/<vid>_<pid>/` (lowercase 4-digit hex USB Vendor ID and Product ID):

```text
keyboards/05ac_024f/
├── manifest.json     # Keyboard metadata (name, vid, pid, backend, dimensions)
├── art_base.png      # RGBA top-down keyboard render (transparent outside chassis)
├── art_slot.png      # RGB  R = LED slot index (0 = not a keycap), pixel-aligned to base
├── art_glow.png      # RGB  R = tight gap core, G = multi-scale bloom, B = skirt edge wrap
├── art_normal.png    # RGB  tangent-space normal map (OpenGL +X right, +Y up)
├── keyrects.json     # Per-slot normalised bounding rects [x, y, w, h] for hit-testing & lightmap
├── via.json          # (Optional, VIA keyboards) Standard VIA/KLE JSON definition
└── source/           # (Optional, dev-only) Raw source layers used by tools/build_art.py
```

At runtime, Linux Keyboards' shader ([`art.frag`](../linux-keyboards/app/shaders/art.frag)) combines these 4 textures with a live 144×1 colour LUT and a 160×64 blurred optical lightmap to render realistic under-keycap RGB glow, smooth neighbour colour mixing, and normal-mapped bevel bounce at 60 FPS.

## Creating a New Preset

1. **Generate the image layers from a product photo**: follow the step-by-step [Art Pack Creation Guide](docs/creating-a-preset.md).
2. **See a complete minimal example**: inspect [`examples/sample-60-percent/`](examples/sample-60-percent/README.md).
3. **Compile source layers into shader textures**: run `python3 tools/build_art.py keyboards/<vid>_<pid>`.
4. **Register it in [`index.json`](index.json)** and test it with `./install.sh <vid>_<pid>`.

## License

[MIT](LICENSE)
