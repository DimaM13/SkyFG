#include "skyfg_pacer.h"

#include <algorithm>
#include <cmath>

namespace skyfg {

void FramePacer::reset() {
    realFramesSeen_ = 0;
    lastPresentNs_ = 0;
    emaIntervalNs_ = 33'333'333.0;
    activeMult_ = 1;
    candidateMult_ = 1;
    candidateSinceNs_ = 0;
}

FramePlan FramePacer::planPresent(uint64_t nowNs, const SkyFgSettings& settings) {
    FramePlan plan{};

    if (lastPresentNs_ > 0 && nowNs > lastPresentNs_) {
        const uint64_t dt = nowNs - lastPresentNs_;
        if (dt > kDiscontinuityNs) {
            // Pause menu / loading screen / Alt-Tab -> snap cleanly, rebuild history
            reset();
            lastPresentNs_ = nowNs;
            realFramesSeen_ = 1;
            plan.resetHistory = true;
            plan.genCount = 0;
            plan.deadlinesNs[0] = nowNs;
            return plan;
        }
        // Reject extreme single-frame spikes (>2.5x EMA) from corrupting pacing
        const double clampedDt = std::clamp(
            static_cast<double>(dt),
            2'000'000.0,
            std::max(100'000'000.0, emaIntervalNs_ * 2.2));
        if (realFramesSeen_ <= 1) {
            emaIntervalNs_ = clampedDt;
        } else {
            emaIntervalNs_ = emaIntervalNs_ * 0.85 + clampedDt * 0.15;
        }
    }

    lastPresentNs_ = nowNs;
    realFramesSeen_++;

    const float srcFps = static_cast<float>(1e9 / std::max(emaIntervalNs_, 1e6));
    plan.estimatedSourceFps = srcFps;

    // Warm-up gate: pass through first 3 real frames so [prev, curr] history is valid & stable
    if (!settings.enabled || realFramesSeen_ < kWarmupFrames) {
        activeMult_ = 1;
        plan.resetHistory = (realFramesSeen_ == 1);
        plan.genCount = 0;
        plan.deadlinesNs[0] = nowNs;
        plan.estimatedOutputFps = srcFps;
        return plan;
    }

    int desiredMult = 1;
    const float maxHz = static_cast<float>(std::clamp(settings.maxRefreshHz, 30, 360));

    if (settings.policy == PacingPolicy::Fixed) {
        desiredMult = std::clamp(settings.multiplier, 2, 4);
        // Only step down in Fixed mode if an uncapped menu/loading screen is way above display Hz,
        // avoiding 1x <-> 2x chatter when a game sits near 55-60 FPS on a 60Hz display.
        while (desiredMult > 1 && srcFps * static_cast<float>(desiredMult - 1) >= maxHz * 1.25f) {
            desiredMult--;
        }
        activeMult_ = desiredMult;
        candidateMult_ = desiredMult;
        candidateSinceNs_ = nowNs;
    } else {
        // Adaptive Target FPS with hysteresis & 1-second stabilization (prevents mode chatter)
        const float goalFps = std::min(static_cast<float>(settings.adaptiveTargetFps), maxHz);
        if (srcFps >= goalFps * 0.94f) {
            desiredMult = 1; // Game already hits target natively -> zero-overhead passthrough
        } else {
            const float ratio = goalFps / std::max(srcFps, 10.0f);
            desiredMult = std::clamp(static_cast<int>(std::ceil(ratio - 0.15f)), 2, 4);
        }

        if (activeMult_ <= 1) {
            activeMult_ = desiredMult;
            candidateMult_ = desiredMult;
            candidateSinceNs_ = nowNs;
        } else if (desiredMult != activeMult_) {
            if (desiredMult != candidateMult_) {
                candidateMult_ = desiredMult;
                candidateSinceNs_ = nowNs;
            } else if (nowNs >= candidateSinceNs_ && (nowNs - candidateSinceNs_) >= kAdaptiveStabilizeNs) {
                activeMult_ = candidateMult_;
            }
        } else {
            candidateMult_ = activeMult_;
            candidateSinceNs_ = nowNs;
        }
    }

    const int genCount = std::clamp(activeMult_ - 1, 0, 3);
    plan.genCount = genCount;
    plan.estimatedOutputFps = std::min(srcFps * static_cast<float>(genCount + 1), maxHz);

    if (genCount == 0) {
        plan.deadlinesNs[0] = nowNs;
        return plan;
    }

    // Evenly space generated frames over one real frame interval, capped so we never add runaway lag
    const double totalSpanNs = std::min(emaIntervalNs_, 50'000'000.0);
    const double slotNs = totalSpanNs / static_cast<double>(genCount + 1);

    for (int k = 0; k < genCount; ++k) {
        plan.phases[k] = static_cast<float>(k + 1) / static_cast<float>(genCount + 1);
        plan.deadlinesNs[k] = nowNs + static_cast<uint64_t>(slotNs * static_cast<double>(k));
    }
    // Real frame is presented after the final generated slot
    plan.deadlinesNs[genCount] = nowNs + static_cast<uint64_t>(slotNs * static_cast<double>(genCount));
    return plan;
}

} // namespace skyfg
