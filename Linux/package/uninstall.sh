#!/bin/bash
# MFG SUPER MOTION for Linux - remove what install.sh and the app put on this user's PC.
DATA="${XDG_DATA_HOME:-$HOME/.local/share}"
CONFIG="${XDG_CONFIG_HOME:-$HOME/.config}"
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}"
rm -f "$DATA/vulkan/implicit_layer.d/VkLayer_mfgsm.json"
rm -rf "$DATA/mfg-super-motion"
rm -f "$HOME/.local/bin/mfg-super-motion" "$DATA/applications/mfg-super-motion.desktop" "$DATA/icons/hicolor/256x256/apps/mfg-super-motion.png"
rm -f "$CONFIG/environment.d/90-mfgsm.conf"
rm -rf "$CONFIG/mfgsm" "$CACHE/mfgsm"
echo "MFG SUPER MOTION was removed. (Its settings in $DATA/MFG SUPER MOTION are kept - delete that folder too to remove everything.)"
