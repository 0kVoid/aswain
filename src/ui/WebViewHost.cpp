#include "ui/WebViewHost.hpp"

#include "core/JsonModels.hpp"
#include "resource.h"

#include <nlohmann/json.hpp>
#include <shellapi.h>
#include <shlwapi.h>
#if defined(_MSC_VER)
#include <WebView2EnvironmentOptions.h>
#include <wrl/event.h>
#include <wrl/implements.h>
#else
#include <WebView2.h>
#include "platform/WrlCompat.hpp"

#define SOUNDLINE_WV2_UUIDOF(Iface) \
    template <> constexpr const GUID& __mingw_uuidof<Iface>() { return IID_##Iface; }

SOUNDLINE_WV2_UUIDOF(ICoreWebView2_2)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2_8)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2_19)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2Controller2)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2EnvironmentOptions)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2GetCookiesCompletedHandler)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2WebResourceRequestedEventHandler)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2WebMessageReceivedEventHandler)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2NavigationCompletedEventHandler)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2NewWindowRequestedEventHandler)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2NavigationStartingEventHandler)
SOUNDLINE_WV2_UUIDOF(ICoreWebView2WindowCloseRequestedEventHandler)
#undef SOUNDLINE_WV2_UUIDOF
#endif
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace our::ui {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT WM_APP_FLUSH_EVENTS = WM_APP + 1;
constexpr UINT WM_APP_OPEN_AUTH = WM_APP + 2;
constexpr UINT WM_APP_CLEAR_COOKIES = WM_APP + 3;
constexpr UINT WM_APP_COMPLETE_AUTH = WM_APP + 4;
constexpr UINT WM_APP_SMTC_TRACK = WM_APP + 5;
constexpr UINT WM_APP_SMTC_STATE = WM_APP + 6;
constexpr UINT WM_APP_API_FETCH = WM_APP + 7;
constexpr UINT WM_APP_WIN_CMD = WM_APP + 8;
constexpr UINT WM_APP_CLOSE_POPUP = WM_APP + 9;
constexpr UINT WM_APP_AUTH_REDIRECT = WM_APP + 10;
constexpr UINT WM_APP_TRAY_ICON = WM_APP + 11;
constexpr UINT WM_APP_SET_HOTKEYS = WM_APP + 12;
constexpr UINT WM_APP_UPDATE_COOKIES = WM_APP + 13;
constexpr UINT_PTR kAuthPollTimerId = 1;
constexpr UINT_PTR kBridgeReadyTimerId = 2;

constexpr UINT kTrayIconId = 1;
constexpr UINT kTrayCmdToggleShow = 3001;
constexpr UINT kTrayCmdPlayPause = 3002;
constexpr UINT kTrayCmdNext = 3003;
constexpr UINT kTrayCmdPrev = 3004;
constexpr UINT kTrayCmdMini = 3005;
constexpr UINT kTrayCmdExit = 3006;

#if !defined(_MSC_VER)
using CreateWv2EnvFn = HRESULT(STDAPICALLTYPE*)(
    PCWSTR,
    PCWSTR,
    ICoreWebView2EnvironmentOptions*,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

HRESULT createWebView2EnvironmentEmbedded(
    HINSTANCE hInst,
    const std::filesystem::path& loaderDir,
    PCWSTR browserExecFolder,
    PCWSTR userDataFolder,
    ICoreWebView2EnvironmentOptions* opts,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler* handler) {
    static HMODULE s_loader = nullptr;
    static CreateWv2EnvFn s_fn = nullptr;
    if (!s_fn) {
        std::error_code ec;
        std::filesystem::create_directories(loaderDir, ec);
        const auto dllPath = loaderDir / L"WebView2Loader.dll";
        HRSRC hRes = FindResourceW(hInst, MAKEINTRESOURCEW(IDR_WEBVIEW2_LOADER), RT_RCDATA);
        if (hRes) {
            const DWORD sz = SizeofResource(hInst, hRes);
            HGLOBAL hMem = LoadResource(hInst, hRes);
            const void* ptr = hMem ? LockResource(hMem) : nullptr;
            if (ptr && sz > 0) {
                const uintmax_t curSz = std::filesystem::exists(dllPath, ec)
                    ? std::filesystem::file_size(dllPath, ec)
                    : uintmax_t{0};
                if (curSz != sz) {
                    HANDLE hFile = CreateFileW(
                        dllPath.c_str(),
                        GENERIC_WRITE,
                        FILE_SHARE_READ,
                        nullptr,
                        CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL,
                        nullptr);
                    if (hFile != INVALID_HANDLE_VALUE) {
                        DWORD written = 0;
                        WriteFile(hFile, ptr, sz, &written, nullptr);
                        CloseHandle(hFile);
                    }
                }
            }
        }
        s_loader = LoadLibraryW(dllPath.c_str());
        if (!s_loader) {
            s_loader = LoadLibraryW(L"WebView2Loader.dll");
        }
        if (s_loader) {
            s_fn = reinterpret_cast<CreateWv2EnvFn>(
                GetProcAddress(s_loader, "CreateCoreWebView2EnvironmentWithOptions"));
        }
    }
    if (!s_fn) {
        return HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND);
    }
    return s_fn(browserExecFolder, userDataFolder, opts, handler);
}
#endif

constexpr wchar_t kMainClassName[] = L"AswainMainWindow";
constexpr wchar_t kAuthClassName[] = L"AswainAuthWindow";

bool asciiEqualsIgnoreCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        const wchar_t ca = (a[i] >= L'A' && a[i] <= L'Z') ? static_cast<wchar_t>(a[i] + (L'a' - L'A')) : a[i];
        const wchar_t cb = (b[i] >= L'A' && b[i] <= L'Z') ? static_cast<wchar_t>(b[i] + (L'a' - L'A')) : b[i];
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

std::wstring_view extractHttpsHost(std::wstring_view uri) {
    constexpr std::wstring_view kPrefix = L"https://";
    if (uri.size() <= kPrefix.size() || !asciiEqualsIgnoreCase(uri.substr(0, kPrefix.size()), kPrefix)) {
        return {};
    }
    const std::wstring_view rest = uri.substr(kPrefix.size());
    const size_t end = rest.find_first_of(L"/?#");
    const std::wstring_view hostPort = (end == std::wstring_view::npos) ? rest : rest.substr(0, end);
    const size_t colon = hostPort.find(L':');
    return (colon == std::wstring_view::npos) ? hostPort : hostPort.substr(0, colon);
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

std::wstring urlDecodeParamToWide(std::wstring_view encoded) {
    auto hexVal = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'a' && c <= L'f') return 10 + (c - L'a');
        if (c >= L'A' && c <= L'F') return 10 + (c - L'A');
        return -1;
    };
    std::string bytes;
    bytes.reserve(encoded.size());
    for (size_t i = 0; i < encoded.size(); ++i) {
        const wchar_t ch = encoded[i];
        if (ch == L'%' && i + 2 < encoded.size()) {
            const int hi = hexVal(encoded[i + 1]);
            const int lo = hexVal(encoded[i + 2]);
            if (hi >= 0 && lo >= 0) {
                bytes.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        if (ch <= 0x7F) {
            bytes.push_back(static_cast<char>(ch));
        }
    }
    return utf8ToWide(bytes);
}

std::wstring extractContinueUrl(std::wstring_view uri) {
    const size_t qPos = uri.find(L'?');
    if (qPos == std::wstring_view::npos) {
        return {};
    }
    const size_t hashPos = uri.find(L'#', qPos);
    const std::wstring_view query = (hashPos == std::wstring_view::npos)
        ? uri.substr(qPos + 1)
        : uri.substr(qPos + 1, hashPos - qPos - 1);

    constexpr std::wstring_view kKey = L"continue=";
    size_t pos = 0;
    while (pos < query.size()) {
        const size_t amp = query.find(L'&', pos);
        const std::wstring_view pair = (amp == std::wstring_view::npos)
            ? query.substr(pos)
            : query.substr(pos, amp - pos);
        if (pair.size() > kKey.size() && pair.substr(0, kKey.size()) == kKey) {
            std::wstring decoded = urlDecodeParamToWide(pair.substr(kKey.size()));
            if (!extractHttpsHost(decoded).empty()) {
                return decoded;
            }
        }
        if (amp == std::wstring_view::npos) {
            break;
        }
        pos = amp + 1;
    }
    return {};
}

// Google OAuth hops through regional ccTLDs (e.g. accounts.google.ru/accounts/SetSID)
// to sync cookies. If a regional domain resets TLS/connections on the user's network,
// skip straight to the `continue=` target (or fall back to accounts.google.com).
std::wstring resolveBlockedGoogleRedirect(std::wstring_view uri, bool onlyOnFailure) {
    const std::wstring_view host = extractHttpsHost(uri);
    if (host.empty()) {
        return {};
    }

    if (asciiEqualsIgnoreCase(host, L"accounts.google.ru")) {
        std::wstring cont = extractContinueUrl(uri);
        if (!cont.empty() && !asciiEqualsIgnoreCase(extractHttpsHost(cont), L"accounts.google.ru")) {
            return cont;
        }
        constexpr std::wstring_view kPrefix = L"https://";
        const size_t restPos = kPrefix.size() + host.size();
        return L"https://accounts.google.com" + std::wstring(uri.substr(restPos));
    }

    if (onlyOnFailure && uri.find(L"/SetSID") != std::wstring_view::npos) {
        std::wstring cont = extractContinueUrl(uri);
        if (!cont.empty() && !asciiEqualsIgnoreCase(extractHttpsHost(cont), host)) {
            return cont;
        }
    }

    return {};
}

std::string wideToUtf8(std::wstring_view w) {
    if (w.empty()) {
        return {};
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

double authCookieExpiryEpoch() {
    const auto nowSec = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    return static_cast<double>(nowSec) + 182.0 * 86400.0;
}

std::string sanitizeCookieToken(std::string raw) {
    while (!raw.empty() && (raw.front() == '"' || raw.front() == ' ')) {
        raw.erase(raw.begin());
    }
    while (!raw.empty() && (raw.back() == '"' || raw.back() == ' ')) {
        raw.pop_back();
    }
    if (raw == "null" || raw == "undefined" || raw == "deleted") {
        return {};
    }
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2 < raw.size()) {
            char hex[3]{raw[i + 1], raw[i + 2], '\0'};
            char* end = nullptr;
            const long v = std::strtol(hex, &end, 16);
            if (end == hex + 2) {
                out.push_back(static_cast<char>(v));
                i += 2;
                continue;
            }
        }
        out.push_back(raw[i]);
    }
    return out;
}

struct EmbeddedAsset {
    const void* data = nullptr;
    DWORD size = 0;
};

EmbeddedAsset loadEmbeddedAsset(int resourceId) {
    HRSRC hRes = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!hRes) {
        return {};
    }
    HGLOBAL hMem = LoadResource(nullptr, hRes);
    if (!hMem) {
        return {};
    }
    return EmbeddedAsset{
        LockResource(hMem),
        SizeofResource(nullptr, hRes),
    };
}

}  // namespace

