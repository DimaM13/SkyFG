#!/usr/bin/env bash
# Installs SkyFG Vulkan Layer, manifest, default config, and skyfg-run on SteamOS / Linux.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

LIB_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/skyfg/lib"
PRIV_LAYER_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/skyfg/implicit_layer.d"
USER_LAYER_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/implicit_layer.d"
BIN_DIR="$HOME/.local/bin"
CFG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/skyfg"
CACHE_DIR="${XDG_CACHE_HOME:-$HOME/.cache}/skyfg"

SO_SRC="${1:-${ROOT_DIR}/build/libVkLayer_skyfg.so}"
if [[ ! -f "${SO_SRC}" ]]; then
    echo "[SkyFG] libVkLayer_skyfg.so not found at ${SO_SRC}. Building from source..."
    "${ROOT_DIR}/scripts/build-steamos.sh"
    SO_SRC="${ROOT_DIR}/build/libVkLayer_skyfg.so"
fi

mkdir -p "${LIB_DIR}" "${PRIV_LAYER_DIR}" "${USER_LAYER_DIR}" "${BIN_DIR}" "${CFG_DIR}/profiles" "${CACHE_DIR}"

install -m 755 "${SO_SRC}" "${LIB_DIR}/libVkLayer_skyfg.so"
install -m 755 "${ROOT_DIR}/launcher/skyfg-run" "${BIN_DIR}/skyfg-run"

MANIFEST_JSON="${PRIV_LAYER_DIR}/VkLayer_skyfg.json"
sed "s|@SKYFG_LAYER_LIB_PATH@|${LIB_DIR}/libVkLayer_skyfg.so|g" \
    "${ROOT_DIR}/layer/VkLayer_skyfg.json.in" > "${MANIFEST_JSON}"
cp "${MANIFEST_JSON}" "${USER_LAYER_DIR}/VkLayer_skyfg.json"

if [[ ! -f "${CFG_DIR}/config.json" ]]; then
    cat > "${CFG_DIR}/config.json" <<'EOF'
{
  "enabled": true,
  "policy": "fixed",
  "multiplier": 2,
  "adaptiveTargetFps": 60,
  "flowScalePercent": 75,
  "hudProtect": 0.85,
  "compareMode": false,
  "allowHdr": true,
  "presentMode": "auto",
  "maxRefreshHz": 90,
  "diagnostics": false
}
EOF
fi

echo ""
echo "[SkyFG] Installed successfully!"
echo "  Layer    : ${LIB_DIR}/libVkLayer_skyfg.so"
echo "  Manifest : ${MANIFEST_JSON}"
echo "  Launcher : ${BIN_DIR}/skyfg-run"
echo "  Config   : ${CFG_DIR}/config.json"
echo ""
echo "Add this to Steam -> Properties -> Launch Options:"
echo "  ${BIN_DIR}/skyfg-run %command%"
