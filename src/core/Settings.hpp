#pragma once

#include <array>
#include <filesystem>
#include <string>

namespace our::core {

struct AppSettings {
    float volume = 0.85f;            // 0.0 .. 1.0
    bool muted = false;
    int boostPercent = 100;          // 0 .. 600
    std::string eqPreset = "default";  // "default", "voice", "bass", "club", "custom"
    std::array<float, 10> eqBandsDb{};  // 31..16k Hz, -12.0 .. +12.0 dB
    float playbackSpeed = 1.0f;         // 0.50 .. 1.50
    bool preservePitch = true;          // Time-stretch keeps vocal/key pitch natural
    int reverbPercent = 0;              // 0 .. 100
    bool normalizeVolume = false;
    int crossfadeSeconds = 0;           // 0 .. 8
    std::string audioDeviceId;       // Empty means system default device
    std::string language = "ru";     // "ru" or "en"
    std::string accentColor = "#ff5500";
    std::string themeSurface = "espresso";  // "espresso", "graphite", "rose", "oled"
    int cacheMaxMb = 128;
    bool globalMediaKeys = true;
    bool minimizeToTray = true;
    bool customHotkeysEnabled = true;
    std::string hkPlayPause = "Ctrl+Alt+P";
    std::string hkNext = "Ctrl+Alt+Right";
    std::string hkPrev = "Ctrl+Alt+Left";
    std::string hkLike = "Ctrl+Alt+L";
    std::string hkMiniMode = "Ctrl+Alt+M";
    bool discordRpc = true;
    std::string discordClientId = "1583897862448615487";
    std::string networkMode = "auto";  // "auto", "bypass", "direct", "custom"
    std::string customProxy;
    int windowWidth = 1280;
    int windowHeight = 820;
};

class SettingsStore {
public:
    explicit SettingsStore(std::filesystem::path filePath);

    [[nodiscard]] AppSettings load() const;
    bool save(const AppSettings& settings) const;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return filePath_; }

private:
    std::filesystem::path filePath_;
};

}  // namespace our::core