WebViewHost::WebViewHost(AppController& controller) : controller_(controller) {}

WebViewHost::~WebViewHost() {
    destroyAuthWindows();
    smtc_.shutdown();
    winIntegration_.detach();
    if (apiBridgeController_) {
        apiBridgeController_->Close();
        apiBridgeController_.Reset();
    }
    apiBridgeWebView_.Reset();
    if (mainController_) {
        mainController_->Close();
        mainController_.Reset();
    }
    mainWebView_.Reset();
    environment_.Reset();
}

bool WebViewHost::createAndShow(HINSTANCE hInstance, int nCmdShow) {
    hInstance_ = hInstance;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &WebViewHost::mainWndProc;
    wc.hInstance = hInstance_;
    wc.hIcon = LoadIconW(hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(20, 20, 22));
    wc.lpszClassName = kMainClassName;
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);

    WNDCLASSEXW authWc{};
    authWc.cbSize = sizeof(authWc);
    authWc.style = CS_HREDRAW | CS_VREDRAW;
    authWc.lpfnWndProc = &WebViewHost::authWndProc;
    authWc.hInstance = hInstance_;
    authWc.hIcon = wc.hIcon;
    authWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    authWc.hbrBackground = CreateSolidBrush(RGB(16, 16, 18));
    authWc.lpszClassName = kAuthClassName;
    RegisterClassExW(&authWc);

    const auto s = controller_.settings();
    mainHwnd_ = CreateWindowExW(
        0,
        kMainClassName,
        L"aswain",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        s.windowWidth,
        s.windowHeight,
        nullptr,
        nullptr,
        hInstance_,
        this);

    if (!mainHwnd_) {
        return false;
    }

    platform::WindowIntegration::applyFramelessWindowChrome(mainHwnd_);
    SetWindowPos(mainHwnd_, nullptr, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    const bool smtcOk = smtc_.initialize(mainHwnd_, [this](platform::MediaAction act) {
        controller_.onMediaAction(act);
    });

    winIntegration_.attachWindow(mainHwnd_, [this](platform::MediaAction act) {
        controller_.onMediaAction(act);
    });
    // Avoid duplicating media key handling if SMTC is handling system media buttons
    winIntegration_.setGlobalMediaKeysEnabled(!smtcOk && s.globalMediaKeys);
    winIntegration_.setCustomHotkeys(platform::CustomHotkeyBindings{
        s.customHotkeysEnabled, s.hkPlayPause, s.hkNext, s.hkPrev, s.hkLike, s.hkMiniMode
    });
    initTrayIcon();

    ShowWindow(mainHwnd_, nCmdShow);
    UpdateWindow(mainHwnd_);

    initMainWebView();
    return true;
}

void WebViewHost::handleWindowCommand(std::string_view cmd) {
    if (!mainHwnd_ || !IsWindow(mainHwnd_)) {
        return;
    }
    WPARAM code = 0;
    if (cmd == "winMinimize") code = 0;
    else if (cmd == "winToggleMaximize") code = 1;
    else if (cmd == "winClose") code = 2;
    else if (cmd == "winStartDrag") code = 3;
    else if (cmd == "winResizeTop") code = 4;
    else if (cmd == "toggleMiniMode") code = 5;
    else if (cmd == "exitApp") code = 6;
    else return;
    PostMessageW(mainHwnd_, WM_APP_WIN_CMD, code, 0);
}

void WebViewHost::setCustomHotkeys(const platform::CustomHotkeyBindings& bindings) {
    {
        std::scoped_lock lock(hotkeysMutex_);
        pendingCustomHotkeys_ = bindings;
    }
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_SET_HOTKEYS, 0, 0);
    }
}

void WebViewHost::copyTextToClipboard(std::string_view utf8Text) {
    if (utf8Text.empty()) {
        return;
    }
    const std::wstring wText = utf8ToWide(utf8Text);
    if (wText.empty()) {
        return;
    }
    const HWND owner = mainHwnd_ && IsWindow(mainHwnd_) ? mainHwnd_ : nullptr;
    if (!OpenClipboard(owner)) {
        return;
    }
    EmptyClipboard();
    const size_t bytes = (wText.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            memcpy(dst, wText.c_str(), bytes);
            GlobalUnlock(hMem);
            if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
                GlobalFree(hMem);
            }
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

int WebViewHost::runMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void WebViewHost::postEnvelopeToUi(std::string&& envelopeJson) {
    {
        std::scoped_lock lock(eventMutex_);
        if (pendingEvents_.size() > 512) {
            pendingEvents_.pop_front();
        }
        pendingEvents_.push_back(std::move(envelopeJson));
    }
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_FLUSH_EVENTS, 0, 0);
    }
}

void WebViewHost::openAuthModal(std::string_view url) {
    {
        std::scoped_lock lock(authResultMutex_);
        pendingAuthUrl_ = url.empty() ? "https://soundcloud.com/signin" : std::string(url);
    }
    authCheckOnly_.store(pendingAuthUrl_.find("/signin") == std::string::npos);
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_OPEN_AUTH, 0, 0);
    }
}

void WebViewHost::clearSoundCloudCookies() {
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_CLEAR_COOKIES, 0, 0);
    }
}

void WebViewHost::updateAuthCookies(std::string_view token, std::string_view refreshToken) {
    if (token.empty() && refreshToken.empty()) {
        return;
    }
    {
        std::scoped_lock lock(pendingCookieMutex_);
        if (!token.empty()) {
            pendingCookieToken_ = std::string(token);
        }
        if (!refreshToken.empty()) {
            pendingCookieRefreshToken_ = std::string(refreshToken);
        }
    }
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_UPDATE_COOKIES, 0, 0);
    }
}

void WebViewHost::setGlobalMediaKeysEnabled(bool enabled) {
    if (!smtc_.isActive()) {
        winIntegration_.setGlobalMediaKeysEnabled(enabled);
    }
}

void WebViewHost::updateSmtcTrack(const SmtcTrackInfo& info) {
    {
        std::scoped_lock lock(smtcMutex_);
        pendingSmtcTrack_ = info;
    }
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_SMTC_TRACK, 0, 0);
    }
}

void WebViewHost::updateSmtcState(bool playing, bool paused, double posSec, double durSec) {
    {
        std::scoped_lock lock(smtcMutex_);
        pendingSmtcPlaying_ = playing;
        pendingSmtcPaused_ = paused;
        pendingSmtcPos_ = posSec;
        pendingSmtcDur_ = durSec;
    }
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_SMTC_STATE, 0, 0);
    }
}

void WebViewHost::performBrowserApiRequest(
    const std::string& url,
    const std::string& method,
    const std::string& oauthToken,
    const std::string& body,
    BrowserApiDoneFn done) {
    PendingApiReq req;
    req.id = nextApiReqId_.fetch_add(1);
    req.url = url;
    req.method = method;
    req.oauthToken = oauthToken;
    req.body = body;
    req.done = std::move(done);
    {
        std::scoped_lock lock(apiMutex_);
        apiQueue_.push_back(std::move(req));
    }
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_API_FETCH, 0, 0);
    }
}

