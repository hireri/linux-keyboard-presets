# Logitech HID++ 2.0 Driver (`lk-driver-logitech_hidpp`)

Out-of-process `hidapi` driver for Logitech HID++ 2.0 keyboards over **USB wired**, **LIGHTSPEED**, **Logi Bolt**, **Unifying**, and **Bluetooth HID++**.

## Supported HID++ 2.0 Features
All features are discovered dynamically via `IRoot` (`0x0000`):

- **Identity & filtering**: `0x0003` (FW / Wireless PID), `0x0005` (Device Name & Type — skips mice/headsets on shared receivers)
- **Battery**: `0x1004` (Unified Battery), `0x1000` (Battery Status), `0x1001` (Battery Voltage)
- **RGB Effects**: `0x8071` (Lightsync RGB Effects), `0x8070` (Color LED Effects + G213 5-zone mapping)
- **Per-Key RGB**: `0x8081` (Per-Key v2: G915, G815, G515, Pro X TKL, etc.) and `0x8080` (Per-Key v1: G810, G910, G Pro, G512/G513)
- **MX / Office Backlight**: `0x1982` (Backlight v2) & `0x1983` (Backlight v3 — MX Keys, MX Mechanical)
- **Performance & Settings**: `0x8060` / `0x8061` (Polling Rate 125–8000 Hz), `0x4521` / `0x4522` (Game Mode / Win Lock), `0x4531` (Windows / macOS platform mode), `0x8100` (Onboard Profile switching)

## Quick Hardware Testing Checklist (for PR verification)

1. **Build the driver**:
   ```bash
   cmake -S drivers -B drivers/build -DCMAKE_BUILD_TYPE=Release
   cmake --build drivers/build -j"$(nproc)"
   ```
2. **Standalone JSON-RPC probe test** (with a Logitech keyboard connected):
   ```bash
   printf '{"id":1,"method":"hello"}\n{"id":2,"method":"probe","params":{"presetsRoots":["keyboards"]}}\n{"id":3,"method":"effects"}\n{"id":4,"method":"read_device_settings"}\n{"id":5,"method":"shutdown"}\n' \
     | ./drivers/build/logitech_hidpp/lk-driver-logitech_hidpp
   ```
   Verify `connected: true`, correct `name`, `id`, `transport`, `battery` (if wireless), and `caps`.
3. **Run Linux Keyboards** (`./run.sh` from `linux-keyboards/`):
   - Test **Effects** tab (Off, Solid, Breathing, Color Cycle, Wave, etc.)
   - Test **Per-key** tab (painting a few keys + brightness slider)
   - Test **Battery**, **Polling Rate**, **Game Mode / Win Lock**, **Mac Mode**, and **Profile** selector (whichever your board exposes)
4. **If something misbehaves on a specific model**:
   - Ensure udev permissions allow user read/write on `/dev/hidraw*` for `046d:*` (same as Solaar / OpenRGB).
   - Capture `./tools/probe_hid.sh` output (from the `linux-keyboards` repo) and the JSON output of step 2 to attach to the PR/issue.
