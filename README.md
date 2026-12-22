# Linux Keyboard Presets
> [!NOTE]
> These assets are generally **AI Generated**, provided by users, none owned by me or the contributors;<br>
> For takedown, you're welcome to open an Issue or email [hi@aveline.fish](mailto://hi@aveline.fish). 

Art packs, layout files, and out-of-process driver binaries for [linux-keyboards](https://github.com/hireri/linux-keyboards).

Presets are limited right now, but the format is easy enough to add your own under `keyboards/<vid>_<pid>/`. Non-VIA protocol drivers live under `drivers/<backend>/` and are compiled automatically on merge to `main` (downloaded on demand by the app with SHA-256 verification).

## Supported keyboards

See [`index.json`](index.json) (or browse [`keyboards/`](keyboards/)) for presets, and [`drivers/`](drivers/) for external protocol drivers.

## Install

All presets:
```bash
./install.sh --all
```

Just one:
```bash
./install.sh 05ac_024f
```

## Adding a keyboard
For art only submissions, please use the Preset Lab to generate and process the assets, but here's resources for you (or your agent):
- [Guide](docs/creating-a-preset.md)
- [Example 60% preset](examples/sample-60-percent/README.md)

For driver submissions, merging might take longer as i review the code, but i'll trust you that it works.
## License

[MIT](LICENSE)