LRESULT CALLBACK WebViewHost::mainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WebViewHost* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<WebViewHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<WebViewHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handleMainMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK WebViewHost::authWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WebViewHost* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<WebViewHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<WebViewHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->handleAuthMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT WebViewHost::handleMainMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    static const UINT kMsgActivateExisting = RegisterWindowMessageW(L"AswainActivateExistingWindow_v1");
    if (msg == kMsgActivateExisting) {
        ShowWindow(hwnd, SW_SHOW);
        if (IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        const HWND fg = GetForegroundWindow();
        const DWORD curTid = GetCurrentThreadId();
        const DWORD fgTid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        if (fgTid != 0 && fgTid != curTid) {
            AttachThreadInput(fgTid, curTid, TRUE);
        }
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        if (fgTid != 0 && fgTid != curTid) {
            AttachThreadInput(fgTid, curTid, FALSE);
        }
        resizeMainWebView();
        syncMainWindowVisibility(true);
        return 0;
    }
    if (winIntegration_.handleWindowMessage(msg, wParam, lParam)) {
        return 0;
    }

    switch (msg) {
        case WM_NCCALCSIZE: {
            if (wParam == TRUE) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                if (IsZoomed(hwnd)) {
                    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                    MONITORINFO mi{sizeof(mi)};
                    if (GetMonitorInfoW(mon, &mi)) {
                        params->rgrc[0] = mi.rcWork;
                    }
                } else {
                    const UINT dpi = GetDpiForWindow(hwnd);
                    const int borderX = GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    const int borderY = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    params->rgrc[0].left += borderX;
                    params->rgrc[0].right -= borderX;
                    params->rgrc[0].bottom -= borderY;
                }
                return 0;
            }
            break;
        }

        case WM_NCACTIVATE:
            if (!IsIconic(hwnd)) {
                return TRUE;
            }
            break;

        case WM_SIZE:
            resizeMainWebView();
            if (wParam == SIZE_MINIMIZED) {
                syncMainWindowVisibility(false);
            } else {
                syncMainWindowVisibility(IsWindowVisible(hwnd) != FALSE);
                controller_.onWindowMaximizedChanged(wParam == SIZE_MAXIMIZED || IsZoomed(hwnd) != FALSE);
            }
            return 0;

        case WM_APP_WIN_CMD:
            switch (wParam) {
                case 0: ShowWindow(hwnd, SW_MINIMIZE); break;
                case 1: ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); break;
                case 2: PostMessageW(hwnd, WM_CLOSE, 0, 0); break;
                case 3:
                    ReleaseCapture();
                    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                    break;
                case 4:
                    ReleaseCapture();
                    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTTOP, 0);
                    break;
                case 5:
                    toggleMiniMode();
                    break;
                case 6:
                    forceExit_ = true;
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    break;
                default: break;
            }
            return 0;

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (isMiniMode_) {
                mmi->ptMinTrackSize.x = 380;
                mmi->ptMinTrackSize.y = 128;
                mmi->ptMaxTrackSize.x = 680;
                mmi->ptMaxTrackSize.y = 220;
            } else {
                mmi->ptMinTrackSize.x = 920;
                mmi->ptMinTrackSize.y = 620;
            }
            return 0;
        }

        case WM_APP_SET_HOTKEYS: {
            platform::CustomHotkeyBindings b;
            {
                std::scoped_lock lock(hotkeysMutex_);
                b = pendingCustomHotkeys_;
            }
            winIntegration_.setCustomHotkeys(b);
            return 0;
        }

        case WM_APP_TRAY_ICON: {
            const UINT evt = LOWORD(lParam);
            if (evt == WM_LBUTTONUP || evt == WM_LBUTTONDBLCLK) {
                toggleWindowVisibilityFromTray();
            } else if (evt == WM_RBUTTONUP || evt == WM_CONTEXTMENU) {
                showTrayContextMenu();
            }
            return 0;
        }

        case WM_COMMAND: {
            switch (LOWORD(wParam)) {
                case kTrayCmdToggleShow:
                    toggleWindowVisibilityFromTray();
                    return 0;
                case kTrayCmdPlayPause:
                    controller_.onMediaAction(platform::MediaAction::PlayPause);
                    return 0;
                case kTrayCmdNext:
                    controller_.onMediaAction(platform::MediaAction::Next);
                    return 0;
                case kTrayCmdPrev:
                    controller_.onMediaAction(platform::MediaAction::Previous);
                    return 0;
                case kTrayCmdMini:
                    if (!IsWindowVisible(hwnd)) {
                        ShowWindow(hwnd, SW_SHOW);
                    }
                    toggleMiniMode();
                    return 0;
                case kTrayCmdExit:
                    forceExit_ = true;
                    DestroyWindow(hwnd);
                    return 0;
                default:
                    break;
            }
            break;
        }

        case WM_XBUTTONDOWN: {
            const WORD xb = GET_XBUTTON_WPARAM(wParam);
            if (xb == XBUTTON1) {
                controller_.onNavAction("back");
                return TRUE;
            }
            if (xb == XBUTTON2) {
                controller_.onNavAction("forward");
                return TRUE;
            }
            break;
        }

        case WM_APPCOMMAND: {
            const int cmd = GET_APPCOMMAND_LPARAM(lParam);
            if (cmd == APPCOMMAND_BROWSER_BACKWARD) {
                controller_.onNavAction("back");
                return TRUE;
            }
            if (cmd == APPCOMMAND_BROWSER_FORWARD) {
                controller_.onNavAction("forward");
                return TRUE;
            }
            break;
        }

        case WM_APP_FLUSH_EVENTS:
            flushPendingEvents();
            return 0;

        case WM_APP_SMTC_TRACK: {
            SmtcTrackInfo info;
            {
                std::scoped_lock lock(smtcMutex_);
                info = pendingSmtcTrack_;
            }
            smtc_.updateMetadata(info.title, info.artist, info.artworkUrl);
            std::wstring tip = L"aswain";
            if (!info.title.empty()) {
                tip = utf8ToWide(info.title);
                if (!info.artist.empty()) {
                    tip += L" — " + utf8ToWide(info.artist);
                }
            }
            updateTrayTooltip(tip);
            return 0;
        }

        case WM_APP_SMTC_STATE: {
            bool playing = false;
            bool paused = false;
            double pos = 0.0;
            double dur = 0.0;
            {
                std::scoped_lock lock(smtcMutex_);
                playing = pendingSmtcPlaying_;
                paused = pendingSmtcPaused_;
                pos = pendingSmtcPos_;
                dur = pendingSmtcDur_;
            }
            smtc_.updatePlaybackStatus(playing, paused);
            if (dur > 0.0) {
                smtc_.updateTimeline(pos, dur);
            }
            return 0;
        }

        case WM_APP_API_FETCH:
            if (!apiBridgeReady_) {
                initApiBridgeWebView();
            } else {
                dispatchPendingApiRequests();
            }
            return 0;

        case WM_TIMER:
            if (wParam == kBridgeReadyTimerId) {
                KillTimer(hwnd, kBridgeReadyTimerId);
                apiBridgeReady_ = true;
                dispatchPendingApiRequests();
                return 0;
            }
            break;

        case WM_APP_OPEN_AUTH:
            if (!authHwnd_) {
                authCompleted_.store(false);
                authClosing_.store(false);
                authSawChallenge_ = false;
                authVerifyDone_ = false;
                authRedirectCount_ = 0;
                {
                    std::scoped_lock lock(authResultMutex_);
                    pendingAuthToken_.clear();
                    pendingAuthRefreshToken_.clear();
                    pendingRedirectUrl_.clear();
                }

                RECT rc{};
                GetWindowRect(mainHwnd_, &rc);

                RECT workArea{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
                HMONITOR mon = MonitorFromWindow(mainHwnd_, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (mon && GetMonitorInfoW(mon, &mi)) {
                    workArea = mi.rcWork;
                }

                const int workW = std::max(520, static_cast<int>(workArea.right - workArea.left));
                const int workH = std::max(520, static_cast<int>(workArea.bottom - workArea.top));
                const int w = std::min(1040, std::max(520, workW - 48));
                const int h = std::min(760, std::max(520, workH - 48));
                int x = rc.left + (rc.right - rc.left - w) / 2;
                int y = rc.top + (rc.bottom - rc.top - h) / 2;
                const int minX = static_cast<int>(workArea.left);
                const int minY = static_cast<int>(workArea.top);
                const int maxX = std::max(minX, static_cast<int>(workArea.right) - w);
                const int maxY = std::max(minY, static_cast<int>(workArea.bottom) - h);
                x = std::clamp(x, minX, maxX);
                y = std::clamp(y, minY, maxY);

                authHwnd_ = CreateWindowExW(
                    0,
                    kAuthClassName,
                    authCheckOnly_.load() ? L"Проверка SoundCloud — aswain" : L"Вход в SoundCloud — aswain",
                    WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                    x, y, w, h,
                    mainHwnd_,
                    nullptr,
                    hInstance_,
                    this);
                if (authHwnd_) {
                    platform::WindowIntegration::applyDarkTitleBar(authHwnd_);
                    if (environment_) {
                        initAuthWebView();
                    }
                } else {
                    controller_.onAuthCancelled();
                }
            } else {
                if (IsIconic(authHwnd_)) {
                    ShowWindow(authHwnd_, SW_RESTORE);
                }
                SetForegroundWindow(authHwnd_);
            }
            return 0;

        case WM_APP_COMPLETE_AUTH:
            completeAuthOnMainLoop();
            return 0;

        case WM_APP_UPDATE_COOKIES:
            applyPendingAuthCookies();
            return 0;

        case WM_APP_CLEAR_COOKIES:
            if (mainWebView_) {
                ComPtr<ICoreWebView2_2> wv2;
                if (SUCCEEDED(mainWebView_.As(&wv2)) && wv2) {
                    ComPtr<ICoreWebView2CookieManager> cookieMgr;
                    if (SUCCEEDED(wv2->get_CookieManager(&cookieMgr)) && cookieMgr) {
                        for (const wchar_t* uri : {
                                 L"https://soundcloud.com",
                                 L"https://secure.soundcloud.com",
                                 L"https://api-v2.soundcloud.com"}) {
                            cookieMgr->DeleteCookies(L"oauth_token", uri);
                            cookieMgr->GetCookies(
                                uri,
                                Callback<ICoreWebView2GetCookiesCompletedHandler>(
                                    [cookieMgr](HRESULT hr, ICoreWebView2CookieList* list) -> HRESULT {
                                        if (SUCCEEDED(hr) && list) {
                                            UINT count = 0;
                                            list->get_Count(&count);
                                            for (UINT i = 0; i < count; ++i) {
                                                ComPtr<ICoreWebView2Cookie> cookie;
                                                if (SUCCEEDED(list->GetValueAtIndex(i, &cookie)) && cookie) {
                                                    cookieMgr->DeleteCookie(cookie.Get());
                                                }
                                            }
                                        }
                                        return S_OK;
                                    })
                                    .Get());
                        }
                    }
                }
            }
            return 0;

        case WM_CLOSE: {
            if (!isMiniMode_) {
                RECT rc{};
                if (GetWindowRect(hwnd, &rc)) {
                    controller_.saveWindowSize(rc.right - rc.left, rc.bottom - rc.top);
                }
            }
            if (!forceExit_ && controller_.settings().minimizeToTray) {
                syncMainWindowVisibility(false);
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        }

        case WM_QUERYENDSESSION:
            forceExit_ = true;
            return TRUE;

        case WM_DESTROY:
            removeTrayIcon();
            destroyAuthWindows();
            smtc_.shutdown();
            winIntegration_.detach();
            if (apiBridgeController_) {
                apiBridgeController_->Close();
                apiBridgeController_.Reset();
            }
            apiBridgeWebView_.Reset();
            if (mainController_) {
                mainController_->Close();
                mainController_.Reset();
            }
            mainWebView_.Reset();
            environment_.Reset();
            PostQuitMessage(0);
            return 0;

        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT WebViewHost::handleAuthMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_SIZE:
            resizeAuthWebView();
            return 0;

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = 520;
            mmi->ptMinTrackSize.y = 600;
            return 0;
        }

        case WM_TIMER:
            if (wParam == kAuthPollTimerId && !authCompleted_.load() && !authClosing_.load()) {
                checkAuthCookies();
            }
            return 0;

        case WM_APP_CLOSE_POPUP:
            closeOAuthPopup();
            if (!authCompleted_.load() && !authClosing_.load()) {
                if (authController_) {
                    authController_->put_IsVisible(TRUE);
                    resizeAuthWebView();
                }
                checkAuthCookies();
            }
            return 0;

        case WM_APP_AUTH_REDIRECT: {
            std::wstring targetUrl;
            {
                std::scoped_lock lock(authResultMutex_);
                targetUrl = std::move(pendingRedirectUrl_);
                pendingRedirectUrl_.clear();
            }
            if (!targetUrl.empty() && !authCompleted_.load() && !authClosing_.load() && authRedirectCount_ < 8) {
                ++authRedirectCount_;
                const bool fromPopup = (wParam != 0);
                ICoreWebView2* target = (fromPopup && popupWebView_) ? popupWebView_.Get() : authWebView_.Get();
                if (target) {
                    target->Navigate(targetUrl.c_str());
                }
            }
            return 0;
        }

        case WM_CLOSE: {
            const bool completed = authCompleted_.load();
            const bool checkOnly = authCheckOnly_.load();
            const bool verifyDone = authVerifyDone_;
            destroyAuthWindows();
            if (checkOnly) {
                if (!verifyDone) {
                    controller_.onVerifyLikeCancelled();
                }
                // Refresh warm bridge cookies without tearing down controller
                if (apiBridgeWebView_ && apiBridgeInitStarted_) {
                    apiBridgeReady_ = false;
                    apiBridgeWebView_->ExecuteScript(L"localStorage.removeItem('ddSession_datadome');", nullptr);
                    apiBridgeWebView_->Reload();
                }
            } else if (!completed) {
                controller_.onAuthCancelled();
            }
            return 0;
        }

        case WM_DESTROY:
            KillTimer(hwnd, kAuthPollTimerId);
            closeOAuthPopup();
            if (authWebView_) {
                if (authNavStartToken_.value != 0) {
                    authWebView_->remove_NavigationStarting(authNavStartToken_);
                    authNavStartToken_.value = 0;
                }
                if (authNavToken_.value != 0) {
                    authWebView_->remove_NavigationCompleted(authNavToken_);
                    authNavToken_.value = 0;
                }
                if (authNewWinToken_.value != 0) {
                    authWebView_->remove_NewWindowRequested(authNewWinToken_);
                    authNewWinToken_.value = 0;
                }
                if (authMsgToken_.value != 0) {
                    authWebView_->remove_WebMessageReceived(authMsgToken_);
                    authMsgToken_.value = 0;
                }
            }
            if (authController_) {
                authController_->Close();
                authController_.Reset();
            }
            authWebView_.Reset();
            authHwnd_ = nullptr;
            return 0;

        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void WebViewHost::initMainWebView(bool fallbackIsoDir) {
    std::wstring dataDir = controller_.paths().webViewDataDir.wstring();
    if (!fallbackIsoDir) {
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator(controller_.paths().rootDir, ec)) {
            const auto name = entry.path().filename().wstring();
            if (name.rfind(L"webview2_inst_", 0) == 0) {
                std::filesystem::remove_all(entry.path(), ec);  // silently skips any locked active fallback
            }
        }
    } else {
        dataDir += L"_inst_" + std::to_wstring(GetCurrentProcessId());
        std::error_code ec;
        std::filesystem::create_directories(dataDir, ec);
    }
    ComPtr<ICoreWebView2EnvironmentOptions> envOptions;
    if (controller_.bypassProxy().isRunning()) {
#if defined(_MSC_VER)
        auto opts = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
#else
        struct CompatEnvOptions final : ICoreWebView2EnvironmentOptions {
            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
                if (!ppv) return E_POINTER;
                if (riid == __uuidof(IUnknown) || riid == __uuidof(ICoreWebView2EnvironmentOptions)) {
                    *ppv = static_cast<ICoreWebView2EnvironmentOptions*>(this);
                    AddRef();
                    return S_OK;
                }
                *ppv = nullptr;
                return E_NOINTERFACE;
            }
            ULONG STDMETHODCALLTYPE AddRef() override { return ref_.fetch_add(1, std::memory_order_relaxed) + 1; }
            ULONG STDMETHODCALLTYPE Release() override {
                const ULONG n = ref_.fetch_sub(1, std::memory_order_acq_rel) - 1;
                if (n == 0) delete this;
                return n;
            }
            static LPWSTR dupCoStr(const std::wstring& s) {
                const size_t bytes = (s.size() + 1) * sizeof(wchar_t);
                auto* out = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
                if (out) std::memcpy(out, s.c_str(), bytes);
                return out;
            }
            HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* value) override {
                if (!value) return E_POINTER;
                *value = dupCoStr(additionalArgs_);
                return *value ? S_OK : E_OUTOFMEMORY;
            }
            HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR value) override {
                additionalArgs_ = value ? value : L"";
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* value) override {
                if (!value) return E_POINTER;
                *value = dupCoStr(language_);
                return *value ? S_OK : E_OUTOFMEMORY;
            }
            HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR value) override {
                language_ = value ? value : L"";
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* value) override {
                if (!value) return E_POINTER;
                *value = dupCoStr(targetVersion_);
                return *value ? S_OK : E_OUTOFMEMORY;
            }
            HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR value) override {
                targetVersion_ = value ? value : L"";
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* allow) override {
                if (!allow) return E_POINTER;
                *allow = allowSso_;
                return S_OK;
            }
            HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL allow) override {
                allowSso_ = allow;
                return S_OK;
            }
            std::atomic<ULONG> ref_{1};
            std::wstring additionalArgs_;
            std::wstring language_;
            std::wstring targetVersion_{L"158.0.4370.26"};
            BOOL allowSso_{FALSE};
        };
        ComPtr<ICoreWebView2EnvironmentOptions> opts;
        opts.Attach(new CompatEnvOptions());
