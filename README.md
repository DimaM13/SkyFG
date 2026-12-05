# SkyFG — Native Vulkan Frame Generation Layer for Steam Deck & Linux

**SkyFG** is an independent, self-contained Vulkan 1.2 implicit graphics layer built on our **SkyFrame Fluid Cinema** compute engine — bringing zero-copy GPU frame generation (`2x–4x` Fixed & Adaptive FPS), native HDR10/scRGB support, gaming HUD/crosshair protection, and live Split-Screen Compare Mode to **Steam Deck**, **SteamOS**, and **Desktop Linux** with **zero external DLLs** and **zero neural-network weight downloads**.

Current version: **`1.0.0`** (see [VERSION](VERSION) and [CHANGELOG.md](CHANGELOG.md)).

---

## Key Features

- **100% Native Vulkan 1.2 Compute (`libVkLayer_skyfg.so`)**:
  - Hooks only WSI lifecycle (`vkCreateSwapchainKHR`, `vkQueuePresentKHR`) on the game's own `VkDevice` — all rendering draw calls go straight to Mesa RADV / NVIDIA / Intel at zero CPU overhead.
  - **True Zero-Copy VRAM Pipeline**: reads presented swapchain frames (`RGBA8/BGRA8/sRGB/HDR10 PQ/scRGB RGBA16F`) directly in GPU memory with zero CPU readback.
  - Ultra-compact **18 SPIR-V compute shaders** (~220 KB total) — compiles in milliseconds and uses only ~15–25 MB VRAM at Steam Deck `1280×800`.
- **Gaming-Tuned Fluid Cinema Pipeline**:
  - 5-level bidirectional optical flow + DIS + SoftSplat + 2-level MacroFlow + circular anti-square hole-fill + direct time-`t` sub-pixel refinement + 5-tap Catmull-Rom synthesis.
  - **Gaming HUD & Crosshair Protection**: full-resolution micro-static guard locks 1–3px crosshairs, reticles, minimaps, and HUD bars even when the camera pans fast behind them.
  - **Instant Scene-Cut / Menu-Transition Snap**: zero ghosting across cuts, loading screens, and pause menus.
- **SteamOS / Gamescope WSI Integration (`launcher/skyfg-run`)**:
  - Cleanly isolates conflicting Gamescope WSI (`DISABLE_GAMESCOPE_WSI=1`) while keeping the Gamescope Game Mode compositor active.
  - Low-latency DXVK / VKD3D queue depth defaults (`maxFrameLatency=1`) + per-game Steam AppID profile support.
- **Live Controls & Decky Loader Plugin (`decky-plugin/`)**:
  - Hot-reloads `~/.config/skyfg/config.json` every 250 ms while playing — toggle Fixed `2x/3x/4x`, Adaptive `60/90/120 FPS`, `Flow Scale` (`25%–100%`), `HUD Protection`, and **Live Split-Screen Compare Mode** without restarting the game.

---

## Quick Install on Steam Deck (Decky Loader — Recommended)

1. Install **Decky Loader** on your Steam Deck (if not installed yet).
2. Download **`SkyFG-Decky-v1.0.0.zip`** from the [Latest GitHub Release](https://github.com/DimaM13/SkyFG/releases/latest).
3. In SteamOS Game Mode, open **Decky Settings → Developer → Install Plugin from Zip** and select `SkyFG-Decky-v1.0.0.zip`.
4. Open the **SkyFG** panel in the Quick Access Menu (`...`). It automatically installs the bundled native `libVkLayer_skyfg.so` (x86_64) and `skyfg-run` launcher — no terminal required!
5. Open any game's **Properties → Launch Options** in Steam and paste:

```text
/home/deck/.local/bin/skyfg-run %command%
```

6. Launch the game and tune presets (`60 FPS 2x`, `OLED 90 3x`, `15W Fast`, `Adaptive 60`), `Flow Scale`, `HUD / Crosshair Protection`, and **Live Split-Screen Compare Mode** live while playing!

---

## Manual Install from Source (SteamOS / Desktop Linux)

### Linux / SteamOS (`libVkLayer_skyfg.so`)

```bash
./scripts/build-steamos.sh
```

Or via Docker (`scripts/Dockerfile.steamos`):

```bash
docker build -f scripts/Dockerfile.steamos -t skyfg-builder .
```

### Windows / Desktop Test Build (`VkLayer_skyfg.dll` + `skyfg_gpu_test.exe`)

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/skyfg_gpu_test ./build/VkLayer_skyfg.dll
```

### Recompiling GLSL 450 Shaders (optional — pre-compiled in `core/generated/skyfg_shaders_spv.h`)

```bash
python3 core/compile_shaders.py
```

---

## Live Config Reference (`~/.config/skyfg/config.json`)

| Key | Default | Description |
|---|---|---|
| `enabled` | `true` | Toggle frame generation live |
| `policy` | `"fixed"` | `"fixed"` (`2x–4x`) or `"adaptive"` (target FPS) |
| `multiplier` | `2` | Fixed multiplier (`2`, `3`, `4`) |
| `adaptiveTargetFps` | `60` | Target FPS in adaptive mode (`30–240`) |
| `flowScalePercent` | `75` | Optical-flow grid scale (`25–100`; `50` recommended for heavy 15W Steam Deck titles) |
| `hudProtect` | `0.85` | Full-res static HUD & crosshair lock strength (`0.0–1.0`) |
| `compareMode` | `false` | Live split-screen: Left = native FPS, Right = SkyFG |
| `allowHdr` | `true` | Enable native HDR10 PQ / scRGB FP16 interpolation |
| `presentMode` | `"auto"` | `"auto"`, `"fifo"`, `"mailbox"`, or `"immediate"` |
| `maxRefreshHz` | `90` | Display refresh cap (`60` Deck LCD, `90` Deck OLED, `120+` desktop) |
