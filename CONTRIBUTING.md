# Contributing Keyboard Presets

Adding a board to `linux-keyboard-presets` lets Linux Keyboards load its layout, capabilities, and optional art pack with no C++ changes.

## Check protocol compatibility first

From the `linux-keyboards` repo, plug the keyboard in over USB and run:

```bash
./tools/probe_hid.sh
```

- VIA boards (`0xFF60:0x0061`, 32-byte reports) use `backend: "via"`.
- ByteTech/Beiying Hall-Effect boards (`372e:*`, Report ID 9, 64-byte reports) use `backend: "bytetech_he"`.
- Epomaker Galaxy 70 (`05ac:024f`) uses `backend: "galaxy70"`.
- Logitech HID++ 2.0 keyboards (`046d:*`, USB / LIGHTSPEED / Logi Bolt / Unifying / Bluetooth) use `backend: "logitech_hidpp"`.

If your board uses a different protocol, open a `[Keyboard Support]` issue in `linux-keyboards` with the `probe_hid.sh` output instead of a preset PR.

## Option 1: Preset Lab (in-app)

1. Open Linux Keyboards and press `Ctrl+L`.
2. Select your connected keyboard or enter its Name, USB VID, PID, and backend.
3. Drop in `base.png` and `idmap.png` (see [docs/creating-a-preset.md](docs/creating-a-preset.md)) and click Compile & Install.
4. Click Export clean PR bundle, place the files in `keyboards/<vid>_<pid>/`, add the entry to `index.json`, and open a Pull Request.

Compiling in Preset Lab already installs a local override in `~/.local/share/linux-keyboards/keyboards/<vid>_<pid>/`, so no PR is required if you only want to use it locally.

## Option 2: Manual preset PR

1. Create `keyboards/<vid>_<pid>/manifest.json` using lowercase 4-digit hex VID and PID.
2. Add `layout.json` (for `bytetech_he`, `galaxy70`, or `logitech_hidpp`) or `via.json` (for `via`).
3. Add the keyboard to `index.json`.
4. Run the validator before opening a PR:
   ```bash
   python3 tools/validate_presets.py
   ```
