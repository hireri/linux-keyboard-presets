# Sample 60% Keyboard Preset

Minimal example of a VIA preset (`feed_6060`) showing the layout and optional art pack workflow.

## 1. Find VID and PID

Plug your keyboard in and run `lsusb` (or `./tools/probe_hid.sh` from `linux-keyboards` to also inspect HID usage pages and report descriptors):

```bash
lsusb
```

For `ID feed:6060 Sample 60%`, the preset ID is lowercase `feed_6060`.

## 2. Create the preset directory

```text
keyboards/feed_6060/
├── manifest.json   # Included in this example
├── via.json        # Standard VIA KLE definition (included in this example)
└── source/         # Optional art pack source layers
    ├── base.png    # Required for art pack
    ├── idmap.png   # Required for art pack
    ├── glow.png    # Optional
    ├── normal.png  # Optional
    ├── keys.png    # Optional
    └── mask.png    # Optional
```

Even without any images, placing `manifest.json` and `via.json` in `~/.local/share/linux-keyboards/keyboards/feed_6060/` gives you accurate geometry in `GenericKeyboard`, VIA keymap editing across layers, and RGB Matrix controls.

## 3. Generate source layers (optional)

Follow [`docs/creating-a-preset.md`](../../docs/creating-a-preset.md) to create `base.png` and `idmap.png` from a top-down product photo and save them in `keyboards/feed_6060/source/`.

## 4. Compile shader textures

```bash
python3 tools/build_art.py keyboards/feed_6060
```

This writes `art_base.png`, `art_slot.png`, `art_glow.png`, `art_normal.png`, and `keyrects.json` into `keyboards/feed_6060/`.

## 5. Validate, register, and install

Add an entry to [`index.json`](../../index.json), then run:

```bash
python3 tools/validate_presets.py
./install.sh feed_6060
```

Restart Linux Keyboards to pick up the preset.
