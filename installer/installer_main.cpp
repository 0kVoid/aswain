#include <Windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#include "installer/common.h"
#include "installer/resource.h"
#include "aswain_version.h"

#include <string>
#include <vector>

namespace {

constexpr int ID_EDIT_PATH = 1001;
constexpr int ID_BTN_BROWSE = 1002;
constexpr int ID_CHK_DESKTOP = 1003;
constexpr int ID_CHK_RUN = 1004;
constexpr int ID_BTN_INSTALL = 1005;
constexpr int ID_BTN_CANCEL = 1006;
constexpr int ID_PROGRESS = 1007;
constexpr int ID_STATUS = 1008;
constexpr int ID_TITLE = 1009;
constexpr int ID_LABEL_PATH = 1010;

struct Options {
    bool silent = false;
    bool update = false;
    bool noLaunch = false;
    bool desktopShortcut = true;
    DWORD waitPid = 0;
    std::wstring tempDir;
    std::wstring dir;
};

Options parseOptions() {
    Options opt;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return opt;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (_wcsicmp(a.c_str(), L"/S") == 0) {
            opt.silent = true;
        } else if (_wcsicmp(a.c_str(), L"/UPDATE") == 0) {
            opt.update = true;
        } else if (_wcsicmp(a.c_str(), L"/NOLAUNCH") == 0) {
            opt.noLaunch = true;
        } else if (_wcsicmp(a.c_str(), L"/NODESKTOP") == 0) {
            opt.desktopShortcut = false;
        } else if (a.rfind(L"/WAITPID=", 0) == 0) {
            opt.waitPid = static_cast<DWORD>(_wcstoui64(a.c_str() + 9, nullptr, 10));
        } else if (a.rfind(L"/TEMP=", 0) == 0) {
            opt.tempDir = a.substr(6);
            if (opt.tempDir.size() >= 2 && opt.tempDir.front() == L'"' && opt.tempDir.back() == L'"') {
                opt.tempDir = opt.tempDir.substr(1, opt.tempDir.size() - 2);
            }
        } else if (a.rfind(L"/DIR=", 0) == 0) {
            opt.dir = a.substr(5);
            if (opt.dir.size() >= 2 && opt.dir.front() == L'"' && opt.dir.back() == L'"') {
                opt.dir = opt.dir.substr(1, opt.dir.size() - 2);
            }
        } else if (a.rfind(L"/DESKTOP=", 0) == 0) {
            opt.desktopShortcut = a.substr(9) != L"0";
        }
    }
    LocalFree(argv);
    return opt;
}

bool installTo(const std::wstring& rawDir, bool desktopShortcut, bool closeRunning, std::wstring& err) {
    const std::wstring dir = setup::trimTrailingSlashes(rawDir);
    if (dir.empty()) {
        err = L"Не указана папка установки.";
        return false;
    }
    const std::wstring appTarget = dir + L"\\" + setup::kAppExeName;
    const std::wstring unTarget = dir + L"\\" + setup::kUninstallerExeName;

    if (closeRunning) {
        setup::terminateProcessesByImagePath(appTarget);
        Sleep(250);
    }

    if (!setup::dirExists(dir)) {
        const int rc = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
        if (rc != ERROR_SUCCESS && !setup::dirExists(dir)) {
            err = L"Не удалось создать папку установки:\n" + dir;
            return false;
        }
    }

    HINSTANCE mod = GetModuleHandleW(nullptr);
    if (!setup::extractResourceToFile(mod, IDR_PAYLOAD_APP, appTarget)) {
        err = L"Не удалось записать Aswain.exe.\nЗакройте запущенный Aswain и повторите попытку.";
        return false;
    }
    if (!setup::extractResourceToFile(mod, IDR_PAYLOAD_UNINSTALL, unTarget)) {
        err = L"Не удалось записать деинсталлятор.";
        return false;
    }

    const std::wstring desc = L"aswain - SoundCloud player";
    setup::createShortcut(setup::startMenuShortcutPath(), appTarget, dir, desc, appTarget);
    if (desktopShortcut) {
        setup::createShortcut(setup::desktopShortcutPath(), appTarget, dir, desc, appTarget);
    }
    setup::writeUninstallRegistry(dir, ASWAIN_APP_VERSION_W);
    return true;
}

