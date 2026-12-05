#!/usr/bin/env bash
# Native Linux / SteamOS x86_64 release build for SkyFG (libVkLayer_skyfg.so)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
    -DCMAKE_BUILD_TYPE=Release \
    -DSKYFG_BUILD_TESTS=OFF

cmake --build "${BUILD_DIR}" --parallel "$(nproc)"

echo "[SkyFG] Built: ${BUILD_DIR}/libVkLayer_skyfg.so"
ls -lh "${BUILD_DIR}/libVkLayer_skyfg.so" "${BUILD_DIR}/VkLayer_skyfg.json"