#endif
        std::wstring args =
            L"--proxy-server=http://127.0.0.1:" +
            std::to_wstring(controller_.bypassProxy().port()) +
            L" --proxy-bypass-list=app.aswain.local;localhost;127.0.0.1";
        if (const wchar_t* extra = _wgetenv(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS"); extra && *extra) {
            args.push_back(L' ');
            args.append(extra);
        }
        opts->put_AdditionalBrowserArguments(args.c_str());
        envOptions = opts;
    }

    auto createCompletedHandler = Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, fallbackIsoDir](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(hr) || !env || !mainHwnd_ || !IsWindow(mainHwnd_)) {
                    if (!fallbackIsoDir && mainHwnd_ && IsWindow(mainHwnd_)) {
                        initMainWebView(true);
                        return S_OK;
                    }
                    if (mainHwnd_ && IsWindow(mainHwnd_)) {
                        MessageBoxW(
                            mainHwnd_,
                            L"Не удалось инициализировать WebView2 Runtime.",
                            L"aswain",
                            MB_ICONERROR | MB_OK);
                    }
                    return hr;
                }
                environment_ = env;
                environment_->CreateCoreWebView2Controller(
                    mainHwnd_,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [this, fallbackIsoDir](HRESULT cHr, ICoreWebView2Controller* ctrl) -> HRESULT {
                            if (FAILED(cHr) || !ctrl || !mainHwnd_ || !IsWindow(mainHwnd_)) {
                                if (ctrl) ctrl->Close();
                                if (!fallbackIsoDir && mainHwnd_ && IsWindow(mainHwnd_)) {
                                    environment_.Reset();
                                    initMainWebView(true);
                                    return S_OK;
                                }
                                return cHr;
                            }
                            mainController_ = ctrl;
                            mainController_->get_CoreWebView2(&mainWebView_);

                            ComPtr<ICoreWebView2Controller2> ctrl2;
                            if (SUCCEEDED(mainController_.As(&ctrl2)) && ctrl2) {
                                ctrl2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{255, 19, 19, 21});
                            }

                            if (mainWebView_) {
                                ComPtr<ICoreWebView2Settings> settings;
                                if (SUCCEEDED(mainWebView_->get_Settings(&settings)) && settings) {
                                    settings->put_IsStatusBarEnabled(FALSE);
                                    settings->put_AreDefaultContextMenusEnabled(FALSE);
                                    settings->put_IsZoomControlEnabled(FALSE);
#ifdef NDEBUG
                                    settings->put_AreDevToolsEnabled(FALSE);
#endif
                                }

                                mainWebView_->AddWebResourceRequestedFilter(
                                    L"https://app.aswain.local/*",
                                    COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);

                                EventRegistrationToken reqToken{};
                                mainWebView_->add_WebResourceRequested(
                                    Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                                        [this](ICoreWebView2* /*sender*/, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                                            ComPtr<ICoreWebView2WebResourceRequest> req;
                                            args->get_Request(&req);
                                            LPWSTR rawUri = nullptr;
                                            req->get_Uri(&rawUri);
                                            std::wstring uri = rawUri ? rawUri : L"";
                                            if (rawUri) CoTaskMemFree(rawUri);

                                            int resId = IDR_UI_INDEX_HTML;
                                            std::wstring headers = L"Content-Type: text/html; charset=utf-8\r\nCache-Control: no-store";
                                            if (uri.find(L"/styles.css") != std::wstring::npos) {
                                                resId = IDR_UI_STYLES_CSS;
                                                headers = L"Content-Type: text/css; charset=utf-8\r\nCache-Control: no-store";
                                            } else if (uri.find(L"/app.js") != std::wstring::npos) {
                                                resId = IDR_UI_APP_JS;
                                                headers = L"Content-Type: application/javascript; charset=utf-8\r\nCache-Control: no-store";
                                            }

                                            const EmbeddedAsset asset = loadEmbeddedAsset(resId);
                                            if (asset.data && asset.size > 0 && environment_) {
                                                ComPtr<IStream> stream;
                                                stream.Attach(SHCreateMemStream(
                                                    static_cast<const BYTE*>(asset.data),
                                                    asset.size));
                                                ComPtr<ICoreWebView2WebResourceResponse> resp;
                                                if (SUCCEEDED(environment_->CreateWebResourceResponse(
                                                        stream.Get(), 200, L"OK", headers.c_str(), &resp))) {
                                                    args->put_Response(resp.Get());
                                                }
                                            }
                                            return S_OK;
                                        })
                                        .Get(),
                                    &reqToken);

                                EventRegistrationToken msgToken{};
                                mainWebView_->add_WebMessageReceived(
                                    Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                        [this](ICoreWebView2* /*sender*/, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                            LPWSTR rawJson = nullptr;
                                            if (SUCCEEDED(args->get_WebMessageAsJson(&rawJson)) && rawJson) {
                                                controller_.handleWebMessage(wideToUtf8(rawJson));
                                                CoTaskMemFree(rawJson);
                                            }
                                            return S_OK;
                                        })
                                        .Get(),
                                    &msgToken);

                                EventRegistrationToken navToken{};
                                mainWebView_->add_NavigationCompleted(
                                    Callback<ICoreWebView2NavigationCompletedEventHandler>(
                                        [this](ICoreWebView2* /*sender*/, ICoreWebView2NavigationCompletedEventArgs* /*args*/) -> HRESULT {
                                            mainReady_ = true;
                                            flushPendingEvents();
                                            if (mainHwnd_ && IsWindow(mainHwnd_)) {
                                                controller_.onWindowMaximizedChanged(IsZoomed(mainHwnd_) != FALSE);
                                            }
                                            return S_OK;
                                        })
                                        .Get(),
                                    &navToken);

                                resizeMainWebView();
                                mainWebView_->Navigate(L"https://app.aswain.local/index.html");
                                readProfileAuthCookies();
                                if (authHwnd_ && IsWindow(authHwnd_) && !authWebView_) {
                                    initAuthWebView();
                                }
                                // The hidden SoundCloud API bridge is created on demand by
                                // performBrowserApiRequest(), so people who only listen never pay
                                // for a second full SoundCloud renderer process.
                            }
                            return S_OK;
                        })
                        .Get());
                return S_OK;
            });

#if defined(_MSC_VER)
    CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        dataDir.c_str(),
        envOptions.Get(),
        createCompletedHandler.Get());
