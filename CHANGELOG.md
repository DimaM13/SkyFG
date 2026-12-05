# Changelog

All notable changes to **SkyFG** are documented in this file.
Versioning follows [Semantic Versioning](https://semver.org/).

## [1.0.4] - 2026-12-05

### Fixed (Critical Launch Deadlock Fix + Safe Single-Thread VBlank Pacing)
- **Fixed Infinite Game Launch Hang from `v1.0.3`**:
  - Removed the `v1.0.3` `vkQueueSubmit` / `vkDeviceWaitIdle` non-recursive mutex hooks (which deadlocked when Steam Overlay / MangoHud re-entered `vkQueueSubmit`) and removed the foreign-thread `presentThread_` (which raced with `vkAcquireNextImageKHR` on Mesa X11/XWayland WSI).
  - Restored the proven zero-hang minimal Vulkan hook surface from `v1.0.2` plus null-safe `dispatchKey()` lookup.
- **Same-Thread GPU-Synced VBlank Pacing (Active on FIFO Too)**:
  - Waits for GPU completion (`slot.batchFence`) and enforces a full VBlank separation (`gap ≈ 16.6 ms` at 60 Hz, `11.1 ms` at 90 Hz) between `genPresent` and `realPresent` even in `FIFO` mode so Gamescope/XWayland displays every generated frame instead of overwriting it 0.1 ms later.
- **Retained Steam Deck 15W APU `50%` Flow Scale Default** and real `gpu=` + `gap=` logging in `~/.cache/skyfg/skyfg.log`.

## [1.0.3] - 2026-12-05

### Fixed (Real-Hardware Frame Delivery Pacing & Steam Deck Performance)
- **Dedicated Async Present Pacing Thread (`presentThread_`) + Thread-Safe `VkQueue` Guard**:
  - Diagnosed from Steam Deck `skyfg.log`: with `DISABLE_GAMESCOPE_WSI=1`, Gamescope/XWayland does not queue back-to-back `FIFO` presents across consecutive VBlanks — submitting `genPresent` and `realPresent` 0.1 ms apart caused `realImg` to overwrite `genImg` in the same refresh cycle, dropping generated frames on screen.
  - `SkyFG v1.0.3` offloads `[gen0..gen(n-1), real]` presentation to a dedicated high-precision async pacer thread protected by per-`VkQueue` mutex hooks (`vkQueueSubmit`, `vkQueueSubmit2`, `vkQueueWaitIdle`, `vkQueueBindSparse`, `vkDeviceWaitIdle`).
  - Waits for GPU completion (`batchFence`) and delivers every frame spaced evenly across display VBlanks (`16.67 ms` for `30→60`, `11.11 ms` for `30→90` / `45→90`) with **zero game-thread sleep stall**.
- **Steam Deck 15W APU Tuning (`flowScalePercent = 50%` default)**:
  - Cut optical-flow L0 pixel count by `2.25×` (`480×300` → `320×200`, matching 1/4-res hardware optical flow on 800p) so heavy 40 FPS Deck games stay locked at `30→60` instead of dropping to `26–28 FPS`.
- **Real GPU Completion & Inter-Frame Gap Telemetry (`skyfg.log`)**:
  - Logs true GPU completion latency (`gpu=X.Xms`) and measured display delivery spacing (`gap=16.6ms`) every second in `/home/deck/.cache/skyfg/skyfg.log`.

## [1.0.2] - 2026-12-05

### Fixed (Critical AMD RADV / Steam Deck Rendering & Pacing Fixes)
- **Strict Real-Frame GPU Synchronization (`realReadySem`)**: `realPresent` previously submitted with `waitSemaphoreCount = 0`, allowing AMDGPU/XWayland to flip half-rendered real frames and race ahead of generated frames (causing violent jitter and image corruption). `realPresent` now ALWAYS waits on a dedicated `realReadySem` chained strictly after the final generated frame (or estimate copy).
- **4-Slot Vulkan Sync Ring (`FrameSyncSlot[4]`)**: Replaced single-slot semaphore reuse with a 4-slot semaphore/command-buffer/fence ring so WSI presentation never collides with an in-flight semaphore (`VUID-vkQueueSubmit-pSignalSemaphores-00067`).
- **AMD RADV DCC-Safe Image Barriers**: Replaced `BOTTOM_OF_PIPE_BIT / 0` barriers on swapchain images with full `ALL_COMMANDS_BIT / MEMORY_WRITE_BIT -> TRANSFER_BIT / TRANSFER_READ_BIT` DCC flushes, `ALL_COMMANDS_BIT` wait stages on game semaphores, and `TRANSFER_BIT` execution-dependency-safe `UNDEFINED -> TRANSFER_DST_OPTIMAL` transitions on acquired `genImg` images. Uses zero-blit `vkCmdCopyImage` directly for `BGRA8_UNORM` / `RGBA8_UNORM` swapchains.
- **FIFO Pacing by Default + Accurate 1s Windowed FPS Counter**: `Auto` present mode now prefers `VK_PRESENT_MODE_FIFO_KHR` so Gamescope/XWayland presents generated and real frames cleanly in order without uncapped 700 FPS `IMMEDIATE`/`MAILBOX` explosions, and live status reports true 1-second windowed `srcFps` / `outFps`.
- **Built-in Source FPS Cap (`sourceFpsCap`) & Diagnostic Log (`~/.cache/skyfg/skyfg.log`)**: Added clean pre-FG game FPS limiter (`Выкл / 30 / 40 / 45 / 60 FPS`) in the Decky plugin + presets (`30→60`, `30→90`, `45→90`) so frame pacing works cleanly even when `DISABLE_GAMESCOPE_WSI=1` disconnects SteamOS QAM's limiter, plus automatic 1 Hz telemetry logging to `/home/deck/.cache/skyfg/skyfg.log`.

## [1.0.1] - 2026-12-05

### Fixed & Improved (Steam Deck Decky UI)
- Fixed horizontal overflow in Steam Deck Quick Access Menu by replacing the 2-column preset button grid with native full-width QAM controls (`DropdownItem` presets + properly bounded status boxes).
- Fixed SteamOS Game Mode clipboard copy (`document.execCommand('copy')` on a focused `<input>` first + backend `wl-copy`/`xclip`/`xsel` sync).
- Added **1-click «Добавить SkyFG в игры Steam»** modal using Steam's native `SteamClient.Apps` API (`SetAppLaunchOptions` / `SetShortcutLaunchOptions`) with search and per-game ON/OFF toggles — no manual typing or pasting required.

## [1.0.0] - 2026-12-05

Initial release of **SkyFG** — native Vulkan 1.2 Frame Generation Layer for Steam Deck, SteamOS, and Linux gaming built on **SkyFrame Fluid Cinema**.

### Added
- **Zero-Copy RGBA/HDR SkyFrame Compute Core (`core/`)**:
  - 18 Vulkan 1.2 GLSL 450 compute shaders (`sf_feat_raw_rgba.comp`, `sf_synth_rgba.comp`, and 16 core Fluid Cinema shaders), validated with `spirv-val`.
  - Native `RGBA8/BGRA8`, lossless FP16-linear `*_SRGB`, `HDR10 PQ`, and `scRGB RGBA16F` support (preserves HDR specular highlights `> 1.0`).
  - Full-resolution **Gaming HUD & Crosshair Protection** guard + **Live Split-Screen Compare Mode** directly in GPU compute.
  - Hot-reloading `ConfigStore` (250 ms mtime poll + atomic status snapshot for Decky UI) and `FramePacer` (3-frame warm-up gate, >250 ms discontinuity snap, Fixed `2x–4x`, Adaptive Target FPS with hysteresis).
- **Implicit Vulkan WSI Layer (`layer/`)**:
  - Spec-compliant Khronos Vulkan implicit layer (`VK_LAYER_SKYFG_framegen`, `ENABLE_SKYFG=1`), running directly on the game's `VkDevice` with zero cross-device copies.
  - Safe swapchain expansion (`minImageCount + 3`), bounded `vkAcquireNextImageKHR` (zero deadlock on resize/Alt-Tab), and paced generated + real presentation.
- **SteamOS Integration & Decky Loader Plugin (`launcher/`, `decky-plugin/`, `scripts/`)**:
  - `skyfg-run` managed launch wrapper with Gamescope WSI isolation (`DISABLE_GAMESCOPE_WSI=1`), competing-layer suppression, per-SteamAppId profiles, and DXVK/VKD3D anti-lag defaults.
  - `install-steamos.sh`, `uninstall-steamos.sh`, `build-steamos.sh`, `Dockerfile.steamos`, and Decky Loader Quick Access UI (`main.py` + `src/index.tsx`).
- **Native Vulkan GPU Verification Suite (`tests/test_skyfg_gpu.cpp`)**:
  - Automated tests for `ConfigStore`, `FramePacer`, Vulkan Layer ABI, `1280×800` SDR midpoint + crosshair lock + split-screen compare + throughput benchmark, `1920×1080` Linear FP16 HDR specular preservation, and scene-cut snap.
