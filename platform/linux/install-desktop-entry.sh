#!/bin/sh
# Registers Semantic RHI Cube in the desktop app menu (per-user, no root needed).
# Run once from the extracted package directory: ./install-desktop-entry.sh
set -eu

APP_ID="io.github.pargame.SemanticRhiCube"
HERE="$(cd "$(dirname "$0")" && pwd)"
APPS_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
ICON_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/icons/hicolor/256x256/apps"

mkdir -p "$APPS_DIR" "$ICON_DIR"
cp "$HERE/semantic-rhi-cube.png" "$ICON_DIR/semantic-rhi-cube.png"

awk -v here="$HERE" '
    /^Exec=/ { print "Exec=\"" here "/semantic_rhi_cube\""; print "Path=" here; next }
    { print }
' "$HERE/$APP_ID.desktop" > "$APPS_DIR/$APP_ID.desktop"
chmod +x "$APPS_DIR/$APP_ID.desktop"

command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$APPS_DIR" || true
echo "Installed: $APPS_DIR/$APP_ID.desktop"