#else
    createWebView2EnvironmentEmbedded(
        hInstance_,
        controller_.paths().rootDir,
        nullptr,
        dataDir.c_str(),
        envOptions.Get(),
        createCompletedHandler.Get());
#endif
}

void WebViewHost::initApiBridgeWebView() {
    if (apiBridgeInitStarted_ || !environment_ || !mainHwnd_ || !IsWindow(mainHwnd_)) {
        return;
    }
    apiBridgeInitStarted_ = true;
    environment_->CreateCoreWebView2Controller(
        mainHwnd_,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this](HRESULT hr, ICoreWebView2Controller* ctrl) -> HRESULT {
                if (FAILED(hr) || !ctrl || !mainHwnd_ || !IsWindow(mainHwnd_)) {
                    if (ctrl) ctrl->Close();
                    apiBridgeInitStarted_ = false;
                    return S_OK;
                }
                apiBridgeController_ = ctrl;
                apiBridgeController_->put_IsVisible(FALSE);
                RECT bridgeBounds{0, 0, 1280, 800};
                if (mainHwnd_ && GetClientRect(mainHwnd_, &bridgeBounds) &&
                    (bridgeBounds.right - bridgeBounds.left) >= 640 &&
                    (bridgeBounds.bottom - bridgeBounds.top) >= 480) {
                    apiBridgeController_->put_Bounds(bridgeBounds);
                } else {
                    apiBridgeController_->put_Bounds(RECT{0, 0, 1280, 800});
                }
                apiBridgeController_->get_CoreWebView2(&apiBridgeWebView_);

                if (apiBridgeWebView_) {
#ifdef __ICoreWebView2_8_INTERFACE_DEFINED__
                    ComPtr<ICoreWebView2_8> wv8;
                    if (SUCCEEDED(apiBridgeWebView_.As(&wv8)) && wv8) {
                        wv8->put_IsMuted(TRUE);
                    }
#endif
                    ComPtr<ICoreWebView2Settings> bridgeSettings;
                    if (SUCCEEDED(apiBridgeWebView_->get_Settings(&bridgeSettings)) && bridgeSettings) {
                        bridgeSettings->put_IsStatusBarEnabled(FALSE);
                        bridgeSettings->put_AreDefaultContextMenusEnabled(FALSE);
                        bridgeSettings->put_AreDefaultScriptDialogsEnabled(FALSE);
                    }

                    // The bridge only exists for DataDome-protected JSON writes. Skip images,
                    // audio/video and web fonts on the hidden SoundCloud page: they are never
                    // shown, but would otherwise add hundreds of MB to the renderer/GPU.
                    {
                        apiBridgeWebView_->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_IMAGE);
                        apiBridgeWebView_->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_MEDIA);
                        apiBridgeWebView_->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_FONT);
                        EventRegistrationToken resTok{};
                        apiBridgeWebView_->add_WebResourceRequested(
                            Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                                [this](ICoreWebView2* /*sender*/, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                                    if (!args || !environment_) return S_OK;
                                    COREWEBVIEW2_WEB_RESOURCE_CONTEXT ctx = COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL;
                                    if (FAILED(args->get_ResourceContext(&ctx))) return S_OK;
                                    if (ctx == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_IMAGE ||
                                        ctx == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_MEDIA ||
                                        ctx == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_FONT) {
                                        ComPtr<ICoreWebView2WebResourceResponse> emptyResp;
                                        if (SUCCEEDED(environment_->CreateWebResourceResponse(
                                                nullptr, 204, L"No Content", L"", &emptyResp)) && emptyResp) {
                                            args->put_Response(emptyResp.Get());
                                        }
                                    }
                                    return S_OK;
                                })
                                .Get(),
                            &resTok);
                    }

                    // Ensure oauth cookies exist if user signed in by token, without overwriting existing session cookies
                    const std::string tok = controller_.currentOAuthToken();
                    const std::string refreshTok = controller_.currentRefreshToken();
                    if (!tok.empty() || !refreshTok.empty()) {
                        ComPtr<ICoreWebView2_2> wv2;
                        if (SUCCEEDED(apiBridgeWebView_.As(&wv2)) && wv2) {
                            ComPtr<ICoreWebView2CookieManager> cookieMgr;
                            if (SUCCEEDED(wv2->get_CookieManager(&cookieMgr)) && cookieMgr) {
                                cookieMgr->GetCookies(
                                    L"https://soundcloud.com",
                                    Callback<ICoreWebView2GetCookiesCompletedHandler>(
                                        [cookieMgr, wTok = utf8ToWide(tok), wRefresh = utf8ToWide(refreshTok)](HRESULT hrC, ICoreWebView2CookieList* list) -> HRESULT {
                                            if (FAILED(hrC) || !list) return S_OK;
                                            bool foundToken = false;
                                            bool foundRefresh = false;
                                            UINT cnt = 0;
                                            list->get_Count(&cnt);
                                            for (UINT i = 0; i < cnt; ++i) {
                                                ComPtr<ICoreWebView2Cookie> ck;
                                                if (SUCCEEDED(list->GetValueAtIndex(i, &ck)) && ck) {
                                                    LPWSTR nm = nullptr;
                                                    ck->get_Name(&nm);
                                                    if (nm) {
                                                        if (wcscmp(nm, L"oauth_token") == 0) foundToken = true;
                                                        else if (wcscmp(nm, L"oauth_refresh_token") == 0) foundRefresh = true;
                                                        CoTaskMemFree(nm);
                                                    }
                                                }
                                            }
                                            auto addIfMissing = [&](bool found, const wchar_t* name, const std::wstring& value) {
                                                if (found || value.empty()) return;
                                                ComPtr<ICoreWebView2Cookie> cookie;
                                                if (SUCCEEDED(cookieMgr->CreateCookie(name, value.c_str(), L".soundcloud.com", L"/", &cookie)) && cookie) {
                                                    cookie->put_IsSecure(TRUE);
                                                    cookie->put_IsHttpOnly(TRUE);
                                                    cookie->put_Expires(authCookieExpiryEpoch());
                                                    cookieMgr->AddOrUpdateCookie(cookie.Get());
                                                }
                                            };
                                            addIfMissing(foundToken, L"oauth_token", wTok);
                                            addIfMissing(foundRefresh, L"oauth_refresh_token", wRefresh);
                                            return S_OK;
                                        })
                                        .Get());
                            }
                        }
                    }

                    EventRegistrationToken msgTok{};
                    apiBridgeWebView_->add_WebMessageReceived(
                        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                            [this](ICoreWebView2* /*sender*/, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                LPWSTR rawJson = nullptr;
                                if (SUCCEEDED(args->get_WebMessageAsJson(&rawJson)) && rawJson) {
                                    const std::string s = wideToUtf8(rawJson);
                                    CoTaskMemFree(rawJson);
                                    try {
                                        const auto j = nlohmann::json::parse(s);
                                        const uint64_t reqId = j.value("id", uint64_t{0});
                                        const int status = j.value("status", 0);
                                        const std::string err = j.value("error", "");
                                        const std::string chUrl = j.value("challengeUrl", "");
                                        const std::string respBody = j.value("body", "");
                                        BrowserApiDoneFn cb;
                                        {
                                            std::scoped_lock lock(apiMutex_);
                                            auto it = apiInFlight_.find(reqId);
                                            if (it != apiInFlight_.end()) {
                                                cb = std::move(it->second);
                                                apiInFlight_.erase(it);
                                            }
                                        }
                                        if (cb) cb(status, err, chUrl, respBody);
                                    } catch (...) {
                                    }
                                }
                                return S_OK;
                            })
                            .Get(),
                        &msgTok);

                    EventRegistrationToken navTok{};
                    apiBridgeWebView_->add_NavigationCompleted(
                        Callback<ICoreWebView2NavigationCompletedEventHandler>(
                            [this](ICoreWebView2* /*sender*/, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                                BOOL ok = FALSE;
                                if (args) {
                                    args->get_IsSuccess(&ok);
                                }
                                if (!ok) {
                                    apiBridgeReady_ = false;
                                    apiBridgeInitStarted_ = false;
                                    std::deque<PendingApiReq> failed;
                                    {
                                        std::scoped_lock lock(apiMutex_);
                                        failed.swap(apiQueue_);
                                    }
                                    for (auto& r : failed) {
                                        if (r.done) r.done(0, "SoundCloud bridge load failed", "", "");
                                    }
                                    return S_OK;
                                }
                                apiBridgeReady_ = true;
                                dispatchPendingApiRequests();
                                return S_OK;
                            })
                            .Get(),
                        &navTok);

                    // Load SoundCloud discover so dwt.soundcloud.com/tags.js initializes full browser session cleanly
                    apiBridgeWebView_->Navigate(L"https://soundcloud.com/discover");
                }
                return S_OK;
            })
            .Get());
}

void WebViewHost::dispatchPendingApiRequests() {
    if (!apiBridgeReady_ || !apiBridgeWebView_) {
        return;
    }
    std::deque<PendingApiReq> batch;
    {
        std::scoped_lock lock(apiMutex_);
        batch.swap(apiQueue_);
        for (auto& r : batch) {
            apiInFlight_[r.id] = std::move(r.done);
        }
    }
    for (const auto& r : batch) {
        const nlohmann::json reqJson{
            {"id", r.id},
            {"url", r.url},
            {"method", r.method},
            {"token", r.oauthToken},
            {"body", r.body},
        };
        const std::string js =
            "(async()=>{const req=" + core::safeJsonDump(reqJson) + ";"
            "for(let i=0;i<35;i++){"
            "  const dwtDone=Boolean(window.ddSbh)||performance.getEntriesByType('resource').some(e=>e.name.includes('dwt.soundcloud.com')&&e.responseEnd>0);"
            "  if(dwtDone&&localStorage.getItem('ddSession_datadome'))break;"
            "  await new Promise(res=>setTimeout(res,100));"
            "}"
            "let url=req.url;"
            "if(!url.includes('app_version=')&&window.__sc_version){url+=(url.includes('?')?'&':'?')+'app_version='+encodeURIComponent(window.__sc_version);}"
            "try{const res=await new Promise((resolve)=>{"
            "const x=new XMLHttpRequest();"
            "x.open(req.method,url,true);"
            "x.withCredentials=true;"
            "x.setRequestHeader('Accept','application/json, text/javascript, */*; q=0.01');"
            "x.setRequestHeader('Authorization','OAuth '+req.token);"
            "if(req.body){x.setRequestHeader('Content-Type','application/json');}"
            "x.addEventListener('load',()=>resolve({status:x.status,text:x.responseText||''}));"
            "x.addEventListener('error',()=>resolve({status:0,text:'Network error'}));"
            "x.addEventListener('abort',()=>resolve({status:403,text:'{\"url\":\"\"}'}));"
            "x.send(req.body||null);"
            "});"
            "let ch='';if(res.status===403){try{const j=JSON.parse(res.text);if(j&&j.url)ch=j.url;}catch{}}"
            "window.chrome.webview.postMessage({id:req.id,status:res.status,error:(res.status>=200&&res.status<300)?'':('HTTP '+res.status),challengeUrl:ch,body:res.text});"
            "}catch(e){window.chrome.webview.postMessage({id:req.id,status:0,error:String(e),challengeUrl:'',body:''});}})();";
        apiBridgeWebView_->ExecuteScript(utf8ToWide(js).c_str(), nullptr);
    }
}

