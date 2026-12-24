#include "platform/DiscordRpc.hpp"

#include "core/JsonModels.hpp"

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace our::platform {

namespace {

constexpr uint32_t kOpHandshake = 0;
constexpr uint32_t kOpFrame = 1;
constexpr uint32_t kOpClose = 2;

std::string fitDiscordField(std::string s, size_t maxBytes = 120) {
    if (s.empty()) {
        return {};
    }
    if (s.size() < 2) {
        s.push_back(' ');
    }
    if (s.size() <= maxBytes) {
        return s;
    }
    size_t cut = maxBytes - 3;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    s.resize(cut);
    s += "...";
    return s;
}

}  // namespace

DiscordRpc::DiscordRpc() {
    pipeHandle_ = INVALID_HANDLE_VALUE;
    worker_ = std::thread([this]() { workerLoop(); });
}

DiscordRpc::~DiscordRpc() {
    stop_.store(true);
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    disconnectPipe();
}

void DiscordRpc::setEnabled(bool enabled) {
    {
        std::scoped_lock lock(mutex_);
        if (enabled_ == enabled) {
            return;
        }
        enabled_ = enabled;
        dirty_ = true;
    }
    cv_.notify_one();
}

void DiscordRpc::setClientId(std::string clientId) {
    if (clientId.empty()) {
        return;
    }
    {
        std::scoped_lock lock(mutex_);
        if (clientId_ == clientId) {
            return;
        }
        clientId_ = std::move(clientId);
        dirty_ = true;
    }
    cv_.notify_one();
}

void DiscordRpc::updateActivity(const DiscordPresenceState& state) {
    {
        std::scoped_lock lock(mutex_);
        desiredState_ = state;
        dirty_ = true;
    }
    cv_.notify_one();
}

void DiscordRpc::clearActivity() {
    updateActivity(DiscordPresenceState{});
}

void DiscordRpc::workerLoop() {
    while (!stop_.load()) {
        DiscordPresenceState stateCopy;
        bool enabledCopy = false;
        std::string clientCopy;
        {
            std::unique_lock lock(mutex_);
            cv_.wait_for(lock, std::chrono::seconds(5), [this]() {
                return stop_.load() || dirty_;
            });
            if (stop_.load()) {
                break;
            }
            if (!dirty_) {
                continue;
            }
            stateCopy = desiredState_;
            enabledCopy = enabled_;
            clientCopy = clientId_;
            dirty_ = false;
        }

        if (!enabledCopy || !stateCopy.active) {
            if (handshaked_) {
                if (sendActivityFrame(DiscordPresenceState{}, false)) {
                    // Give Discord IPC a brief moment to read the clear frame before pipe teardown
                    if (!enabledCopy && pipeHandle_ != nullptr) {
                        FlushFileBuffers(static_cast<HANDLE>(pipeHandle_));
                        Sleep(60);
                        uint32_t ackOp = 0;
                        std::string ackPayload;
                        DWORD avail = 0;
                        if (PeekNamedPipe(static_cast<HANDLE>(pipeHandle_), nullptr, 0, nullptr, &avail, nullptr) && avail >= 8) {
                            readFrame(ackOp, ackPayload);
                        }
                    }
                }
                if (!enabledCopy) {
                    disconnectPipe();
                }
            } else if (!enabledCopy) {
                disconnectPipe();
            }
            continue;
        }

        if (clientCopy != activeClientId_) {
            disconnectPipe();
        }

        if (!handshaked_) {
            activeClientId_ = clientCopy;
            if (!connectAndHandshake()) {
                continue;
            }
        }

        if (!sendActivityFrame(stateCopy, true)) {
            disconnectPipe();
            // Retry once if Discord pipe restarted
            if (connectAndHandshake()) {
                sendActivityFrame(stateCopy, true);
            }
        }
    }

    if (handshaked_) {
        sendActivityFrame(DiscordPresenceState{}, false);
    }
    disconnectPipe();
}

bool DiscordRpc::connectAndHandshake() {
    disconnectPipe();
    if (activeClientId_.empty()) {
        return false;
    }

    for (int i = 0; i < 10; ++i) {
        const std::wstring pipeName = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
        HANDLE h = CreateFileW(
            pipeName.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            pipeHandle_ = h;
            break;
        }
    }

    if (pipeHandle_ == INVALID_HANDLE_VALUE) {
        return false;
    }

    const nlohmann::json hs{
        {"v", 1},
        {"client_id", activeClientId_},
    };
    if (!writeFrame(kOpHandshake, core::safeJsonDump(hs))) {
        disconnectPipe();
        return false;
    }

    uint32_t op = 0;
    std::string reply;
    if (!readFrame(op, reply) || op == kOpClose) {
        disconnectPipe();
        return false;
    }
    handshaked_ = true;
    return true;
}

void DiscordRpc::disconnectPipe() {
    handshaked_ = false;
    if (pipeHandle_ != INVALID_HANDLE_VALUE && pipeHandle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(pipeHandle_));
    }
    pipeHandle_ = INVALID_HANDLE_VALUE;
}

