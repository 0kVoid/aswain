#pragma once

#include <filesystem>

namespace our::platform {

struct AppPaths {
    std::filesystem::path rootDir;
    std::filesystem::path settingsFile;
    std::filesystem::path sessionFile;
    std::filesystem::path accountsFile;
    std::filesystem::path historyFile;
    std::filesystem::path recentMixesFile;
    std::filesystem::path customMixesFile;
    std::filesystem::path wavePrefsFile;
    std::filesystem::path playbackStateFile;
    std::filesystem::path queueFile;
    std::filesystem::path statsFile;
    std::filesystem::path offlineIndexFile;
    std::filesystem::path offlineDir;
    std::filesystem::path cacheDir;
    std::filesystem::path modelsDir;
    std::filesystem::path webViewDataDir;
};

[[nodiscard]] AppPaths getAppPathsForBase(const std::filesystem::path& baseDir);
[[nodiscard]] AppPaths getAppPaths();
[[nodiscard]] std::filesystem::path getMusicExportDir();
void ensureTasteRefreshScheduled();

}  // namespace our::platform