void WebViewHost::initAuthWebView() {
    if (!environment_ || !authHwnd_ || !IsWindow(authHwnd_)) {
        return;
    }
    environment_->CreateCoreWebView2Controller(
        authHwnd_,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this](HRESULT hr, ICoreWebView2Controller* ctrl) -> HRESULT {
                if (FAILED(hr) || !ctrl) {
                    return hr;
                }
                if (!authHwnd_ || !IsWindow(authHwnd_) || authClosing_.load()) {
                    ctrl->Close();
                    return S_OK;
                }
                authController_ = ctrl;
                authController_->get_CoreWebView2(&authWebView_);

                ComPtr<ICoreWebView2Controller2> ctrl2;
                if (SUCCEEDED(authController_.As(&ctrl2)) && ctrl2) {
                    ctrl2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{255, 12, 12, 14});
                }

                if (authWebView_) {
#ifdef __ICoreWebView2_8_INTERFACE_DEFINED__
                    ComPtr<ICoreWebView2_8> wv8;
                    if (SUCCEEDED(authWebView_.As(&wv8)) && wv8) {
                        wv8->put_IsMuted(TRUE);
                    }
#endif
                    ComPtr<ICoreWebView2Settings> settings;
                    if (SUCCEEDED(authWebView_->get_Settings(&settings)) && settings) {
                        settings->put_IsStatusBarEnabled(FALSE);
                        settings->put_IsZoomControlEnabled(FALSE);
                    }

                    authWebView_->add_WebMessageReceived(
                        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                            [this](ICoreWebView2* /*sender*/, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                LPWSTR rawJson = nullptr;
                                if (SUCCEEDED(args->get_WebMessageAsJson(&rawJson)) && rawJson) {
                                    const std::string s = wideToUtf8(rawJson);
                                    CoTaskMemFree(rawJson);
                                    try {
                                        const auto j = nlohmann::json::parse(s);
                                        if (j.value("verifyDone", false)) {
                                            authVerifyDone_ = true;
                                            const int64_t tid = j.value("trackId", int64_t{0});
                                            const bool lk = j.value("like", true);
                                            const int st = j.value("status", 0);
                                            const std::string err = j.value("error", "");
                                            controller_.onVerifyLikeCompleted(tid, lk, st, err);
                                            if (authHwnd_ && IsWindow(authHwnd_)) {
                                                PostMessageW(authHwnd_, WM_CLOSE, 0, 0);
                                            }
                                        }
                                    } catch (...) {
                                    }
                                }
                                return S_OK;
                            })
                            .Get(),
                        &authMsgToken_);

                    authWebView_->add_NewWindowRequested(
                        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                            [this](ICoreWebView2* /*sender*/, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                openOAuthPopup(args);
                                return S_OK;
                            })
                            .Get(),
                        &authNewWinToken_);

                    authWebView_->add_NavigationStarting(
                        Callback<ICoreWebView2NavigationStartingEventHandler>(
                            [this](ICoreWebView2* sender, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                handleAuthNavigationStarting(sender, args, false);
                                return S_OK;
                            })
                            .Get(),
                        &authNavStartToken_);

                    authWebView_->add_NavigationCompleted(
                        Callback<ICoreWebView2NavigationCompletedEventHandler>(
                            [this](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                                handleAuthNavigationCompleted(sender, args, false);
                                return S_OK;
                            })
                            .Get(),
                        &authNavToken_);

                    resizeAuthWebView();
                    std::string navUrl = "https://soundcloud.com/signin";
                    {
                        std::scoped_lock lock(authResultMutex_);
                        if (!pendingAuthUrl_.empty()) navUrl = pendingAuthUrl_;
                    }
                    if (!authCheckOnly_.load()) {
                        SetTimer(authHwnd_, kAuthPollTimerId, 1400, nullptr);
                    }
                    authWebView_->Navigate(utf8ToWide(navUrl).c_str());
                }
                return S_OK;
            })
            .Get());
}

void WebViewHost::openOAuthPopup(ICoreWebView2NewWindowRequestedEventArgs* args) {
    if (!environment_ || !args || !authHwnd_ || !IsWindow(authHwnd_) || authClosing_.load()) {
        return;
    }

    ComPtr<ICoreWebView2Deferral> deferral;
    if (FAILED(args->GetDeferral(&deferral)) || !deferral) {
        return;
    }

    closeOAuthPopup();

    environment_->CreateCoreWebView2Controller(
        authHwnd_,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this, args = ComPtr<ICoreWebView2NewWindowRequestedEventArgs>(args), deferral](
                HRESULT hr, ICoreWebView2Controller* ctrl) -> HRESULT {
                if (FAILED(hr) || !ctrl || !authHwnd_ || !IsWindow(authHwnd_) || authClosing_.load()) {
                    if (ctrl) ctrl->Close();
                    deferral->Complete();
                    return S_OK;
                }

                closeOAuthPopup();
                popupController_ = ctrl;
                popupController_->get_CoreWebView2(&popupWebView_);

                ComPtr<ICoreWebView2Controller2> ctrl2;
                if (SUCCEEDED(popupController_.As(&ctrl2)) && ctrl2) {
                    ctrl2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{255, 12, 12, 14});
                }

                if (popupWebView_) {
                    ComPtr<ICoreWebView2Settings> settings;
                    if (SUCCEEDED(popupWebView_->get_Settings(&settings)) && settings) {
                        settings->put_IsStatusBarEnabled(FALSE);
                        settings->put_IsZoomControlEnabled(FALSE);
                    }

                    popupWebView_->add_WindowCloseRequested(
                        Callback<ICoreWebView2WindowCloseRequestedEventHandler>(
                            [this](ICoreWebView2* /*sender*/, IUnknown* /*args*/) -> HRESULT {
                                if (authHwnd_ && IsWindow(authHwnd_)) {
                                    PostMessageW(authHwnd_, WM_APP_CLOSE_POPUP, 0, 0);
                                }
                                return S_OK;
                            })
                            .Get(),
                        &popupCloseToken_);

                    popupWebView_->add_NavigationStarting(
                        Callback<ICoreWebView2NavigationStartingEventHandler>(
                            [this](ICoreWebView2* sender, ICoreWebView2NavigationStartingEventArgs* navArgs) -> HRESULT {
                                handleAuthNavigationStarting(sender, navArgs, true);
                                return S_OK;
                            })
                            .Get(),
                        &popupNavStartToken_);

                    popupWebView_->add_NavigationCompleted(
                        Callback<ICoreWebView2NavigationCompletedEventHandler>(
                            [this](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* navArgs) -> HRESULT {
                                handleAuthNavigationCompleted(sender, navArgs, true);
                                return S_OK;
                            })
                            .Get(),
                        &popupNavToken_);

                    if (authController_) {
                        authController_->put_IsVisible(FALSE);
                    }
                    resizeAuthWebView();
                    popupController_->put_IsVisible(TRUE);
                    args->put_NewWindow(popupWebView_.Get());
                    args->put_Handled(TRUE);
                }
                deferral->Complete();
                return S_OK;
            })
            .Get());
}

void WebViewHost::handleAuthNavigationStarting(
    ICoreWebView2* /*sender*/,
    ICoreWebView2NavigationStartingEventArgs* args,
    bool fromPopup) {
    if (!args || authCompleted_.load() || authClosing_.load() || authRedirectCount_ >= 8) {
        return;
    }
    LPWSTR rawUri = nullptr;
    if (FAILED(args->get_Uri(&rawUri)) || !rawUri) {
        return;
    }
    const std::wstring uri(rawUri);
    CoTaskMemFree(rawUri);

    std::wstring fallback = resolveBlockedGoogleRedirect(uri, false);
    if (!fallback.empty()) {
        args->put_Cancel(TRUE);
        scheduleAuthRedirect(std::move(fallback), fromPopup);
    }
}

