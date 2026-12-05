#include "skyfg_config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace skyfg {

namespace {

std::string defaultConfigFile() {
    if (const char* envPath = std::getenv("SKYFG_CONFIG")) {
        if (envPath[0] != '\0') return std::string(envPath);
    }
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME")) {
        if (xdg[0] != '\0') return std::string(xdg) + "/skyfg/config.json";
    }
    if (const char* home = std::getenv("HOME")) {
        if (home[0] != '\0') return std::string(home) + "/.config/skyfg/config.json";
    }
#ifdef _WIN32
    if (const char* appData = std::getenv("APPDATA")) {
        if (appData[0] != '\0') return std::string(appData) + "\\skyfg\\config.json";
    }
#endif
    return "skyfg_config.json";
}

std::string defaultStatusFile() {
    if (const char* envPath = std::getenv("SKYFG_STATUS_FILE")) {
        if (envPath[0] != '\0') return std::string(envPath);
    }
    if (const char* xdg = std::getenv("XDG_CACHE_HOME")) {
        if (xdg[0] != '\0') return std::string(xdg) + "/skyfg/status.json";
    }
    if (const char* home = std::getenv("HOME")) {
        if (home[0] != '\0') return std::string(home) + "/.cache/skyfg/status.json";
    }
#ifdef _WIN32
    if (const char* local = std::getenv("LOCALAPPDATA")) {
        if (local[0] != '\0') return std::string(local) + "\\skyfg\\status.json";
    }
#endif
    return "skyfg_status.json";
}

std::string defaultLogFile() {
    if (const char* envPath = std::getenv("SKYFG_LOG_FILE")) {
        if (envPath[0] != '\0') return std::string(envPath);
    }
    if (const char* xdg = std::getenv("XDG_CACHE_HOME")) {
        if (xdg[0] != '\0') return std::string(xdg) + "/skyfg/skyfg.log";
    }
    if (const char* home = std::getenv("HOME")) {
        if (home[0] != '\0') return std::string(home) + "/.cache/skyfg/skyfg.log";
    }
#ifdef _WIN32
    if (const char* local = std::getenv("LOCALAPPDATA")) {
        if (local[0] != '\0') return std::string(local) + "\\skyfg\\skyfg.log";
    }
#endif
    return "skyfg.log";
}

int64_t getFileMtime(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) return -1;
    return static_cast<int64_t>(st.st_mtime);
}

bool findJsonValue(const std::string& json, const std::string& key, std::string& outRaw) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    pos++;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) pos++;
    if (pos >= json.size()) return false;

    if (json[pos] == '"') {
        size_t end = json.find('"', pos + 1);
        if (end == std::string::npos) return false;
        outRaw = json.substr(pos + 1, end - pos - 1);
        return true;
    }
    size_t end = pos;
    while (end < json.size() && json[end] != ',' && json[end] != '}' && json[end] != ']' &&
           !std::isspace(static_cast<unsigned char>(json[end]))) {
        end++;
    }
    outRaw = json.substr(pos, end - pos);
    return !outRaw.empty();
}

bool parseBool(const std::string& s, bool fallback) {
    if (s == "true" || s == "1" || s == "yes" || s == "on") return true;
    if (s == "false" || s == "0" || s == "no" || s == "off") return false;
    return fallback;
}

int parseInt(const std::string& s, int fallback) {
    try {
        return std::stoi(s);
    } catch (...) {
        return fallback;
    }
}

float parseFloat(const std::string& s, float fallback) {
    try {
        return std::stof(s);
    } catch (...) {
        return fallback;
    }
}

std::string escapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

void clampSettings(SkyFgSettings& s) {
    s.multiplier = std::clamp(s.multiplier, 2, 4);
    s.adaptiveTargetFps = std::clamp(s.adaptiveTargetFps, 30, 240);
    s.flowScalePercent = std::clamp(s.flowScalePercent, 25, 100);
    s.hudProtect = std::clamp(s.hudProtect, 0.0f, 1.0f);
    s.maxRefreshHz = std::clamp(s.maxRefreshHz, 30, 360);
    if (s.sourceFpsCap != 0) {
        s.sourceFpsCap = std::clamp(s.sourceFpsCap, 20, 120);
    }
}

} // namespace

