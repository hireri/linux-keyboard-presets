# Linux Keyboard Presets

Art packs and layout files for [Linux Keyboards](https://github.com/hireri/linux-keyboards).

Only has presets for keyboards I own right now, but the format is easy enough to add your own under `keyboards/<vid>_<pid>/`.

## Supported keyboards

See [`index.json`](index.json) (or browse [`keyboards/`](keyboards/)) for the current list of presets.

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

- [Guide](docs/creating-a-preset.md)
- [Example 60% preset](examples/sample-60-percent/README.md)

## License

[MIT](LICENSE)
