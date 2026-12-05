#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#define SKYFG_VERSION_MAJOR 1
#define SKYFG_VERSION_MINOR 0
#define SKYFG_VERSION_PATCH 3
#define SKYFG_VERSION_STR   "1.0.3"

namespace skyfg {

enum class PacingPolicy : int {
    Fixed = 0,     // Fixed multiplier: 2x, 3x, 4x
    Adaptive = 1,  // Adaptive target FPS: e.g., 60 / 90 / 120 FPS
};

enum class PresentModePref : int {
    Auto = 0,      // Preserve game's choice (prefer FIFO for smooth pacing)
    Fifo = 1,      // Tear-free VSync pacing (recommended on Steam Deck)
    Mailbox = 2,   // Low-latency triple-buffered
    Immediate = 3, // Uncapped tearing (lowest latency)
};

struct SkyFgSettings {
    bool enabled = true;
    PacingPolicy policy = PacingPolicy::Fixed;
    int multiplier = 2;              // 2..4 in Fixed mode
    int adaptiveTargetFps = 60;      // 30..240 in Adaptive mode
    int flowScalePercent = 50;       // 25..100 (default 50% tuned for Steam Deck 15W APU; 75% desktop)
    float hudProtect = 0.85f;        // 0.0..1.0 gaming HUD & crosshair protection
    bool compareMode = false;        // Live split-screen: Left = original, Right = SkyFG
    bool allowHdr = true;            // Native FP16/PQ HDR10/scRGB interpolation
    PresentModePref presentMode = PresentModePref::Auto;
    int maxRefreshHz = 90;           // Display cap (60 for Deck LCD, 90 for Deck OLED, 120+ desktop)
    int sourceFpsCap = 0;            // Optional clean game FPS cap (0 = off, 30 / 40 / 45 / 60)
    bool diagnostics = false;        // Extra verbose logging into ~/.cache/skyfg/skyfg.log
};

struct SkyFgLiveStatus {
    bool active = false;
    bool hdr = false;
    bool compareMode = false;
    int width = 0;
    int height = 0;
    int flowScalePercent = 50;
    int activeMultiplier = 1;        // 1 = passthrough, 2..4 = generating
    float sourceFps = 0.0f;
    float outputFps = 0.0f;
    float gpuMs = 0.0f;
    std::string policyName = "fixed";
    std::string gpuName;
    std::string formatName;
    std::string stateNote = "idle";
};

/**
 * Thread-safe hot-reloading configuration store for SkyFG.
 * Polls config file mtime at most once every 250 ms (zero filesystem I/O on normal presents)
 * and publishes lightweight live status JSON for Decky Loader / HUD tools.
 */
class ConfigStore {
public:
    ConfigStore();

    void setConfigPath(const std::string& path);
    void setStatusPath(const std::string& path);

    // Polls disk at most once every 250ms; returns current validated settings.
    SkyFgSettings poll(uint64_t nowNs);

    // Force immediate load (used on startup and unit tests).
    SkyFgSettings reloadNow();

    // Parse a JSON config string directly (exposed for unit tests).
    static SkyFgSettings parseJson(const std::string& text, const SkyFgSettings& fallback = {});

    // Apply SKYFG_* environment variable overrides on top of file settings.
    static void applyEnvOverrides(SkyFgSettings& s);

    // Write throttled live status JSON (~1 Hz) for Decky UI.
    void publishStatus(const SkyFgLiveStatus& st, uint64_t nowNs, bool force = false);

    // Append a timestamped diagnostic line to ~/.cache/skyfg/skyfg.log.
    void logLine(const std::string& line, bool truncateFirst = false);

    std::string logPath() const;

private:
    std::mutex mu_;
    std::string configPath_;
    std::string statusPath_;
    std::string logPath_;
    bool logInitialized_ = false;
    SkyFgSettings cached_{};
    bool hasLoadedOnce_ = false;
    uint64_t lastPollNs_ = 0;
    uint64_t lastStatusWriteNs_ = 0;
    int64_t lastMtime_ = -1;
};

} // namespace skyfg
