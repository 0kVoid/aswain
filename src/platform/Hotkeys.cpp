#include "platform/Hotkeys.hpp"

#include <Windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <cctype>
#include <sstream>

namespace our::platform {

namespace {
constexpr int kHotkeyPlayPause = 1001;
constexpr int kHotkeyNext = 1002;
constexpr int kHotkeyPrev = 1003;
constexpr int kHotkeyStop = 1004;
constexpr int kCustomPlayPause = 2001;
constexpr int kCustomNext = 2002;
constexpr int kCustomPrev = 2003;
constexpr int kCustomLike = 2004;
constexpr int kCustomMini = 2005;

constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwaBorderColor = 34;
constexpr DWORD kDwmwaCaptionColor = 35;
constexpr DWORD kDwmwcpRound = 2;

std::string toLowerTrim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool parseHotkeySpec(const std::string& spec, UINT& outMods, UINT& outVk) {
    outMods = MOD_NOREPEAT;
    outVk = 0;
    if (spec.empty()) {
        return false;
    }
    std::stringstream ss(spec);
    std::string part;
    while (std::getline(ss, part, '+')) {
        const std::string tok = toLowerTrim(part);
        if (tok.empty()) continue;
        if (tok == "ctrl" || tok == "control") outMods |= MOD_CONTROL;
        else if (tok == "alt") outMods |= MOD_ALT;
        else if (tok == "shift") outMods |= MOD_SHIFT;
        else if (tok == "win" || tok == "meta") outMods |= MOD_WIN;
        else if (tok == "space") outVk = VK_SPACE;
        else if (tok == "left" || tok == "arrowleft") outVk = VK_LEFT;
        else if (tok == "right" || tok == "arrowright") outVk = VK_RIGHT;
        else if (tok == "up" || tok == "arrowup") outVk = VK_UP;
        else if (tok == "down" || tok == "arrowdown") outVk = VK_DOWN;
        else if (tok == "enter" || tok == "return") outVk = VK_RETURN;
        else if (tok == "tab") outVk = VK_TAB;
        else if (tok == "backspace") outVk = VK_BACK;
        else if (tok == "insert") outVk = VK_INSERT;
        else if (tok == "delete" || tok == "del") outVk = VK_DELETE;
        else if (tok == "home") outVk = VK_HOME;
        else if (tok == "end") outVk = VK_END;
        else if (tok == "pgup" || tok == "pageup") outVk = VK_PRIOR;
        else if (tok == "pgdn" || tok == "pagedown") outVk = VK_NEXT;
        else if (tok == "pause") outVk = VK_PAUSE;
        else if (tok.size() == 1 && tok[0] >= 'a' && tok[0] <= 'z') outVk = static_cast<UINT>('A' + (tok[0] - 'a'));
        else if (tok.size() == 1 && tok[0] >= '0' && tok[0] <= '9') outVk = static_cast<UINT>(tok[0]);
        else if (tok.size() >= 2 && tok[0] == 'f') {
            try {
                const int fn = std::stoi(tok.substr(1));
                if (fn >= 1 && fn <= 24) outVk = static_cast<UINT>(VK_F1 + (fn - 1));
            } catch (...) {}
        }
    }
    // Require non-zero VK and at least one modifier for custom shortcuts (or F-key)
    const bool hasMod = (outMods & (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN)) != 0;
    const bool isFKey = outVk >= VK_F1 && outVk <= VK_F24;
    return outVk != 0 && (hasMod || isFKey);
}
}  // namespace

WindowIntegration::~WindowIntegration() {
    detach();
}

void WindowIntegration::attachWindow(void* nativeHwnd, MediaCallback onMediaKey) {
    detach();
    hwnd_ = nativeHwnd;
    onMediaKey_ = std::move(onMediaKey);
    applyDarkTitleBar(hwnd_);
    if (hotkeysEnabled_) {
        registerHotkeys();
    }
    if (customBindings_.enabled) {
        registerCustomHotkeys();
    }
}

void WindowIntegration::setGlobalMediaKeysEnabled(bool enabled) {
    if (hotkeysEnabled_ == enabled) {
        return;
    }
    hotkeysEnabled_ = enabled;
    if (!hwnd_) {
        return;
    }
    if (hotkeysEnabled_) {
        registerHotkeys();
    } else {
        unregisterHotkeys();
    }
}

void WindowIntegration::setCustomHotkeys(const CustomHotkeyBindings& bindings) {
    customBindings_ = bindings;
    if (!hwnd_) {
        return;
    }
    unregisterCustomHotkeys();
    if (customBindings_.enabled) {
        registerCustomHotkeys();
    }
}

bool WindowIntegration::handleWindowMessage(uintptr_t msg, uintptr_t wParam, intptr_t /*lParam*/) {
    if (msg == WM_HOTKEY && onMediaKey_) {
        switch (static_cast<int>(wParam)) {
            case kHotkeyPlayPause:
            case kCustomPlayPause:
                onMediaKey_(MediaAction::PlayPause);
                return true;
            case kHotkeyNext:
            case kCustomNext:
                onMediaKey_(MediaAction::Next);
                return true;
            case kHotkeyPrev:
            case kCustomPrev:
                onMediaKey_(MediaAction::Previous);
                return true;
            case kHotkeyStop:
                onMediaKey_(MediaAction::Stop);
                return true;
            case kCustomLike:
                onMediaKey_(MediaAction::LikeCurrent);
                return true;
            case kCustomMini:
                onMediaKey_(MediaAction::ToggleMiniPlayer);
                return true;
            default:
                break;
        }
    }
    return false;
}

void WindowIntegration::detach() {
    unregisterHotkeys();
    unregisterCustomHotkeys();
    hwnd_ = nullptr;
    onMediaKey_ = nullptr;
}

void WindowIntegration::applyDarkTitleBar(void* nativeHwnd) {
    auto hwnd = static_cast<HWND>(nativeHwnd);
    if (!hwnd) {
        return;
    }
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));
    COLORREF captionColor = RGB(20, 20, 22);
    DwmSetWindowAttribute(hwnd, kDwmwaCaptionColor, &captionColor, sizeof(captionColor));
    DWORD corner = kDwmwcpRound;
    DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &corner, sizeof(corner));
}

