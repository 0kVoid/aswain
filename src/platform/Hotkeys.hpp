#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace our::platform {

enum class MediaAction {
    PlayPause,
    Next,
    Previous,
    Stop,
    LikeCurrent,
    ToggleMiniPlayer
};

struct CustomHotkeyBindings {
    bool enabled = true;
    std::string playPause;
    std::string next;
    std::string previous;
    std::string likeCurrent;
    std::string miniPlayer;
};

class WindowIntegration {
public:
    using MediaCallback = std::function<void(MediaAction)>;

    WindowIntegration() = default;
    ~WindowIntegration();

    WindowIntegration(const WindowIntegration&) = delete;
    WindowIntegration& operator=(const WindowIntegration&) = delete;

    void attachWindow(void* nativeHwnd, MediaCallback onMediaKey);
    void setGlobalMediaKeysEnabled(bool enabled);
    void setCustomHotkeys(const CustomHotkeyBindings& bindings);
    bool handleWindowMessage(uintptr_t msg, uintptr_t wParam, intptr_t lParam);
    void detach();

    static void applyDarkTitleBar(void* nativeHwnd);
    static void applyFramelessWindowChrome(void* nativeHwnd);

private:
    void registerHotkeys();
    void unregisterHotkeys();
    void registerCustomHotkeys();
    void unregisterCustomHotkeys();

    void* hwnd_ = nullptr;
    MediaCallback onMediaKey_;
    bool hotkeysEnabled_ = true;
    bool hotkeysRegistered_ = false;
    CustomHotkeyBindings customBindings_;
    bool customRegistered_ = false;
};

}  // namespace our::platform
