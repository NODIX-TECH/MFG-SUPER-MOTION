#!/bin/bash
# MFG SUPER MOTION for Linux - install for this user (no sudo):
#   the app        ~/.local/share/mfg-super-motion/app   (started by "mfg-super-motion" or from the app menu)
#   the layer      ~/.local/share/mfg-super-motion/layer + ~/.local/share/vulkan/implicit_layer.d/VkLayer_mfgsm.json
# Run it from the folder it came in:  ./install.sh
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
DATA="${XDG_DATA_HOME:-$HOME/.local/share}"
APP="$DATA/mfg-super-motion/app"
LAYER="$DATA/mfg-super-motion/layer"
BIN="$HOME/.local/bin"

if [ ! -f "$HERE/app/Mfg Super Motion" ]; then echo "The app folder is missing next to install.sh." >&2; exit 1; fi

echo "Installing MFG SUPER MOTION to $APP"
rm -rf "$APP"
mkdir -p "$APP" "$LAYER" "$BIN" "$DATA/applications" "$DATA/icons/hicolor/256x256/apps" "$DATA/vulkan/implicit_layer.d"
cp -r "$HERE/app/." "$APP/"
chmod +x "$APP/Mfg Super Motion" "$APP/layer/mfgsm-video"

# The layer: where the Vulkan loader finds it. On for a game started with MFGSM=1 (Steam: MFGSM=1 %command%),
# making frames while START MOTION is on in the app. SMAI's networks beside it.
cp "$APP/layer/libmfgsm_vk.so" "$LAYER/libmfgsm_vk.so"
if [ -d "$APP/layer/ai" ]; then mkdir -p "$LAYER/ai" && cp "$APP/layer/ai/"*.onnx "$LAYER/ai/"; fi
cat > "$DATA/vulkan/implicit_layer.d/VkLayer_mfgsm.json" <<JSON
{
    "file_format_version": "1.2.0",
    "layer": {
        "name": "VK_LAYER_MFGSM_frame_generation",
        "type": "GLOBAL",
        "library_path": "$LAYER/libmfgsm_vk.so",
        "api_version": "1.3.0",
        "implementation_version": "1",
        "description": "MFG SUPER MOTION - SMAI and SMFG frame generation",
        "enable_environment": { "MFGSM": "1" },
        "disable_environment": { "DISABLE_MFGSM": "1" }
    }
}
JSON

# A command and an entry in the app menu.
cat > "$BIN/mfg-super-motion" <<SH
#!/bin/bash
exec "$APP/Mfg Super Motion" "\$@"
SH
chmod +x "$BIN/mfg-super-motion"
cp "$HERE/mfg-super-motion.png" "$DATA/icons/hicolor/256x256/apps/mfg-super-motion.png"
cat > "$DATA/applications/mfg-super-motion.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=MFG SUPER MOTION
Comment=Frame generation for games (SMAI and SMFG, up to x12)
Exec="$APP/Mfg Super Motion"
Icon=mfg-super-motion
Categories=Game;Utility;
Terminal=false
DESKTOP
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$DATA/applications" >/dev/null 2>&1 || true

echo
echo "Done. Start it from the app menu, or with:  mfg-super-motion"
command -v vulkaninfo >/dev/null 2>&1 || echo "Note: vulkaninfo was not found - make sure your graphics driver has Vulkan (Mesa or NVIDIA)."
command -v ffmpeg >/dev/null 2>&1 || echo "Note: Super Video needs ffmpeg (Ubuntu/Debian: sudo apt install ffmpeg; Fedora: sudo dnf install ffmpeg; Arch: sudo pacman -S ffmpeg)."
case ":$PATH:" in *":$BIN:"*) ;; *) echo "Note: $BIN is not in your PATH - use the app menu, or add it.";; esac
