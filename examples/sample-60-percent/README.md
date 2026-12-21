# Sample 60% Keyboard Preset Walkthrough

This folder is a minimal, complete example of a VIA keyboard preset (`feed_6060`) showing everything needed to go from a product photo to a working Linux Keyboards preset.

## 1. Find your keyboard's VID and PID

Plug your keyboard in and run:
```bash
lsusb
```
Find your keyboard's line, e.g. `ID feed:6060 Sample 60%`. Its preset ID is lowercase `feed_6060`.

## 2. Create the preset directory & metadata

```text
keyboards/feed_6060/
├── manifest.json   # Included in this example
├── via.json        # Standard VIA KLE definition (included in this example)
└── source/         # Your Nano Banana / Gemini layers from the product photo
    ├── base.png
    ├── keys.png
    ├── idmap.png
    ├── glow.png
    ├── normal.png
    └── mask.jpeg   # Optional
```

Even **before** generating any art images, dropping just `manifest.json` + `via.json` into `~/.local/share/linux-keyboards/keyboards/feed_6060/` already gives you:
- Accurate 60% key geometry in Linux Keyboards' **GenericKeyboard** fallback renderer
- Full VIA dynamic keymap editing across all layers
- Live QMK RGB Matrix effect controls and previews

## 3. Generate the art layers

Follow [`docs/creating-a-preset.md`](../../docs/creating-a-preset.md) to generate `base.png`, `keys.png`, `idmap.png`, `glow.png`, and `normal.png` from a top-down product photo and save them into `keyboards/feed_6060/source/`.

## 4. Compile into shader textures

```bash
python3 tools/build_art.py keyboards/feed_6060
```

This writes `art_base.png`, `art_slot.png`, `art_glow.png`, `art_normal.png`, and `keyrects.json` into `keyboards/feed_6060/`.

## 5. Register & install

Add an entry to [`index.json`](../../index.json) and run:
```bash
./install.sh feed_6060
```
Then launch Linux Keyboards — it will automatically detect the installed art pack and render your keyboard with full under-keycap RGB glow!