bool DiscordRpc::writeFrame(uint32_t opcode, const std::string& jsonPayload) {
    if (pipeHandle_ == INVALID_HANDLE_VALUE) {
        return false;
    }
    const uint32_t len = static_cast<uint32_t>(jsonPayload.size());
    std::string buf(8 + len, '\0');
    std::memcpy(buf.data(), &opcode, 4);
    std::memcpy(buf.data() + 4, &len, 4);
    if (len > 0) {
        std::memcpy(buf.data() + 8, jsonPayload.data(), len);
    }

    DWORD written = 0;
    return WriteFile(
               static_cast<HANDLE>(pipeHandle_),
               buf.data(),
               static_cast<DWORD>(buf.size()),
               &written,
               nullptr) != FALSE &&
           written == buf.size();
}

bool DiscordRpc::readFrame(uint32_t& outOpcode, std::string& outPayload) {
    if (pipeHandle_ == INVALID_HANDLE_VALUE) {
        return false;
    }
    uint8_t header[8]{};
    DWORD readBytes = 0;
    if (!ReadFile(static_cast<HANDLE>(pipeHandle_), header, 8, &readBytes, nullptr) || readBytes != 8) {
        return false;
    }
    uint32_t len = 0;
    std::memcpy(&outOpcode, header, 4);
    std::memcpy(&len, header + 4, 4);
    if (len > 1024 * 256) {
        return false;
    }
    outPayload.resize(len);
    size_t total = 0;
    while (total < len) {
        DWORD chunk = 0;
        if (!ReadFile(
                static_cast<HANDLE>(pipeHandle_),
                outPayload.data() + total,
                static_cast<DWORD>(len - total),
                &chunk,
                nullptr) ||
            chunk == 0) {
            return false;
        }
        total += chunk;
    }
    return true;
}

