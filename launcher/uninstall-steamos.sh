#!/usr/bin/env bash
set -euo pipefail

rm -f "${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/implicit_layer.d/VkLayer_skyfg.json"
rm -rf "${XDG_DATA_HOME:-$HOME/.local/share}/skyfg"
rm -f "$HOME/.local/bin/skyfg-run"
rm -rf "${XDG_CACHE_HOME:-$HOME/.cache}/skyfg"

echo "[SkyFG] Uninstalled cleanly. User config in ${XDG_CONFIG_HOME:-$HOME/.config}/skyfg was preserved."