void WindowIntegration::applyFramelessWindowChrome(void* nativeHwnd) {
    auto hwnd = static_cast<HWND>(nativeHwnd);
    if (!hwnd) {
        return;
    }
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));
    DWORD corner = kDwmwcpRound;
    DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &corner, sizeof(corner));
    COLORREF borderColor = RGB(42, 42, 47);
    DwmSetWindowAttribute(hwnd, kDwmwaBorderColor, &borderColor, sizeof(borderColor));
    const MARGINS margins{0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
}

void WindowIntegration::registerHotkeys() {
    if (hotkeysRegistered_ || !hwnd_) {
        return;
    }
    auto hwnd = static_cast<HWND>(hwnd_);
    RegisterHotKey(hwnd, kHotkeyPlayPause, 0, VK_MEDIA_PLAY_PAUSE);
    RegisterHotKey(hwnd, kHotkeyNext, 0, VK_MEDIA_NEXT_TRACK);
    RegisterHotKey(hwnd, kHotkeyPrev, 0, VK_MEDIA_PREV_TRACK);
    RegisterHotKey(hwnd, kHotkeyStop, 0, VK_MEDIA_STOP);
    hotkeysRegistered_ = true;
}

void WindowIntegration::unregisterHotkeys() {
    if (!hotkeysRegistered_ || !hwnd_) {
        return;
    }
    auto hwnd = static_cast<HWND>(hwnd_);
    UnregisterHotKey(hwnd, kHotkeyPlayPause);
    UnregisterHotKey(hwnd, kHotkeyNext);
    UnregisterHotKey(hwnd, kHotkeyPrev);
    UnregisterHotKey(hwnd, kHotkeyStop);
    hotkeysRegistered_ = false;
}

void WindowIntegration::registerCustomHotkeys() {
    if (customRegistered_ || !hwnd_) {
        return;
    }
    auto hwnd = static_cast<HWND>(hwnd_);
    auto reg = [hwnd](int id, const std::string& spec) {
        UINT mods = 0, vk = 0;
        if (parseHotkeySpec(spec, mods, vk)) {
            RegisterHotKey(hwnd, id, mods, vk);
        }
    };
    reg(kCustomPlayPause, customBindings_.playPause);
    reg(kCustomNext, customBindings_.next);
    reg(kCustomPrev, customBindings_.previous);
    reg(kCustomLike, customBindings_.likeCurrent);
    reg(kCustomMini, customBindings_.miniPlayer);
    customRegistered_ = true;
}

void WindowIntegration::unregisterCustomHotkeys() {
    if (!customRegistered_ || !hwnd_) {
        return;
    }
    auto hwnd = static_cast<HWND>(hwnd_);
    UnregisterHotKey(hwnd, kCustomPlayPause);
    UnregisterHotKey(hwnd, kCustomNext);
    UnregisterHotKey(hwnd, kCustomPrev);
    UnregisterHotKey(hwnd, kCustomLike);
    UnregisterHotKey(hwnd, kCustomMini);
    customRegistered_ = false;
}

}  // namespace our::platform
