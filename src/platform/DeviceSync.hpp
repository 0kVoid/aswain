#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace our::platform {

struct DeviceSyncStatus {
    bool online = false;
    std::string device;
    std::string ip;
    int port = 0;
    bool remotePlaying = false;
    bool remoteHasTrack = false;
    std::string state = "idle";
    int64_t trackId = 0;
    std::string trackTitle;
    std::string trackArtist;
    double positionSec = 0.0;
    double durationSec = 0.0;
};

struct DeviceSyncHttpResult {
    bool ok = false;
    int status = 0;
    std::string body;
    std::string error;
};

/**
 * Discovers the aswain Android app on the local network (UDP broadcast query -> JSON reply),
 * polls its playback state and issues pause / handoff commands over plain HTTP.
 * All network IO happens on background threads; synchronous helpers are safe to call from
 * AppController worker tasks.
 */
class DeviceSync {
public:
    DeviceSync();
    ~DeviceSync();

    DeviceSync(const DeviceSync&) = delete;
    DeviceSync& operator=(const DeviceSync&) = delete;

    void start();
    void stop();

    [[nodiscard]] DeviceSyncStatus status() const;

    /** Issues GET /aswain/state and updates the cached state. Empty json when offline. */
    [[nodiscard]] nlohmann::json fetchStateJson();

    /** Issues POST <path> to the discovered device. */
    [[nodiscard]] DeviceSyncHttpResult post(const std::string& path, const std::string& body);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace our::platform