void WebViewHost::handleAuthNavigationCompleted(
    ICoreWebView2* sender,
    ICoreWebView2NavigationCompletedEventArgs* args,
    bool fromPopup) {
    if (authCompleted_.load() || authClosing_.load()) {
        return;
    }
    if (sender && args && authRedirectCount_ < 8) {
        BOOL isSuccess = TRUE;
        if (SUCCEEDED(args->get_IsSuccess(&isSuccess)) && !isSuccess) {
            COREWEBVIEW2_WEB_ERROR_STATUS errStatus = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
            args->get_WebErrorStatus(&errStatus);
            if (errStatus != COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) {
                LPWSTR rawUri = nullptr;
                if (SUCCEEDED(sender->get_Source(&rawUri)) && rawUri) {
                    const std::wstring uri(rawUri);
                    CoTaskMemFree(rawUri);
                    std::wstring fallback = resolveBlockedGoogleRedirect(uri, true);
                    if (!fallback.empty()) {
                        scheduleAuthRedirect(std::move(fallback), fromPopup);
                        return;
                    }
                }
            }
        }
    }

    checkAuthCookies();

    if (!fromPopup && authCheckOnly_.load() && !authClosing_.load() && sender) {
        LPWSTR rawUri = nullptr;
        sender->get_Source(&rawUri);
        const std::string curUrl = rawUri ? wideToUtf8(rawUri) : "";
        if (rawUri) CoTaskMemFree(rawUri);

        if (curUrl.find("captcha-delivery") != std::string::npos ||
            curUrl.find("datadome") != std::string::npos) {
            authSawChallenge_ = true;
            return;
        }

        if (const auto pending = controller_.peekPendingVerifyLike()) {
            if (curUrl.find("api-v2.soundcloud.com/") != std::string::npos) {
                authSawChallenge_ = true;
                sender->Navigate(L"https://soundcloud.com/discover?sc_dd_verified=1");
            } else if (curUrl.find("soundcloud.com/") != std::string::npos) {
                const bool afterCaptcha = authSawChallenge_;
                authSawChallenge_ = false;
                const nlohmann::json vj{
                    {"trackId", pending->trackId},
                    {"like", pending->like},
                    {"method", pending->like ? "PUT" : "DELETE"},
                    {"url", pending->url},
                    {"token", pending->oauthToken},
                    {"afterCaptcha", afterCaptcha},
                };
                const std::string js =
                    "(async()=>{if(window.__scVerifyBusy)return;window.__scVerifyBusy=true;"
                    "const v=" + core::safeJsonDump(vj) + ";"
                    "if(v.afterCaptcha||window.location.search.includes('sc_dd_verified')){localStorage.removeItem('ddSession_datadome');}"
                    "for(let i=0;i<35;i++){"
                    "  const dwtDone=Boolean(window.ddSbh)||performance.getEntriesByType('resource').some(e=>e.name.includes('dwt.soundcloud.com')&&e.responseEnd>0);"
                    "  if(dwtDone&&localStorage.getItem('ddSession_datadome'))break;"
                    "  await new Promise(r=>setTimeout(r,100));"
                    "}"
                    "let reqUrl=v.url;"
                    "if(!reqUrl.includes('app_version=')&&window.__sc_version){reqUrl+=(reqUrl.includes('?')?'&':'?')+'app_version='+encodeURIComponent(window.__sc_version);}"
                    "const fire=()=>new Promise((resolve)=>{"
                    "const x=new XMLHttpRequest();x.open(v.method,reqUrl,true);x.withCredentials=true;"
                    "x.setRequestHeader('Accept','application/json, text/javascript, */*; q=0.01');x.setRequestHeader('Authorization','OAuth '+v.token);"
                    "x.addEventListener('load',()=>{let ch='';if(x.status===403){try{ch=(JSON.parse(x.responseText||'{}').url||'');}catch{}}resolve({status:x.status,error:x.status>=200&&x.status<300?'':('HTTP '+x.status),ch});});"
                    "x.addEventListener('error',()=>resolve({status:0,error:'Network error',ch:''}));"
                    "x.addEventListener('abort',()=>resolve({status:403,error:'HTTP 403',ch:''}));"
                    "x.send();});"
                    "const finish=(r)=>window.chrome.webview.postMessage({verifyDone:true,trackId:v.trackId,like:v.like,status:r.status,error:r.error});"
                    "const r1=await fire();"
                    "if(r1.status>=200&&r1.status<300){finish(r1);return;}"
                    "if(r1.status===403&&!v.afterCaptcha){"
                    "let solved=false;"
                    "const hasDdFrame=()=>Boolean(document.querySelector('iframe[src*=\"captcha-delivery\"],iframe[src*=\"datadome\"]'));"
                    "let sawDdFrame=hasDdFrame();"
                    "const onPassed=async()=>{if(solved)return;solved=true;clearInterval(iv);localStorage.removeItem('ddSession_datadome');for(let j=0;j<20;j++){if(localStorage.getItem('ddSession_datadome'))break;await new Promise(r=>setTimeout(r,100));}const r2=await fire();finish(r2);};"
                    "window.addEventListener('dd_response_passed',onPassed,{once:true});"
                    "window.addEventListener('dd_captcha_passed',onPassed,{once:true});"
                    "window.addEventListener('message',(ev)=>{if(!ev||!ev.data)return;const d=typeof ev.data==='string'?ev.data:JSON.stringify(ev.data);if(d.includes('dd_captcha_passed')||d.includes('\"passed\"')){onPassed();}});"
                    "const iv=setInterval(()=>{const cur=hasDdFrame();if(cur){sawDdFrame=true;}else if(sawDdFrame){onPassed();}},350);"
                    "setTimeout(()=>{if(!solved&&r1.ch&&!hasDdFrame()){clearInterval(iv);window.location.href=r1.ch;}},900);"
                    "}else{finish(r1);}"
                    "})();";
                sender->ExecuteScript(utf8ToWide(js).c_str(), nullptr);
            }
        }
    }
}

void WebViewHost::scheduleAuthRedirect(std::wstring url, bool fromPopup) {
    if (url.empty() || !authHwnd_ || !IsWindow(authHwnd_)) {
        return;
    }
    {
        std::scoped_lock lock(authResultMutex_);
        pendingRedirectUrl_ = std::move(url);
    }
    PostMessageW(authHwnd_, WM_APP_AUTH_REDIRECT, fromPopup ? 1 : 0, 0);
}

void WebViewHost::checkAuthCookies() {
    if (authCheckOnly_.load() || !authWebView_ || authCompleted_.load() || authClosing_.load()) {
        return;
    }
    ComPtr<ICoreWebView2_2> wv2;
    if (FAILED(authWebView_.As(&wv2)) || !wv2) {
        return;
    }
    ComPtr<ICoreWebView2CookieManager> cookieMgr;
    if (FAILED(wv2->get_CookieManager(&cookieMgr)) || !cookieMgr) {
        return;
    }

    cookieMgr->GetCookies(
        L"https://soundcloud.com",
        Callback<ICoreWebView2GetCookiesCompletedHandler>(
            [this, cookieMgr](HRESULT hr, ICoreWebView2CookieList* list) -> HRESULT {
                if (FAILED(hr) || !list || authCompleted_.load() || authClosing_.load()) {
                    return S_OK;
                }
                UINT count = 0;
                list->get_Count(&count);
                std::string token;
                std::string refresh;
                for (UINT i = 0; i < count; ++i) {
                    ComPtr<ICoreWebView2Cookie> cookie;
                    if (SUCCEEDED(list->GetValueAtIndex(i, &cookie)) && cookie) {
                        LPWSTR name = nullptr;
                        LPWSTR value = nullptr;
                        cookie->get_Name(&name);
                        cookie->get_Value(&value);
                        const std::wstring wName = name ? name : L"";
                        const std::wstring wVal = value ? value : L"";
                        if (name) CoTaskMemFree(name);
                        if (value) CoTaskMemFree(value);

                        if (wName == L"oauth_token" && token.empty()) {
                            token = sanitizeCookieToken(wideToUtf8(wVal));
                        } else if (wName == L"oauth_refresh_token" && refresh.empty()) {
                            refresh = sanitizeCookieToken(wideToUtf8(wVal));
                        }
                    }
                }
                if (token.empty()) {
                    return S_OK;
                }
                authCompleted_.store(true);
                {
                    std::scoped_lock lock(authResultMutex_);
                    pendingAuthToken_ = token;
                    pendingAuthRefreshToken_ = refresh;
                }
                if (mainHwnd_ && IsWindow(mainHwnd_)) {
                    PostMessageW(mainHwnd_, WM_APP_COMPLETE_AUTH, 0, 0);
                }
                return S_OK;
            })
            .Get());
}

void WebViewHost::readProfileAuthCookies() {
    if (!mainWebView_) {
        controller_.onProfileAuthCookies({}, {});
        return;
    }
    ComPtr<ICoreWebView2_2> wv2;
    if (FAILED(mainWebView_.As(&wv2)) || !wv2) {
        controller_.onProfileAuthCookies({}, {});
        return;
    }
    ComPtr<ICoreWebView2CookieManager> cookieMgr;
    if (FAILED(wv2->get_CookieManager(&cookieMgr)) || !cookieMgr) {
        controller_.onProfileAuthCookies({}, {});
        return;
    }
    cookieMgr->GetCookies(
        L"https://soundcloud.com",
        Callback<ICoreWebView2GetCookiesCompletedHandler>(
            [this, cookieMgr](HRESULT hr, ICoreWebView2CookieList* list) -> HRESULT {
                std::string token;
                std::string refresh;
                if (SUCCEEDED(hr) && list) {
                    UINT count = 0;
                    list->get_Count(&count);
                    for (UINT i = 0; i < count; ++i) {
                        ComPtr<ICoreWebView2Cookie> cookie;
                        if (SUCCEEDED(list->GetValueAtIndex(i, &cookie)) && cookie) {
                            LPWSTR name = nullptr;
                            LPWSTR value = nullptr;
                            cookie->get_Name(&name);
                            cookie->get_Value(&value);
                            const std::wstring wName = name ? name : L"";
                            const std::wstring wVal = value ? value : L"";
                            if (name) CoTaskMemFree(name);
                            if (value) CoTaskMemFree(value);

                            if (wName == L"oauth_token" && token.empty()) {
                                token = sanitizeCookieToken(wideToUtf8(wVal));
                            } else if (wName == L"oauth_refresh_token" && refresh.empty()) {
                                refresh = sanitizeCookieToken(wideToUtf8(wVal));
                            }
                        }
                    }
                }
                controller_.onProfileAuthCookies(token, refresh);
                return S_OK;
            })
            .Get());
}

void WebViewHost::applyPendingAuthCookies() {
    std::string token;
    std::string refresh;
    {
        std::scoped_lock lock(pendingCookieMutex_);
        token = std::move(pendingCookieToken_);
        pendingCookieToken_.clear();
        refresh = std::move(pendingCookieRefreshToken_);
        pendingCookieRefreshToken_.clear();
    }
    if (!token.empty() || !refresh.empty()) {
        applyAuthCookies(token, refresh);
    }
}

void WebViewHost::applyAuthCookies(const std::string& token, const std::string& refreshToken) {
    if (!mainWebView_) {
        return;
    }
    ComPtr<ICoreWebView2_2> wv2;
    if (FAILED(mainWebView_.As(&wv2)) || !wv2) {
        return;
    }
    ComPtr<ICoreWebView2CookieManager> cookieMgr;
    if (FAILED(wv2->get_CookieManager(&cookieMgr)) || !cookieMgr) {
        return;
    }
    cookieMgr->GetCookies(
        L"https://soundcloud.com",
        Callback<ICoreWebView2GetCookiesCompletedHandler>(
            [cookieMgr, token, refresh = refreshToken](HRESULT hr, ICoreWebView2CookieList* list) mutable -> HRESULT {
                ComPtr<ICoreWebView2Cookie> existingToken;
                ComPtr<ICoreWebView2Cookie> existingRefresh;
                if (SUCCEEDED(hr) && list) {
                    UINT count = 0;
                    list->get_Count(&count);
                    for (UINT i = 0; i < count; ++i) {
                        ComPtr<ICoreWebView2Cookie> cookie;
                        if (SUCCEEDED(list->GetValueAtIndex(i, &cookie)) && cookie) {
                            LPWSTR name = nullptr;
                            cookie->get_Name(&name);
                            if (name) {
                                if (wcscmp(name, L"oauth_token") == 0 && !existingToken) {
                                    existingToken = cookie;
                                } else if (wcscmp(name, L"oauth_refresh_token") == 0 && !existingRefresh) {
                                    existingRefresh = cookie;
                                }
                                CoTaskMemFree(name);
                            }
                        }
                    }
                }
                const double expires = authCookieExpiryEpoch();
                auto apply = [&](ComPtr<ICoreWebView2Cookie>& existing, const wchar_t* name, const std::string& value) {
                    if (value.empty()) return;
                    if (existing) {
                        existing->put_Value(utf8ToWide(value).c_str());
                        existing->put_IsSecure(TRUE);
                        existing->put_IsHttpOnly(TRUE);
                        existing->put_Expires(expires);
                        cookieMgr->AddOrUpdateCookie(existing.Get());
                        return;
                    }
                    ComPtr<ICoreWebView2Cookie> cookie;
                    if (SUCCEEDED(cookieMgr->CreateCookie(name, utf8ToWide(value).c_str(), L".soundcloud.com", L"/", &cookie)) && cookie) {
                        cookie->put_IsSecure(TRUE);
                        cookie->put_IsHttpOnly(TRUE);
                        cookie->put_Expires(expires);
                        cookieMgr->AddOrUpdateCookie(cookie.Get());
                    }
                };
                apply(existingToken, L"oauth_token", token);
                apply(existingRefresh, L"oauth_refresh_token", refresh);
                return S_OK;
            })
            .Get());
}

