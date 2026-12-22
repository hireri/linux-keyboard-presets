## Submission

- **Type:** Preset (`keyboards/<vid>_<pid>/`) | Driver (`drivers/<backend>/`)
- **Keyboard / Backend:** <!-- e.g. Akko 5087S (`fffe_000c`, `via`) -->
- **Includes:** <!-- e.g. art pack, layout.json, via.json, driver binary -->

## Checklist

- [ ] Preset: lowercase `<vid>_<pid>` folder, valid `manifest.json`, entry in `index.json`, `python3 tools/validate_presets.py` passes
- [ ] Driver (if applicable): builds cleanly with `cmake -S drivers -B drivers/build`, speaks JSON-RPC v1 (`hello` -> `protocolVersion: 1`), no network or non-HID I/O
- [ ] Tested on hardware or offline preview
