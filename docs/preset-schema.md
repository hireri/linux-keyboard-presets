# Preset Schema (`manifest.json` & `layout.json`)

Each keyboard in `linux-keyboard-presets` lives under `keyboards/<vid>_<pid>/` (lowercase 4-digit hex USB Vendor ID and Product ID).

For QMK/VIA boards, drop in a standard `via.json` (no custom layout format needed). For OEM / Hall-Effect / HID++ protocols (`bytetech_he`, `galaxy70`, `logitech_hidpp`, etc.) where no upstream VIA definition exists, pair `manifest.json` with `layout.json`.

---

## `manifest.json`

Required fields:
- `id`: `"<vid>_<pid>"` matching the folder name (e.g. `"372e_103e"`).
- `name`: Display name (e.g. `"AULA HERO 68 HE"`).
- `vendorId`, `productId`: 4-digit hex strings with `0x` prefix (e.g. `"0x372e"`, `"0x103e"`).
- `backend`: Protocol engine name implemented in `linux-keyboards` (`"via"`, `"bytetech_he"`, `"galaxy70"`, `"logitech_hidpp"`).

Optional blocks:
- `hid`: `{ "usagePage": "0xff60", "usage": "0x0061", "reportId": 9, "reportLength": 64 }` — HID interface selector used by preset-driven backends.
- `capabilities`: Feature flags and hardware bounds read by `PresetLoader`:
  - Booleans: `perKeyRgb`, `effects`, `keymap`, `readBack`, `battery`, `actuation`, `rapidTrigger`, `deadzone`, `liveTravel`, `socd`, `pollingRate`.
  - Numbers / arrays: `profiles`, `minTravelMm`, `maxTravelMm`, `stepMm`, `pollingRates`.
- `specs`: Free-form key/value strings displayed in the app's Specs dialog.

---

## `layout.json`

Follows QMK `info.json` key geometry (`label`, `x`, `y`, `w`, `h` in standard `1U = 1.0` keycap units), plus optional hardware indices for OEM protocols:

```json
{
  "schemaVersion": 1,
  "keys": [
    { "id": "Escape", "label": "Esc", "slot": 1, "pos": 1, "x": 0.0, "y": 0.0, "w": 1.0, "h": 1.0 }
  ]
}
```

- `label`: Keycap legend shown on the vector fallback keyboard and hover readout.
- `x`, `y`, `w`, `h`: Keycap position and size in `1U` units (`h` defaults to `1.0`).
- `slot` *(optional)*: LED / art-pack slot index (`art_slot.png` red channel & `keyrects.json` key). Defaults to 1-based sequential index.
- `pos` *(optional)*: Hardware switch/key ID used by OEM protocols (e.g. ByteTech HE physical key position).
- `row`, `col` *(optional)*: Switch matrix coordinates if needed by a matrix-addressed protocol.

Validate any changes with:

```bash
python3 tools/validate_presets.py
```
