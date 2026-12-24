#pragma once

#include "platform/Hotkeys.hpp"

#include <Windows.h>

#include <functional>
#include <memory>
#include <string>

namespace our::platform {

class SmtcController {
public:
    using ActionCallback = std::function<void(MediaAction)>;

    SmtcController();
    ~SmtcController();

    SmtcController(const SmtcController&) = delete;
    SmtcController& operator=(const SmtcController&) = delete;

    bool initialize(HWND hwnd, ActionCallback onAction);
    void shutdown();

    [[nodiscard]] bool isActive() const noexcept;

    void updateMetadata(const std::string& title, const std::string& artist, const std::string& artworkUrl);
    void updatePlaybackStatus(bool playing, bool paused);
    void updateTimeline(double positionSec, double durationSec);
    void clear();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace our::platform
