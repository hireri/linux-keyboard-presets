#!/bin/sh
# Install one or all keyboard presets into ~/.local/share/linux-keyboards/keyboards/
set -e
cd "$(dirname "$0")"

DEST="${XDG_DATA_HOME:-$HOME/.local/share}/linux-keyboards/keyboards"

install_one() {
    id="$1"
    src="keyboards/$id"
    if [ ! -d "$src" ]; then
        echo "Preset not found: $src" >&2
        exit 1
    fi
    mkdir -p "$DEST/$id"
    # Only runtime files are installed; source/ layers are build_art.py inputs.
    for file in manifest.json layout.json art_base.png art_slot.png art_glow.png art_normal.png keyrects.json via.json; do
        if [ -f "$src/$file" ]; then
            cp -f "$src/$file" "$DEST/$id/$file"
        fi
    done
    echo "Installed $id -> $DEST/$id"
}

if [ "$1" = "--all" ] || [ -z "$1" ]; then
    for dir in keyboards/*/; do
        [ -d "$dir" ] || continue
        install_one "$(basename "$dir")"
    done
else
    for id in "$@"; do
        install_one "$id"
    done
fi
