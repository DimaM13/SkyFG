#pragma once

#include "skyfg_config.h"

#include <array>
#include <cstdint>

namespace skyfg {

struct FramePlan {
    int genCount = 0;                          // 0..3 generated frames before the real frame
    bool resetHistory = false;                 // True on discontinuity / warm-up (do not interpolate)
    std::array<float, 3> phases{0.5f, 0.0f, 0.0f};
    std::array<uint64_t, 4> deadlinesNs{};     // [0..genCount-1] = generated, [genCount] = real frame
    float estimatedSourceFps = 0.0f;
    float estimatedOutputFps = 0.0f;
};

/**
 * Deterministic low-latency presentation pacer for SkyFG.
 *
 * Incorporates SteamOS / Gamescope lessons:
 *  - Warm-up gate (3 real frames after swapchain creation/recreation -> zero stale interpolation).
 *  - Discontinuity snap (> 250 ms gap from pause/menu/loading -> clean reset).
 *  - Fixed multiplier mode (2x / 3x / 4x) with even sub-frame deadline pacing.
 *  - Adaptive target FPS mode (e.g. 60 / 90 FPS) with hysteresis & 1-second stabilization
 *    so multiplier never chatters on fluctuating frame rates.
 */
class FramePacer {
public:
    void reset();

    // Plan generated frames & target presentation deadlines for one real game present at `nowNs`.
    FramePlan planPresent(uint64_t nowNs, const SkyFgSettings& settings);

    float sourceFps() const { return emaIntervalNs_ > 0.0 ? static_cast<float>(1e9 / emaIntervalNs_) : 0.0f; }
    double emaIntervalNs() const { return emaIntervalNs_; }
    int currentMultiplier() const { return activeMult_; }

private:
    static constexpr int kWarmupFrames = 3;
    static constexpr uint64_t kDiscontinuityNs = 250'000'000ULL;
    static constexpr uint64_t kAdaptiveStabilizeNs = 1'000'000'000ULL;

    int realFramesSeen_ = 0;
    uint64_t lastPresentNs_ = 0;
    double emaIntervalNs_ = 33'333'333.0; // 30 FPS initial prior
    int activeMult_ = 1;
    int candidateMult_ = 1;
    uint64_t candidateSinceNs_ = 0;
};

} // namespace skyfg
