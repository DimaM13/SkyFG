# SkyFG — SkyFrame Fluid Cinema Frame Generation for Steam Deck & SteamOS

**SkyFG** brings our native Vulkan 1.2 **SkyFrame Fluid Cinema** frame generation engine (`skyframe-fg-host`) to **Steam Deck** and **SteamOS** with **zero external DLLs** and **zero neural-network weight downloads**.

Current release: **`v2.0.0-mako-exp`** (see [VERSION](VERSION) and [Latest GitHub Release](https://github.com/DimaM13/SkyFG/releases/latest)).

> **Attribution & License (GPL-3.0-or-later):**
> Starting with **`v2.0.0-mako-exp`**, SkyFG's Gamescope presentation layer, frame pacing, Adaptive/Fractional/Fixed cadence engine, spatial scaling, vkBasalt shaders, Steam Remote Play bridge, and Decky Loader plugin architecture are **based on [MAKO v5.5.0](https://github.com/eugeniosegala/MAKO)** by **Eugenio Segala & contributors** (licensed under **GPL-3.0-or-later**). SkyFG replaces MAKO FG's neural runtime with our native Vulkan 1.2 **SkyFrame Fluid Cinema** compute host (`mako-exp/host/skyframe_fg_host.cpp`).

---

## Key Features (`v2.0.0-mako-exp`)

- **SkyFrame Fluid Cinema Native Vulkan 1.2 Compute Host (`mako-exp/host/skyframe_fg_host.cpp`)**:
  - 5-level bidirectional optical flow + DIS + SoftSplat + 2-level MacroFlow hole-fill + Catmull-Rom sharp warp + Gaming HUD/Crosshair Protection.
  - Zero-copy Vulkan external memory (`OPAQUE_FD`) + timeline semaphore interop for both `RGBA8` SDR and `RGBA16F` HDR10/scRGB.
  - Runs on dedicated AMD RDNA 2 async compute queue (~650 KB binary, 19 embedded SPIR-V shaders).
  - Steam Deck 15W mode tuning (`Quality` / `Balanced` / `Performance` / `Extra Performance`) + live Flow Scale slider.
- **Battle-Tested MAKO v5.5.0 Renderer & Decky Foundation**:
  - Gamescope ordered FIFO / Smooth Cadence / Mailbox / VRR / Anti-Lag / GPU Headroom.
  - Fixed (`2x–5x`), Adaptive (Steady Base Cap & Fractional Adaptive), Spatial Scaling (`SkyFG Scaler`), vkBasalt Shaders, SkyFG Overlay, Per-Game Profiles, Steam Launch Options picker, and Steam Remote Play support.
  - Self-contained Decky Loader ZIP (`SkyFG-Decky-v2.0.0-mako-exp.zip`) — **no Lossless.dll or external downloads required**.

---

## Quick Install on Steam Deck (Decky Loader)

1. Open **Decky Settings → Developer → Install Plugin from URL** (or **Install Plugin from Zip**) in SteamOS Game Mode:
   ```text
   https://github.com/DimaM13/SkyFG/releases/download/v2.0.0-mako-exp/SkyFG-Decky-v2.0.0-mako-exp.zip
   ```
2. Open the **SkyFG** panel in the Quick Access Menu (`...`) and click **Install / Update SkyFG Renderer** (unpacks the bundled renderer and installs `~/.local/bin/skyfg-run`).
3. Use **Usage Instructions → Add Launch Option to Games** inside SkyFG (or manually set a game's Steam Launch Options to):
   ```text
   /home/deck/.local/bin/skyfg-run %command%
   ```
4. Launch the game and adjust **SkyFrame** mode, Fixed/Adaptive multiplier, Flow Scale, Scaling, and Shaders live!

### Diagnostics & Logs
- SkyFrame host log: `~/.cache/skyfg/skyframe-host.log`
- Renderer & launch wrapper paths are also visible under **SkyFG → Advanced Details**.

---

## Building From Source

- **SkyFrame Host (`x86_64-linux-gnu`)**: compiled from `mako-exp/host/skyframe_fg_host.cpp` + `core/src/skyfg_engine.cpp`.
- **Repack Renderer & Package Decky ZIP**: see `scripts/repack_mako_renderer.py`, `scripts/rebrand_mako_plugin.py`, and `scripts/package_mako_exp_zip.py`.
- **Standalone SkyFG Vulkan Layer (`v1.0.x`)**: preserved in `core/` and `layer/` (`./scripts/build-steamos.sh`).

---

## License

This project and its `v2.0.0-mako-exp` distribution are licensed under **GPL-3.0-or-later** in accordance with [MAKO v5.5.0](https://github.com/eugeniosegala/MAKO). Full license and third-party notices are included in every release package (`LICENSE.md`, `THIRD_PARTY_NOTICES.md`, `ASSET_PROVENANCE.md`).