HWND g_hwnd = nullptr;
HWND g_editPath = nullptr;
HWND g_chkDesktop = nullptr;
HWND g_chkRun = nullptr;
HWND g_btnInstall = nullptr;
HWND g_btnCancel = nullptr;
HWND g_btnBrowse = nullptr;
HWND g_progress = nullptr;
HWND g_status = nullptr;
HFONT g_font = nullptr;
std::wstring g_dirOverride;

HWND addControl(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
    HWND hwnd = CreateWindowExW(
        0,
        cls,
        text,
        WS_CHILD | WS_VISIBLE | style,
        x,
        y,
        w,
        h,
        g_hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleW(nullptr),
        nullptr);
    if (hwnd && g_font) {
        SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    }
    return hwnd;
}

void doBrowse() {
    wchar_t current[1024]{};
    GetWindowTextW(g_editPath, current, 1024);
    BROWSEINFOW bi{};
    bi.hwndOwner = g_hwnd;
    bi.lpszTitle = L"Выберите папку для установки Aswain";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    wchar_t path[MAX_PATH]{};
    if (SHGetPathFromIDListW(pidl, path)) {
        SetWindowTextW(g_editPath, path);
    }
    CoTaskMemFree(pidl);
}

void doInstallFromUi() {
    wchar_t pathBuf[1024]{};
    GetWindowTextW(g_editPath, pathBuf, 1024);
    const std::wstring dir = setup::trimTrailingSlashes(pathBuf);
    const bool desktop = SendMessageW(g_chkDesktop, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool runApp = SendMessageW(g_chkRun, BM_GETCHECK, 0, 0) == BST_CHECKED;

    EnableWindow(g_btnInstall, FALSE);
    EnableWindow(g_btnCancel, FALSE);
    EnableWindow(g_btnBrowse, FALSE);
    SetWindowTextW(g_status, L"Установка…");
    SendMessageW(g_progress, PBM_SETPOS, 25, 0);
    UpdateWindow(g_hwnd);

    std::wstring err;
    if (installTo(dir, desktop, true, err)) {
        SendMessageW(g_progress, PBM_SETPOS, 100, 0);
        SetWindowTextW(g_status, L"Готово");
        if (runApp) {
            setup::launchProcess(dir + L"\\" + setup::kAppExeName, L"", dir);
        }
        MessageBoxW(g_hwnd, L"Aswain успешно установлен.", L"Установка Aswain", MB_OK | MB_ICONINFORMATION);
        DestroyWindow(g_hwnd);
    } else {
        SetWindowTextW(g_status, L"Ошибка установки");
        MessageBoxW(g_hwnd, err.c_str(), L"Установка Aswain", MB_OK | MB_ICONERROR);
        EnableWindow(g_btnInstall, TRUE);
        EnableWindow(g_btnCancel, TRUE);
        EnableWindow(g_btnBrowse, TRUE);
    }
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_hwnd = hwnd;
            g_font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
            addControl(L"STATIC", L"Установка aswain", 0, 20, 16, 420, 24, ID_TITLE);
            addControl(L"STATIC", L"Папка установки:", 0, 20, 54, 420, 20, ID_LABEL_PATH);
            g_editPath = addControl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 20, 76, 350, 24, ID_EDIT_PATH);
            g_btnBrowse = addControl(L"BUTTON", L"Обзор…", BS_PUSHBUTTON, 380, 75, 80, 26, ID_BTN_BROWSE);
            g_chkDesktop = addControl(L"BUTTON", L"Создать ярлык на рабочем столе", BS_AUTOCHECKBOX, 20, 118, 420, 22, ID_CHK_DESKTOP);
            g_chkRun = addControl(L"BUTTON", L"Запустить Aswain после установки", BS_AUTOCHECKBOX, 20, 146, 420, 22, ID_CHK_RUN);
            g_status = addControl(L"STATIC", L"", 0, 20, 190, 440, 20, ID_STATUS);
            g_progress = addControl(PROGRESS_CLASSW, L"", 0, 20, 214, 440, 18, ID_PROGRESS);
            SendMessageW(g_progress, PBM_SETRANGE32, 0, 100);
            g_btnInstall = addControl(L"BUTTON", L"Установить", BS_DEFPUSHBUTTON, 255, 250, 95, 30, ID_BTN_INSTALL);
            g_btnCancel = addControl(L"BUTTON", L"Отмена", BS_PUSHBUTTON, 362, 250, 95, 30, ID_BTN_CANCEL);

            const std::wstring initial = g_dirOverride.empty() ? setup::defaultInstallDir() : g_dirOverride;
            SetWindowTextW(g_editPath, initial.c_str());
            SendMessageW(g_chkDesktop, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(g_chkRun, BM_SETCHECK, BST_CHECKED, 0);
            HICON icon = static_cast<HICON>(LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_SETUP_ICON)));
            if (icon) {
                SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
                SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetBkMode(dc, TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
        }
        case WM_COMMAND: {
            const int id = LOWORD(wParam);
            if (id == ID_BTN_BROWSE && HIWORD(wParam) == BN_CLICKED) {
                doBrowse();
            } else if (id == ID_BTN_INSTALL && HIWORD(wParam) == BN_CLICKED) {
                doInstallFromUi();
            } else if ((id == ID_BTN_CANCEL || id == IDCANCEL) && HIWORD(wParam) == BN_CLICKED) {
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void runGui() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = L"AswainSetupWnd";
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_SETUP_ICON));
    RegisterClassW(&wc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc{0, 0, 480, 300};
    AdjustWindowRect(&rc, style, FALSE);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const int sx = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    const int sy = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    HWND hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"Установка Aswain",
        style,
        sx < 0 ? 0 : sx,
        sy < 0 ? 0 : sy,
        w,
        h,
        nullptr,
        nullptr,
        wc.hInstance,
        nullptr);
    if (!hwnd) return;
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE /*hInst*/, HINSTANCE /*hPrev*/, PWSTR /*cmd*/, int /*show*/) {
    SetProcessDPIAware();
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const Options opt = parseOptions();
    int exitCode = 0;

    if (opt.update) {
        std::wstring installDir = opt.dir.empty() ? setup::readInstallDirFromRegistry() : opt.dir;
        if (installDir.empty()) installDir = setup::defaultInstallDir();
        installDir = setup::trimTrailingSlashes(installDir);
        if (opt.waitPid != 0) {
            setup::waitForProcessExit(opt.waitPid, 20000);
        }
        const std::wstring appTarget = installDir + L"\\" + setup::kAppExeName;
        setup::terminateProcessesByImagePath(appTarget);
        Sleep(150);
        std::wstring err;
        if (!installTo(installDir, true, false, err)) {
            MessageBoxW(nullptr, err.c_str(), L"Обновление Aswain", MB_OK | MB_ICONERROR);
            exitCode = 1;
        } else if (!opt.noLaunch) {
            setup::launchProcess(appTarget, L"", installDir);
        }
        setup::scheduledRemoveDirectory(opt.tempDir.empty() ? setup::defaultUpdateTempDir() : opt.tempDir);
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return exitCode;
    }

    if (opt.silent) {
        const std::wstring installDir = setup::trimTrailingSlashes(opt.dir.empty() ? setup::defaultInstallDir() : opt.dir);
        std::wstring err;
        if (!installTo(installDir, opt.desktopShortcut, true, err)) {
            MessageBoxW(nullptr, err.c_str(), L"Установка Aswain", MB_OK | MB_ICONERROR);
            exitCode = 1;
        } else if (!opt.noLaunch) {
            setup::launchProcess(installDir + L"\\" + setup::kAppExeName, L"", installDir);
        }
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return exitCode;
    }

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&icc);
    g_dirOverride = opt.dir;
    runGui();
    if (SUCCEEDED(hrCom)) CoUninitialize();
    return exitCode;
}
