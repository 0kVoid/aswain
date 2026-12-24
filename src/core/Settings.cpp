#include "core/Settings.hpp"

#include "core/JsonModels.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <system_error>

namespace our::core {

SettingsStore::SettingsStore(std::filesystem::path filePath)
    : filePath_(std::move(filePath)) {}

AppSettings SettingsStore::load() const {
    AppSettings s;
    std::ifstream ifs(filePath_, std::ios::binary);
    if (!ifs.is_open()) {
        return s;
    }
    try {
        nlohmann::json j;
        ifs >> j;
        if (!j.is_object()) {
            return s;
        }
        if (j.contains("volume") && j["volume"].is_number()) {
            s.volume = std::clamp(j["volume"].get<float>(), 0.0f, 1.0f);
        }
        if (j.contains("muted") && j["muted"].is_boolean()) {
            s.muted = j["muted"].get<bool>();
        }
        if (j.contains("boostPercent") && j["boostPercent"].is_number_integer()) {
            s.boostPercent = std::clamp(j["boostPercent"].get<int>(), 0, 600);
        }
        if (j.contains("eqPreset") && j["eqPreset"].is_string()) {
            const auto p = j["eqPreset"].get<std::string>();
            if (p == "default" || p == "voice" || p == "bass" || p == "club" || p == "custom") {
                s.eqPreset = p;
            }
        }
        if (j.contains("eqBandsDb") && j["eqBandsDb"].is_array()) {
            const auto& arr = j["eqBandsDb"];
            for (size_t i = 0; i < s.eqBandsDb.size() && i < arr.size(); ++i) {
                if (arr[i].is_number()) {
                    const float val = arr[i].get<float>();
                    s.eqBandsDb[i] = std::isfinite(val) ? std::clamp(val, -12.0f, 12.0f) : 0.0f;
                }
            }
        }
        if (j.contains("playbackSpeed") && j["playbackSpeed"].is_number()) {
            const float sp = j["playbackSpeed"].get<float>();
            if (std::isfinite(sp)) {
                s.playbackSpeed = std::clamp(sp, 0.50f, 1.50f);
            }
        }
        if (j.contains("preservePitch") && j["preservePitch"].is_boolean()) {
            s.preservePitch = j["preservePitch"].get<bool>();
        }
        if (j.contains("reverbPercent") && j["reverbPercent"].is_number_integer()) {
            s.reverbPercent = std::clamp(j["reverbPercent"].get<int>(), 0, 100);
        }
        if (j.contains("normalizeVolume") && j["normalizeVolume"].is_boolean()) {
            s.normalizeVolume = j["normalizeVolume"].get<bool>();
        }
        if (j.contains("crossfadeSeconds") && j["crossfadeSeconds"].is_number_integer()) {
            s.crossfadeSeconds = std::clamp(j["crossfadeSeconds"].get<int>(), 0, 8);
        }
        if (j.contains("audioDeviceId") && j["audioDeviceId"].is_string()) {
            s.audioDeviceId = j["audioDeviceId"].get<std::string>();
        }
        if (j.contains("language") && j["language"].is_string()) {
            const auto lang = j["language"].get<std::string>();
            if (lang == "ru" || lang == "en") {
                s.language = lang;
            }
        }
        if (j.contains("accentColor") && j["accentColor"].is_string()) {
            const auto hex = j["accentColor"].get<std::string>();
            if (hex.size() == 7 && hex[0] == '#' &&
                std::all_of(hex.begin() + 1, hex.end(), [](unsigned char c) { return std::isxdigit(c) != 0; })) {
                s.accentColor = hex;
            }
        }
        if (j.contains("themeSurface") && j["themeSurface"].is_string()) {
            const auto surf = j["themeSurface"].get<std::string>();
            if (surf == "espresso" || surf == "graphite" || surf == "rose" || surf == "oled") {
                s.themeSurface = surf;
            }
        }
        if (j.contains("cacheMaxMb") && j["cacheMaxMb"].is_number_integer()) {
            s.cacheMaxMb = std::clamp(j["cacheMaxMb"].get<int>(), 16, 2048);
        }
        if (j.contains("globalMediaKeys") && j["globalMediaKeys"].is_boolean()) {
            s.globalMediaKeys = j["globalMediaKeys"].get<bool>();
        }
        if (j.contains("minimizeToTray") && j["minimizeToTray"].is_boolean()) {
            s.minimizeToTray = j["minimizeToTray"].get<bool>();
        }
        if (j.contains("customHotkeysEnabled") && j["customHotkeysEnabled"].is_boolean()) {
            s.customHotkeysEnabled = j["customHotkeysEnabled"].get<bool>();
        }
        if (j.contains("hkPlayPause") && j["hkPlayPause"].is_string()) {
            s.hkPlayPause = j["hkPlayPause"].get<std::string>();
        }
        if (j.contains("hkNext") && j["hkNext"].is_string()) {
            s.hkNext = j["hkNext"].get<std::string>();
        }
        if (j.contains("hkPrev") && j["hkPrev"].is_string()) {
            s.hkPrev = j["hkPrev"].get<std::string>();
        }
        if (j.contains("hkLike") && j["hkLike"].is_string()) {
            s.hkLike = j["hkLike"].get<std::string>();
        }
        if (j.contains("hkMiniMode") && j["hkMiniMode"].is_string()) {
            s.hkMiniMode = j["hkMiniMode"].get<std::string>();
        }
        if (j.contains("discordRpc") && j["discordRpc"].is_boolean()) {
            s.discordRpc = j["discordRpc"].get<bool>();
        }
        if (j.contains("discordClientId") && j["discordClientId"].is_string()) {
            const auto cid = j["discordClientId"].get<std::string>();
            if (!cid.empty()) {
                s.discordClientId = cid;
            }
        }
        if (j.contains("networkMode") && j["networkMode"].is_string()) {
            const auto nm = j["networkMode"].get<std::string>();
            if (nm == "auto" || nm == "bypass" || nm == "direct" || nm == "custom") {
                s.networkMode = nm;
            }
        }
        if (j.contains("customProxy") && j["customProxy"].is_string()) {
            s.customProxy = j["customProxy"].get<std::string>();
        }
        if (j.contains("windowWidth") && j["windowWidth"].is_number_integer()) {
            s.windowWidth = std::clamp(j["windowWidth"].get<int>(), 900, 3840);
        }
        if (j.contains("windowHeight") && j["windowHeight"].is_number_integer()) {
            s.windowHeight = std::clamp(j["windowHeight"].get<int>(), 600, 2160);
        }
    } catch (...) {
        return AppSettings{};
    }
    return s;
}

bool SettingsStore::save(const AppSettings& settings) const {
    std::error_code ec;
    std::filesystem::create_directories(filePath_.parent_path(), ec);

    nlohmann::json eqArr = nlohmann::json::array();
    for (float b : settings.eqBandsDb) {
        eqArr.push_back(std::clamp(b, -12.0f, 12.0f));
    }

    nlohmann::json j{
        {"volume", settings.volume},
        {"muted", settings.muted},
        {"boostPercent", settings.boostPercent},
        {"eqPreset", settings.eqPreset},
        {"eqBandsDb", std::move(eqArr)},
        {"playbackSpeed", settings.playbackSpeed},
        {"preservePitch", settings.preservePitch},
        {"reverbPercent", settings.reverbPercent},
        {"normalizeVolume", settings.normalizeVolume},
        {"crossfadeSeconds", settings.crossfadeSeconds},
        {"audioDeviceId", settings.audioDeviceId},
        {"language", settings.language},
        {"accentColor", settings.accentColor},
        {"themeSurface", settings.themeSurface},
        {"cacheMaxMb", settings.cacheMaxMb},
        {"globalMediaKeys", settings.globalMediaKeys},
        {"minimizeToTray", settings.minimizeToTray},
        {"customHotkeysEnabled", settings.customHotkeysEnabled},
        {"hkPlayPause", settings.hkPlayPause},
        {"hkNext", settings.hkNext},
        {"hkPrev", settings.hkPrev},
        {"hkLike", settings.hkLike},
        {"hkMiniMode", settings.hkMiniMode},
        {"discordRpc", settings.discordRpc},
        {"discordClientId", settings.discordClientId},
        {"networkMode", settings.networkMode},
        {"customProxy", settings.customProxy},
        {"windowWidth", settings.windowWidth},
        {"windowHeight", settings.windowHeight},
    };

    const auto tmpPath = filePath_.string() + ".tmp";
    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        ofs << safeJsonDump(j, 2);
        if (!ofs.good()) {
            return false;
        }
    }
    std::filesystem::rename(tmpPath, filePath_, ec);
    if (ec) {
        std::filesystem::remove(filePath_, ec);
        ec.clear();
        std::filesystem::rename(tmpPath, filePath_, ec);
    }
    return !ec;
}

}  // namespace our::core