ConfigStore::ConfigStore()
    : configPath_(defaultConfigFile()),
      statusPath_(defaultStatusFile()),
      logPath_(defaultLogFile()) {}

void ConfigStore::setConfigPath(const std::string& path) {
    std::lock_guard<std::mutex> lock(mu_);
    configPath_ = path;
    lastMtime_ = -1;
    hasLoadedOnce_ = false;
}

void ConfigStore::setStatusPath(const std::string& path) {
    std::lock_guard<std::mutex> lock(mu_);
    statusPath_ = path;
}

SkyFgSettings ConfigStore::parseJson(const std::string& text, const SkyFgSettings& fallback) {
    SkyFgSettings s = fallback;
    std::string raw;
    if (findJsonValue(text, "enabled", raw)) s.enabled = parseBool(raw, s.enabled);
    if (findJsonValue(text, "policy", raw)) {
        if (raw == "adaptive") s.policy = PacingPolicy::Adaptive;
        else if (raw == "fixed") s.policy = PacingPolicy::Fixed;
    }
    if (findJsonValue(text, "multiplier", raw)) s.multiplier = parseInt(raw, s.multiplier);
    if (findJsonValue(text, "adaptiveTargetFps", raw)) s.adaptiveTargetFps = parseInt(raw, s.adaptiveTargetFps);
    if (findJsonValue(text, "flowScalePercent", raw)) s.flowScalePercent = parseInt(raw, s.flowScalePercent);
    if (findJsonValue(text, "hudProtect", raw)) s.hudProtect = parseFloat(raw, s.hudProtect);
    if (findJsonValue(text, "compareMode", raw)) s.compareMode = parseBool(raw, s.compareMode);
    if (findJsonValue(text, "allowHdr", raw)) s.allowHdr = parseBool(raw, s.allowHdr);
    if (findJsonValue(text, "maxRefreshHz", raw)) s.maxRefreshHz = parseInt(raw, s.maxRefreshHz);
    if (findJsonValue(text, "sourceFpsCap", raw)) s.sourceFpsCap = parseInt(raw, s.sourceFpsCap);
    if (findJsonValue(text, "diagnostics", raw)) s.diagnostics = parseBool(raw, s.diagnostics);
    if (findJsonValue(text, "presentMode", raw)) {
        if (raw == "fifo") s.presentMode = PresentModePref::Fifo;
        else if (raw == "mailbox") s.presentMode = PresentModePref::Mailbox;
        else if (raw == "immediate") s.presentMode = PresentModePref::Immediate;
        else s.presentMode = PresentModePref::Auto;
    }
    clampSettings(s);
    return s;
}

void ConfigStore::applyEnvOverrides(SkyFgSettings& s) {
    if (const char* v = std::getenv("SKYFG_ENABLED")) s.enabled = parseBool(v, s.enabled);
    if (const char* v = std::getenv("SKYFG_MULTIPLIER")) s.multiplier = parseInt(v, s.multiplier);
    if (const char* v = std::getenv("SKYFG_POLICY")) {
        std::string p(v);
        if (p == "adaptive") s.policy = PacingPolicy::Adaptive;
        else if (p == "fixed") s.policy = PacingPolicy::Fixed;
    }
    if (const char* v = std::getenv("SKYFG_TARGET_FPS")) s.adaptiveTargetFps = parseInt(v, s.adaptiveTargetFps);
    if (const char* v = std::getenv("SKYFG_FLOW_SCALE")) s.flowScalePercent = parseInt(v, s.flowScalePercent);
    if (const char* v = std::getenv("SKYFG_HUD_PROTECT")) s.hudProtect = parseFloat(v, s.hudProtect);
    if (const char* v = std::getenv("SKYFG_COMPARE")) s.compareMode = parseBool(v, s.compareMode);
    if (const char* v = std::getenv("SKYFG_MAX_HZ")) s.maxRefreshHz = parseInt(v, s.maxRefreshHz);
    if (const char* v = std::getenv("SKYFG_FPS_CAP")) s.sourceFpsCap = parseInt(v, s.sourceFpsCap);
    if (const char* v = std::getenv("SKYFG_DIAGNOSTICS")) s.diagnostics = parseBool(v, s.diagnostics);
    clampSettings(s);
}

