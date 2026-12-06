# SkyFG — SkyFrame Fluid Cinema Frame Generation for Steam Deck & SteamOS

**SkyFG** brings our native Vulkan 1.2 **SkyFrame Fluid Cinema** frame generation engine (`skyframe-fg-host`) to **Steam Deck** and **SteamOS** with **zero external DLLs**, **zero neural-network weight downloads**, and **100% side-by-side isolation** from official MAKO.

Current release: **`v2.0.2`** (see [VERSION](VERSION) and [Latest GitHub Release](https://github.com/DimaM13/SkyFG/releases/latest)).

> **Attribution & License (GPL-3.0-or-later):**
> Starting with **`v2.0.0-mako-exp`**, SkyFG's Gamescope presentation layer, frame pacing, Adaptive/Fractional/Fixed cadence engine, in-game overlay foundation, and Decky Loader plugin architecture are **based on [MAKO v5.5.0](https://github.com/eugeniosegala/MAKO)** by **Eugenio Segala & contributors** (licensed under **GPL-3.0-or-later**). SkyFG replaces MAKO FG's neural runtime with our native Vulkan 1.2 **SkyFrame Fluid Cinema** compute host (`mako-exp/host/skyframe_fg_host.cpp`).

---

## Key Features (`v2.0.2`)

- **SkyFrame Fluid Cinema v2.0.2 Native Vulkan 1.2 Compute Host (`mako-exp/host/skyframe_fg_host.cpp`)**:
  - **Zero Crosshair / ADS / Weapon / HUD Doubling:** 5-level bidirectional optical flow + **Visibility Z-Buffer Splat** (`atomicMax`) + **Universal Source-Side Ghost Rejection** (bidirectional world-motion verification eliminating crosshair/red-dot/ADS/HUD doubling without false-locking periodic textures) + **L0-flagged Edge-Aware Flow Upsampling**.
  - **2.4×–3.7× Faster Steam Deck 15W Compute:** 20× fewer splat atomics (940 KB SSBO fitting inside Steam Deck's 2 MB L2 cache), 5× lower full-res synthesis memory bandwidth, register-cached optical flow search, parallel feature normalization, and batched RDNA 2 pipeline barriers (~75 → ~22).
  - Verified on Vulkan GPU (`1280×800`, 4 FPS panning stress scenes in `tools/gpu_bench/`): **+5.53 dB PSNR**, **-57% crosshair error**, **-40% weapon-edge doubling**, **2.41× faster in Quality** (**3.09× faster in Balanced**, which outperforms `v2.0.1` Quality by +3.49 dB!).
  - Zero-copy Vulkan external memory (`OPAQUE_FD`) + timeline semaphore interop for both `RGBA8` SDR and `RGBA16F` HDR10/scRGB.
  - Runs on dedicated AMD RDNA 2 async compute queue (~630 KB binary, embedded SPIR-V shaders).
  - Steam Deck 15W mode tuning (`Quality` / `Balanced` / `Performance` / `Extra Performance`) + live Flow Scale slider.
- **100% Side-by-Side Coexistence with Official MAKO v5.5.0**:
  - Completely separate runtime directories (`~/.local/share/skyfg-render`, `~/.config/skyfg-render`, `~/.cache/skyfg-render`), Vulkan layer identity (`VK_LAYER_SkyFG_render`, `ENABLE_SKYFG_RENDER=1`), launch wrapper (`~/.local/bin/skyfg-run`), and Decky `localStorage` keys.
  - Launching with `mako-run %command%` runs official MAKO untouched; launching with `skyfg-run %command%` runs **SkyFrame Fluid Cinema** with zero settings overlap or file conflicts.
- **Custom SkyFG In-Game Overlay & Streamlined Decky UI**:
  - Rebranded in-game Vulkan overlay (`SkyFG` / `SkyFrame · …`) in SkyFG's deep-sky blue & `#38bdf8` cyan palette (both 64-bit and 32-bit `libmako-render.so`).
  - Clean 4-tab Decky QAM panel focused strictly on frame generation: **Frame Gen** (`Генерация`), **Performance** (`Произв.`), **Overlay** (`Оверлей`), and **Compatibility Fixes** (`Фиксы`), plus Per-Game Profiles and Steam Launch Options picker.
  - Preserves all MAKO v5.5.0 defaults and compatibility workarounds (Gamescope ordered FIFO / Smooth Cadence / Mailbox / VRR / Anti-Lag / GPU Headroom / Zink / HDR / Steam Deck mode fixes).
  - Self-contained Decky Loader ZIP (`SkyFG-Decky-v2.0.2.zip`) — **no Lossless.dll or external downloads required**.

---

## Quick Install on Steam Deck (Decky Loader)

1. Open **Decky Settings → Developer → Install Plugin from URL** (or **Install Plugin from Zip**) in SteamOS Game Mode:
   ```text
   https://github.com/DimaM13/SkyFG/releases/download/v2.0.2/SkyFG-Decky-v2.0.2.zip
   ```
2. Open the **SkyFG** panel in the Quick Access Menu (`...`) and click **Install / Update SkyFG Renderer** (unpacks the isolated renderer into `~/.local/share/skyfg-render/` and installs `~/.local/bin/skyfg-run`).
3. Use **Usage Instructions → Add Launch Option to Games** inside SkyFG (or manually set a game's Steam Launch Options to):
   ```text
   /home/deck/.local/bin/skyfg-run %command%
   ```
4. Launch the game and tune **SkyFrame** mode, Fixed/Adaptive multiplier, Flow Scale, SkyFG Overlay, and Fixes live!

> **Upgrading from `v2.0.0-mako-exp` while also using Official MAKO?**
> Because `v2.0.0-mako-exp` previously shared `~/.local/share/mako-render/`, open Official MAKO once after installing SkyFG `v2.0.1` and click **Update / Reinstall MAKO Renderer** to restore Official MAKO's own files. Going forward, both plugins are 100% isolated.

### Diagnostics & Logs
- SkyFrame host log: `~/.cache/skyfg/skyframe-host.log`
- SkyFG config & runtime state: `~/.config/skyfg-render/conf.toml`
- Renderer & launch wrapper paths are also visible under **SkyFG → Advanced Details**.

---

## Building From Source

- **SkyFrame Host (`x86_64-linux-gnu`)**: compiled from `mako-exp/host/skyframe_fg_host.cpp` + `core/src/skyfg_engine.cpp`.
- **Repack Renderer & Package Decky ZIP**: see `scripts/repack_mako_renderer.py`, `scripts/rebrand_mako_plugin.py`, and `scripts/package_mako_exp_zip.py`.
- **Standalone SkyFG Vulkan Layer (`v1.0.x`)**: preserved in `core/` and `layer/` (`./scripts/build-steamos.sh`).

---

## License

This project and its `v2.0.x` distribution are licensed under **GPL-3.0-or-later** in accordance with [MAKO v5.5.0](https://github.com/eugeniosegala/MAKO). Full license and third-party notices are included in every release package (`LICENSE.md`, `THIRD_PARTY_NOTICES.md`, `ASSET_PROVENANCE.md`).