void WebViewHost::completeAuthOnMainLoop() {
    std::string token;
    std::string refresh;
    {
        std::scoped_lock lock(authResultMutex_);
        token = std::move(pendingAuthToken_);
        pendingAuthToken_.clear();
        refresh = std::move(pendingAuthRefreshToken_);
        pendingAuthRefreshToken_.clear();
    }
    destroyAuthWindows();
    // Reset API bridge so it picks up fresh cookies cleanly
    if (apiBridgeController_) {
        apiBridgeController_->Close();
        apiBridgeController_.Reset();
    }
    apiBridgeWebView_.Reset();
    apiBridgeInitStarted_ = false;
    apiBridgeReady_ = false;

    if (!token.empty()) {
        controller_.onAuthSuccess(token, {}, refresh);
        initApiBridgeWebView();
    }
}

void WebViewHost::closeOAuthPopup() {
    if (popupWebView_) {
        if (popupCloseToken_.value != 0) {
            popupWebView_->remove_WindowCloseRequested(popupCloseToken_);
            popupCloseToken_.value = 0;
        }
        if (popupNavStartToken_.value != 0) {
            popupWebView_->remove_NavigationStarting(popupNavStartToken_);
            popupNavStartToken_.value = 0;
        }
        if (popupNavToken_.value != 0) {
            popupWebView_->remove_NavigationCompleted(popupNavToken_);
            popupNavToken_.value = 0;
        }
        popupWebView_.Reset();
    }
    if (popupController_) {
        popupController_->put_IsVisible(FALSE);
        popupController_->Close();
        popupController_.Reset();
    }
}

void WebViewHost::destroyAuthWindows() {
    authClosing_.store(true);
    closeOAuthPopup();
    if (authHwnd_ && IsWindow(authHwnd_)) {
        ShowWindow(authHwnd_, SW_HIDE);
        KillTimer(authHwnd_, kAuthPollTimerId);
        DestroyWindow(authHwnd_);
        authHwnd_ = nullptr;
    }
}

void WebViewHost::flushPendingEvents() {
    if (!mainReady_ || !mainWebView_) {
        return;
    }
    std::deque<std::string> batch;
    {
        std::scoped_lock lock(eventMutex_);
        batch.swap(pendingEvents_);
    }
    for (const auto& jsonStr : batch) {
        const std::wstring wJson = utf8ToWide(jsonStr);
        if (!wJson.empty()) {
            mainWebView_->PostWebMessageAsJson(wJson.c_str());
        }
    }
}

void WebViewHost::resizeMainWebView() {
    if (mainHwnd_) {
        RECT bounds{};
        GetClientRect(mainHwnd_, &bounds);
        if (mainController_) {
            mainController_->put_Bounds(bounds);
        }
        if (apiBridgeController_ && (bounds.right - bounds.left) >= 640 && (bounds.bottom - bounds.top) >= 480) {
            apiBridgeController_->put_Bounds(bounds);
        }
    }
}

void WebViewHost::syncMainWindowVisibility(bool visible) {
    if (lastWebViewVisible_ == visible) {
        return;
    }
    lastWebViewVisible_ = visible;
    if (mainController_) {
        mainController_->put_IsVisible(visible ? TRUE : FALSE);
    }
#ifdef __ICoreWebView2_19_INTERFACE_DEFINED__
    if (mainWebView_) {
        ComPtr<ICoreWebView2_19> wv19;
        if (SUCCEEDED(mainWebView_.As(&wv19)) && wv19) {
            wv19->put_MemoryUsageTargetLevel(
                visible ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL
                        : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW);
        }
    }
#endif
    controller_.onWindowVisibilityChanged(visible);
}

void WebViewHost::resizeAuthWebView() {
    if (!authHwnd_) {
        return;
    }
    RECT bounds{};
    GetClientRect(authHwnd_, &bounds);
    if (authController_) {
        authController_->put_Bounds(bounds);
    }
    if (popupController_) {
        popupController_->put_Bounds(bounds);
    }
}

void WebViewHost::initTrayIcon() {
    if (trayAdded_ || !mainHwnd_) {
        return;
    }
    ZeroMemory(&trayIcon_, sizeof(trayIcon_));
    trayIcon_.cbSize = sizeof(trayIcon_);
    trayIcon_.hWnd = mainHwnd_;
    trayIcon_.uID = kTrayIconId;
    trayIcon_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    trayIcon_.uCallbackMessage = WM_APP_TRAY_ICON;
    trayIcon_.hIcon = LoadIconW(hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    wcsncpy_s(trayIcon_.szTip, L"aswain", _TRUNCATE);
    if (Shell_NotifyIconW(NIM_ADD, &trayIcon_)) {
        trayAdded_ = true;
    }
}

void WebViewHost::updateTrayTooltip(const std::wstring& tip) {
    if (!trayAdded_) {
        return;
    }
    std::wstring clean = tip.empty() ? L"aswain" : tip;
    if (clean.size() > 120) {
        clean.resize(117);
        clean += L"...";
    }
    trayIcon_.uFlags = NIF_TIP;
    wcsncpy_s(trayIcon_.szTip, clean.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &trayIcon_);
}

void WebViewHost::removeTrayIcon() {
    if (!trayAdded_) {
        return;
    }
    Shell_NotifyIconW(NIM_DELETE, &trayIcon_);
    trayAdded_ = false;
}

void WebViewHost::toggleWindowVisibilityFromTray() {
    if (!mainHwnd_ || !IsWindow(mainHwnd_)) {
        return;
    }
    if (IsWindowVisible(mainHwnd_) && !IsIconic(mainHwnd_)) {
        syncMainWindowVisibility(false);
        ShowWindow(mainHwnd_, SW_HIDE);
    } else {
        ShowWindow(mainHwnd_, SW_SHOW);
        if (IsIconic(mainHwnd_)) {
            ShowWindow(mainHwnd_, SW_RESTORE);
        }
        syncMainWindowVisibility(true);
        SetForegroundWindow(mainHwnd_);
    }
}

void WebViewHost::showTrayContextMenu() {
    if (!mainHwnd_ || !IsWindow(mainHwnd_)) {
        return;
    }
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    const bool ru = (controller_.settings().language == "ru");
    const bool visible = IsWindowVisible(mainHwnd_) && !IsIconic(mainHwnd_);
    AppendMenuW(menu, MF_STRING, kTrayCmdToggleShow,
                visible ? (ru ? L"Скрыть окно" : L"Hide window") : (ru ? L"Открыть aswain" : L"Show aswain"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdPlayPause, ru ? L"Пауза / Воспроизведение" : L"Play / Pause");
    AppendMenuW(menu, MF_STRING, kTrayCmdNext, ru ? L"Следующий трек" : L"Next track");
    AppendMenuW(menu, MF_STRING, kTrayCmdPrev, ru ? L"Предыдущий трек" : L"Previous track");
    AppendMenuW(menu, MF_STRING, kTrayCmdMini,
                isMiniMode_ ? (ru ? L"Развернуть окно" : L"Expand window") : (ru ? L"Компактный мини-плеер" : L"Mini-player mode"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdExit, ru ? L"Выход" : L"Exit");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(mainHwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, mainHwnd_, nullptr);
    PostMessageW(mainHwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void WebViewHost::toggleMiniMode() {
    if (!mainHwnd_ || !IsWindow(mainHwnd_)) {
        return;
    }
    if (!isMiniMode_) {
        wasZoomedBeforeMini_ = (IsZoomed(mainHwnd_) != FALSE);
        if (wasZoomedBeforeMini_) {
            ShowWindow(mainHwnd_, SW_RESTORE);
        }
        if (GetWindowRect(mainHwnd_, &savedNormalRect_)) {
            hasSavedNormalRect_ = true;
        }
        isMiniMode_ = true;
        const UINT dpi = GetDpiForWindow(mainHwnd_);
        const int scaleDpi = dpi > 0 ? static_cast<int>(dpi) : 96;
        const int kMiniW = MulDiv(460, scaleDpi, 96);
        const int kMiniH = MulDiv(136, scaleDpi, 96);
        int targetX = 0;
        int targetY = 0;
        if (hasSavedMiniPos_) {
            targetX = savedMiniRect_.left;
            targetY = savedMiniRect_.top;
        } else {
            HMONITOR mon = MonitorFromWindow(mainHwnd_, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(mon, &mi)) {
                targetX = mi.rcWork.right - kMiniW - 18;
                targetY = mi.rcWork.bottom - kMiniH - 18;
            }
        }
        SetWindowPos(mainHwnd_, HWND_TOPMOST, targetX, targetY, kMiniW, kMiniH, SWP_SHOWWINDOW);
    } else {
        if (GetWindowRect(mainHwnd_, &savedMiniRect_)) {
            hasSavedMiniPos_ = true;
        }
        isMiniMode_ = false;
        if (hasSavedNormalRect_) {
            const int w = static_cast<int>(std::max<long>(920L, savedNormalRect_.right - savedNormalRect_.left));
            const int h = static_cast<int>(std::max<long>(620L, savedNormalRect_.bottom - savedNormalRect_.top));
            SetWindowPos(mainHwnd_, HWND_NOTOPMOST, savedNormalRect_.left, savedNormalRect_.top, w, h, SWP_SHOWWINDOW);
        } else {
            SetWindowPos(mainHwnd_, HWND_NOTOPMOST, 0, 0, 1280, 820, SWP_NOMOVE | SWP_SHOWWINDOW);
        }
        if (wasZoomedBeforeMini_) {
            ShowWindow(mainHwnd_, SW_MAXIMIZE);
        }
    }
    syncMainWindowVisibility(true);
    controller_.onMiniModeChanged(isMiniMode_);
}

}  // namespace our::ui
