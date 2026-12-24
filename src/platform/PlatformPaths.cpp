#include "platform/PlatformPaths.hpp"

#include <Windows.h>
#include <ShlObj.h>

#include <system_error>

namespace our::platform {

AppPaths getAppPathsForBase(const std::filesystem::path& baseDir) {
    AppPaths paths;
    paths.rootDir = baseDir / L"Aswain";
    paths.settingsFile = paths.rootDir / L"settings.json";
    paths.sessionFile = paths.rootDir / L"session.json";
    paths.accountsFile = paths.rootDir / L"accounts.json";
    paths.historyFile = paths.rootDir / L"history.json";
    paths.recentMixesFile = paths.rootDir / L"recent_mixes.json";
    paths.customMixesFile = paths.rootDir / L"custom_mixes.json";
    paths.wavePrefsFile = paths.rootDir / L"wave_prefs.json";
    paths.playbackStateFile = paths.rootDir / L"playback_state.json";
    paths.queueFile = paths.rootDir / L"queue.json";
    paths.statsFile = paths.rootDir / L"play_stats.json";
    paths.offlineIndexFile = paths.rootDir / L"offline_tracks.json";
    paths.offlineDir = paths.rootDir / L"offline";
    paths.cacheDir = paths.rootDir / L"cache";
    paths.modelsDir = paths.rootDir / L"models";
    paths.webViewDataDir = paths.rootDir / L"webview2";

    std::error_code ec;
    auto absorbLegacy = [&](const std::filesystem::path& legacyDir) {
        if (!std::filesystem::exists(legacyDir, ec) || !std::filesystem::is_directory(legacyDir, ec)) {
            return;
        }
        if (!std::filesystem::exists(paths.rootDir, ec)) {
            std::filesystem::rename(legacyDir, paths.rootDir, ec);
        }
        if (std::filesystem::exists(legacyDir, ec)) {
            std::filesystem::create_directories(paths.rootDir, ec);
            std::filesystem::copy(
                legacyDir,
                paths.rootDir,
                std::filesystem::copy_options::recursive | std::filesystem::copy_options::skip_existing,
                ec);
            std::filesystem::remove_all(legacyDir, ec);
        }
    };
    // "Soundline" is the most recent previous name: absorb it first so its data wins over older "OurProject" data.
    absorbLegacy(baseDir / L"Soundline");
    absorbLegacy(baseDir / L"OurProject");

    std::filesystem::create_directories(paths.rootDir, ec);
    std::filesystem::create_directories(paths.offlineDir, ec);
    std::filesystem::create_directories(paths.cacheDir, ec);
    std::filesystem::create_directories(paths.modelsDir, ec);
    std::filesystem::create_directories(paths.webViewDataDir, ec);
    return paths;
}

AppPaths getAppPaths() {
    std::filesystem::path baseDir;
    PWSTR appDataPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &appDataPath)) &&
        appDataPath != nullptr) {
        baseDir = std::filesystem::path(appDataPath);
        CoTaskMemFree(appDataPath);
    } else {
        baseDir = std::filesystem::temp_directory_path();
    }
    return getAppPathsForBase(baseDir);
}

std::filesystem::path getMusicExportDir() {
    std::filesystem::path baseDir;
    PWSTR musicPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, KF_FLAG_CREATE, nullptr, &musicPath)) &&
        musicPath != nullptr) {
        baseDir = std::filesystem::path(musicPath);
        CoTaskMemFree(musicPath);
    } else if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, KF_FLAG_CREATE, nullptr, &musicPath)) &&
               musicPath != nullptr) {
        baseDir = std::filesystem::path(musicPath);
        CoTaskMemFree(musicPath);
    } else {
        baseDir = std::filesystem::temp_directory_path();
    }
    std::filesystem::path out = baseDir / L"Aswain";
    std::error_code ec;
    std::filesystem::create_directories(out, ec);
    return out;
}

void ensureTasteRefreshScheduled() {
    wchar_t exeBuf[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return;
    }
    const std::filesystem::path exePath(exeBuf);
    const std::wstring filename = exePath.filename().wstring();
    if (_wcsicmp(filename.c_str(), L"Aswain.exe") != 0) {
        return;
    }
    const std::wstring pathLower = [&]() {
        std::wstring s = exePath.wstring();
        for (auto& ch : s) ch = static_cast<wchar_t>(towlower(ch));
        return s;
    }();
    if (pathLower.find(L"\\temp\\") != std::wstring::npos) {
        return;
    }

    const std::wstring quotedCmd = L"\"" + exePath.wstring() + L"\" --refresh-taste --if-due";

    // Register logon catch-up for current user (exits immediately unless >= 12h elapsed)
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            0,
            nullptr,
            0,
            KEY_SET_VALUE,
            nullptr,
            &hKey,
            nullptr) == ERROR_SUCCESS && hKey) {
        const DWORD bytes = static_cast<DWORD>((quotedCmd.size() + 1) * sizeof(wchar_t));
        RegSetValueExW(
            hKey,
            L"AswainTasteSync",
            0,
            REG_SZ,
            reinterpret_cast<const BYTE*>(quotedCmd.c_str()),
            bytes);
        RegCloseKey(hKey);
    }

    // Register 12-hour per-user background task (runs silently even while GUI is closed)
    std::wstring cmdLine =
        L"schtasks.exe /Create /F /TN \"Aswain\\TasteRefresh\" /SC HOURLY /MO 12 /TR \"\\\"" +
        exePath.wstring() + L"\\\" --refresh-taste --if-due\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(
            nullptr,
            cmdLine.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW | DETACHED_PROCESS,
            nullptr,
            nullptr,
            &si,
            &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

}  // namespace our::platform
