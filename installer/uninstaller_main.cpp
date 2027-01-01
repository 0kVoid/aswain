#include <Windows.h>
#include <shellapi.h>

#include "installer/common.h"

#include <string>

namespace {

bool isSilent() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    bool silent = false;
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"/S") == 0) {
            silent = true;
            break;
        }
    }
    LocalFree(argv);
    return silent;
}

std::wstring ownDirectory() {
    std::wstring buf(1024, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0 || len >= buf.size()) return {};
    buf.resize(len);
    return setup::parentDir(buf);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE /*hInst*/, HINSTANCE /*hPrev*/, PWSTR /*cmd*/, int /*show*/) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool silent = isSilent();
    std::wstring dir = setup::readInstallDirFromRegistry();
    if (dir.empty()) dir = ownDirectory();
    dir = setup::trimTrailingSlashes(dir);

    if (!silent) {
        const std::wstring msg =
            L"Удалить aswain из папки:\n" + dir + L"\n\nПродолжить?";
        if (MessageBoxW(nullptr, msg.c_str(), L"Удаление Aswain", MB_YESNO | MB_ICONQUESTION) != IDYES) {
            CoUninitialize();
            return 0;
        }
    }

    const std::wstring appTarget = dir + L"\\" + setup::kAppExeName;
    setup::terminateProcessesByImagePath(appTarget);
    Sleep(250);
    setup::deleteAppShortcuts();
    setup::removeUninstallRegistry();
    DeleteFileW((dir + L"\\" + setup::kAppExeName).c_str());
    DeleteFileW((dir + L"\\" + setup::kUninstallerExeName).c_str());
    setup::scheduledRemoveDirectory(dir);

    if (!silent) {
        MessageBoxW(nullptr, L"Aswain удалён.", L"Удаление Aswain", MB_OK | MB_ICONINFORMATION);
    }
    CoUninitialize();
    return 0;
}
