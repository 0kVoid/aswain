#include "core/DiskCache.hpp"
#include "platform/PlatformPaths.hpp"
#include "soundcloud/RuBypassProxy.hpp"
#include "soundcloud/SessionStore.hpp"
#include "soundcloud/SoundCloudClient.hpp"
#include "ui/AppController.hpp"
#include "ui/WebViewHost.hpp"

#include <Windows.h>
#include <shellapi.h>

#include <cwchar>
#include <cstdint>
#include <string>
#include <string_view>

namespace {

std::wstring getCurrentExePathLower() {
    std::wstring buf(1024, L'\0');
    DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0 || len >= buf.size()) {
        return {};
    }
    buf.resize(len);
    CharLowerBuffW(buf.data(), static_cast<DWORD>(buf.size()));
    return buf;
}

std::wstring fnv1aHex(std::wstring_view s) {
    uint64_t h = 14695981039346656037ULL;
    for (wchar_t ch : s) {
        h ^= static_cast<uint64_t>(ch);
        h *= 1099511628211ULL;
    }
    wchar_t out[17]{};
    swprintf_s(out, L"%016llx", static_cast<unsigned long long>(h));
    return std::wstring(out);
}

struct FindMainWinCtx {
    std::wstring targetExeLower;
    HWND found = nullptr;
    DWORD pid = 0;
};

BOOL CALLBACK enumFindMainWinProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<FindMainWinCtx*>(lParam);
    wchar_t cls[64]{};
    if (!GetClassNameW(hwnd, cls, 64) || wcscmp(cls, L"AswainMainWindow") != 0) {
        return TRUE;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        return TRUE;
    }
    if (!ctx->targetExeLower.empty()) {
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hProc) {
            std::wstring pathBuf(1024, L'\0');
            DWORD sz = static_cast<DWORD>(pathBuf.size());
            const BOOL ok = QueryFullProcessImageNameW(hProc, 0, pathBuf.data(), &sz);
            CloseHandle(hProc);
            if (ok && sz > 0) {
                pathBuf.resize(sz);
                CharLowerBuffW(pathBuf.data(), static_cast<DWORD>(pathBuf.size()));
                if (pathBuf != ctx->targetExeLower) {
                    return TRUE;
                }
            }
        }
    }
    ctx->found = hwnd;
    ctx->pid = pid;
    return FALSE;
}

std::wstring utf8ToWide(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR pCmdLine, int nCmdShow) {
    if (pCmdLine && std::wcsstr(pCmdLine, L"--refresh-taste") != nullptr) {
        const bool ifDueOnly = std::wcsstr(pCmdLine, L"--if-due") != nullptr;
        const auto paths = our::platform::getAppPaths();
        our::soundcloud::SessionStore sessionStore(
            paths.sessionFile,
            paths.historyFile,
            paths.recentMixesFile,
            paths.queueFile,
            paths.statsFile,
            paths.offlineIndexFile,
            paths.wavePrefsFile,
            paths.playbackStateFile,
            paths.customMixesFile);
        if (ifDueOnly && !sessionStore.isTasteRefreshDue(our::soundcloud::SoundCloudClient::kTasteRefreshIntervalSec)) {
            return 0;
        }
        our::core::DiskCache cache(paths.cacheDir, 64ULL * 1024ULL * 1024ULL);
        our::soundcloud::RuBypassProxy bypassProxy;
        bypassProxy.start();
        our::soundcloud::SoundCloudClient sc(cache, sessionStore, &bypassProxy);
        (void)sc.ensureClientId(false);
        (void)sc.refreshTasteProfile(!ifDueOnly);
        bypassProxy.stop();
        return 0;
    }

    const std::wstring exeLower = getCurrentExePathLower();
    const std::wstring mutexName = L"Local\\AswainInstance_" + fnv1aHex(exeLower);
    HANDLE instanceMutex = CreateMutexW(nullptr, FALSE, mutexName.c_str());
    if (instanceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        const UINT activateMsg = RegisterWindowMessageW(L"AswainActivateExistingWindow_v1");
        bool activatedExisting = false;
        for (int attempt = 0; attempt < 8; ++attempt) {
            FindMainWinCtx ctx{exeLower, nullptr, 0};
            EnumWindows(&enumFindMainWinProc, reinterpret_cast<LPARAM>(&ctx));
            if (ctx.found && IsWindow(ctx.found)) {
                if (ctx.pid != 0) {
                    AllowSetForegroundWindow(ctx.pid);
                }
                PostMessageW(ctx.found, activateMsg, 0, 0);
                activatedExisting = true;
                break;
            }
            Sleep(50);
        }
        CloseHandle(instanceMutex);
        instanceMutex = nullptr;
        if (activatedExisting) {
            return 0;
        }
        // Previous process had no live window (e.g. closing/exiting): proceed cleanly without blocking launch.
    }

    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hrCom)) {
        if (instanceMutex) CloseHandle(instanceMutex);
        return 1;
    }

    int exitCode = 1;
    {
        our::ui::AppController controller;
        our::ui::WebViewHost host(controller);

        controller.setCallbacks(
            [&host](std::string&& envelopeJson) {
                host.postEnvelopeToUi(std::move(envelopeJson));
            },
            [&host](std::string_view url) {
                host.openAuthModal(url);
            },
            [&host]() {
                host.clearSoundCloudCookies();
            },
            [](std::string_view url) {
                const std::wstring wUrl = utf8ToWide(url);
                if (!wUrl.empty()) {
                    ShellExecuteW(nullptr, L"open", wUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
            },
            [&host](bool enabled) {
                host.setGlobalMediaKeysEnabled(enabled);
            },
            [&host](const our::ui::SmtcTrackInfo& info) {
                host.updateSmtcTrack(info);
            },
            [&host](bool playing, bool paused, double posSec, double durSec) {
                host.updateSmtcState(playing, paused, posSec, durSec);
            },
            [&host](
                const std::string& url,
                const std::string& method,
                const std::string& token,
                const std::string& body,
                our::ui::WebViewHost::BrowserApiDoneFn done) {
                host.performBrowserApiRequest(url, method, token, body, std::move(done));
            },
            [&host](std::string_view cmd) {
                host.handleWindowCommand(cmd);
            },
            [&host](std::string_view text) {
                host.copyTextToClipboard(text);
            },
            [&host](const our::platform::CustomHotkeyBindings& bindings) {
                host.setCustomHotkeys(bindings);
            },
            [&host](std::string_view token, std::string_view refreshToken) {
                host.updateAuthCookies(token, refreshToken);
            });

        if (host.createAndShow(hInstance, nCmdShow)) {
            exitCode = host.runMessageLoop();
        }
        if (instanceMutex) {
            CloseHandle(instanceMutex);
            instanceMutex = nullptr;
        }
    }

    CoUninitialize();
    return exitCode;
}