SkyFgSettings ConfigStore::reloadNow() {
    std::lock_guard<std::mutex> lock(mu_);
    SkyFgSettings s{};
    std::ifstream f(configPath_);
    if (f.is_open()) {
        std::ostringstream ss;
        ss << f.rdbuf();
        s = parseJson(ss.str(), s);
        lastMtime_ = getFileMtime(configPath_);
    }
    applyEnvOverrides(s);
    cached_ = s;
    hasLoadedOnce_ = true;
    return cached_;
}

SkyFgSettings ConfigStore::poll(uint64_t nowNs) {
    std::lock_guard<std::mutex> lock(mu_);
    // Poll at most once every 250 ms (zero hot-path filesystem I/O)
    constexpr uint64_t kPollIntervalNs = 250'000'000ULL;
    if (hasLoadedOnce_ && nowNs > lastPollNs_ && (nowNs - lastPollNs_) < kPollIntervalNs) {
        return cached_;
    }
    lastPollNs_ = nowNs;

    const int64_t mtime = getFileMtime(configPath_);
    if (!hasLoadedOnce_ || mtime != lastMtime_) {
        SkyFgSettings s{};
        if (mtime >= 0) {
            std::ifstream f(configPath_);
            if (f.is_open()) {
                std::ostringstream ss;
                ss << f.rdbuf();
                s = parseJson(ss.str(), s);
            }
        }
        applyEnvOverrides(s);
        cached_ = s;
        lastMtime_ = mtime;
        hasLoadedOnce_ = true;
    }
    return cached_;
}

void ConfigStore::publishStatus(const SkyFgLiveStatus& st, uint64_t nowNs, bool force) {
    std::lock_guard<std::mutex> lock(mu_);
    constexpr uint64_t kStatusIntervalNs = 1'000'000'000ULL;
    if (!force && nowNs > lastStatusWriteNs_ && (nowNs - lastStatusWriteNs_) < kStatusIntervalNs) {
        return;
    }
    lastStatusWriteNs_ = nowNs;

    std::ostringstream oss;
    oss << "{\n"
        << "  \"version\": \"" << SKYFG_VERSION_STR << "\",\n"
        << "  \"active\": " << (st.active ? "true" : "false") << ",\n"
        << "  \"hdr\": " << (st.hdr ? "true" : "false") << ",\n"
        << "  \"compareMode\": " << (st.compareMode ? "true" : "false") << ",\n"
        << "  \"width\": " << st.width << ",\n"
        << "  \"height\": " << st.height << ",\n"
        << "  \"flowScalePercent\": " << st.flowScalePercent << ",\n"
        << "  \"activeMultiplier\": " << st.activeMultiplier << ",\n"
        << "  \"sourceFps\": " << st.sourceFps << ",\n"
        << "  \"outputFps\": " << st.outputFps << ",\n"
        << "  \"gpuMs\": " << st.gpuMs << ",\n"
        << "  \"policy\": \"" << escapeJson(st.policyName) << "\",\n"
        << "  \"gpu\": \"" << escapeJson(st.gpuName) << "\",\n"
        << "  \"format\": \"" << escapeJson(st.formatName) << "\",\n"
        << "  \"state\": \"" << escapeJson(st.stateNote) << "\"\n"
        << "}\n";

    // Atomic temp-file write so Decky UI never reads a partial JSON file
    const std::string tmpPath = statusPath_ + ".tmp";
    std::ofstream out(tmpPath, std::ios::trunc);
    if (!out.is_open()) return;
    out << oss.str();
    out.close();
    std::remove(statusPath_.c_str());
    std::rename(tmpPath.c_str(), statusPath_.c_str());
}

void ConfigStore::logLine(const std::string& line, bool truncateFirst) {
    std::lock_guard<std::mutex> lock(mu_);
    const bool trunc = truncateFirst || !logInitialized_;
    std::ofstream out(logPath_, trunc ? std::ios::trunc : std::ios::app);
    if (!out.is_open()) return;
    logInitialized_ = true;
    out << line << "\n";
    out.flush();
}

std::string ConfigStore::logPath() const {
    return logPath_;
}

} // namespace skyfg