bool DiscordRpc::sendActivityFrame(const DiscordPresenceState& state, bool enabled) {
    const DWORD pid = GetCurrentProcessId();
    static std::atomic<uint64_t> nonceSeq{1};
    const std::string nonce = "sc-" + std::to_string(nonceSeq.fetch_add(1));

    nlohmann::json payload;
    if (!enabled || !state.active) {
        payload = {
            {"cmd", "SET_ACTIVITY"},
            {"args", {{"pid", pid}, {"activity", nullptr}}},
            {"nonce", nonce},
        };
    } else if (state.hasTrack && !state.title.empty() && !(state.paused && state.preferMenuContext)) {
        std::string subLine = state.artist.empty() ? "aswain" : state.artist;
        if (state.paused) {
            subLine = "Пауза · " + subLine;
        }

        nlohmann::json activity{
            {"type", 2},  // Listening
            {"details", fitDiscordField(state.title)},
            {"state", fitDiscordField(subLine)},
        };

        if (state.playing && !state.paused && state.durationMs > 0) {
            const auto nowSec = std::chrono::duration_cast<std::chrono::seconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
            const int64_t startSec = nowSec - (state.positionMs / 1000);
            const int64_t endSec = startSec + (state.durationMs / 1000);
            activity["timestamps"] = {
                {"start", startSec},
                {"end", endSec},
            };
        }

        nlohmann::json assets{
            {"small_image", "https://github.com/0kVoid/aswain/blob/main/ico/aswain-256.png?raw=true"},
            {"small_text", fitDiscordField(state.paused ? "На паузе" : (state.viewDetails.empty() ? "aswain" : ("aswain · " + state.viewDetails)))},
        };
        if (state.artworkUrl.rfind("http", 0) == 0) {
            assets["large_image"] = state.artworkUrl;
            assets["large_text"] = fitDiscordField(
                !state.contextTitle.empty()
                    ? state.contextTitle
                    : (state.viewDetails.empty() ? "aswain" : state.viewDetails));
        } else {
            assets["large_image"] = "https://github.com/0kVoid/aswain/blob/main/ico/aswain-256.png?raw=true";
            assets["large_text"] = fitDiscordField(!state.contextTitle.empty() ? state.contextTitle : "aswain");
        }
        activity["assets"] = std::move(assets);

        if (state.permalinkUrl.rfind("https://", 0) == 0) {
            activity["buttons"] = nlohmann::json::array({
                {{"label", "Открыть в aswain"}, {"url", state.permalinkUrl}},
            });
        }

        payload = {
            {"cmd", "SET_ACTIVITY"},
            {"args", {{"pid", pid}, {"activity", std::move(activity)}}},
            {"nonce", nonce},
        };
    } else {
        // PreMiD-style browsing presence when paused/idle in main menu, settings, wave, mix lab, etc.
        const std::string details = state.viewDetails.empty() ? "В главном меню" : state.viewDetails;
        std::string viewSub = state.viewState.empty() ? "Обзор и миксы" : state.viewState;
        if (state.paused && state.hasTrack && !state.title.empty()) {
            viewSub = "На паузе: " + state.title;
            if (!state.artist.empty()) {
                viewSub += " — " + state.artist;
            }
        }
        const bool hasTrackArt = state.paused && state.hasTrack && state.artworkUrl.rfind("http", 0) == 0;
        nlohmann::json assets{
            {"large_image", hasTrackArt ? state.artworkUrl : "https://github.com/0kVoid/aswain/blob/main/ico/aswain-256.png?raw=true"},
            {"large_text", (state.paused && !state.contextTitle.empty()) ? fitDiscordField(state.contextTitle) : "aswain Desktop"},
        };
        if (hasTrackArt) {
            assets["small_image"] = "https://github.com/0kVoid/aswain/blob/main/ico/aswain-256.png?raw=true";
            assets["small_text"] = "На паузе";
        }
        nlohmann::json activity{
            {"type", 0},  // Playing / Browsing aswain
            {"details", fitDiscordField(details)},
            {"state", fitDiscordField(viewSub)},
            {"assets", std::move(assets)},
        };
        if (state.sessionStartEpochSec > 0) {
            activity["timestamps"] = {
                {"start", state.sessionStartEpochSec},
            };
        }

        payload = {
            {"cmd", "SET_ACTIVITY"},
            {"args", {{"pid", pid}, {"activity", std::move(activity)}}},
            {"nonce", nonce},
        };
    }

    if (!writeFrame(kOpFrame, core::safeJsonDump(payload))) {
        return false;
    }

    // Drain reply frame non-blocking if available
    DWORD avail = 0;
    if (PeekNamedPipe(static_cast<HANDLE>(pipeHandle_), nullptr, 0, nullptr, &avail, nullptr) && avail >= 8) {
        uint32_t op = 0;
        std::string tmp;
        readFrame(op, tmp);
    }
    return true;
}

}  // namespace our::platform
