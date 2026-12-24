#include "platform/DeviceSync.hpp"

#include <nlohmann/json.hpp>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace our::platform {

namespace {

constexpr int kDeviceHttpPort = 57821;
constexpr int kDeviceUdpPort = 47822;
constexpr char kDiscoverPayload[] = "ASWAIN_DISCOVER_V1";

int64_t steadyNowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// Optional diagnostics: when ASWAIN_SYNC_LOG points to a file, discovery/poll/handoff events are
// appended there. Silent and disabled by default.
void syncLog(const std::string& line) {
    static const std::string path = []() {
        const char* p = std::getenv("ASWAIN_SYNC_LOG");
        return p ? std::string(p) : std::string();
    }();
    if (path.empty()) return;
    static std::mutex logMutex;
    std::scoped_lock lock(logMutex);
    if (FILE* f = std::fopen(path.c_str(), "ab")) {
        std::fprintf(f, "%llu %s\n", static_cast<unsigned long long>(steadyNowMs()), line.c_str());
        std::fclose(f);
    }
}

bool ensureWinsock() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, []() {
        WSADATA wsa{};
        ok = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    });
    return ok;
}

void closeSocket(SOCKET& s) {
    if (s != INVALID_SOCKET) {
        closesocket(s);
        s = INVALID_SOCKET;
    }
}

SOCKET connectTcp(const std::string& host, int port, int timeoutMs) {
    if (!ensureWinsock() || host.empty() || port <= 0) {
        return INVALID_SOCKET;
    }
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    const std::string portStr = std::to_string(port);
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return INVALID_SOCKET;
    }
    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(res);
        return INVALID_SOCKET;
    }
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    int rc = connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen));
    freeaddrinfo(res);
    if (rc == SOCKET_ERROR) {
        const int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        fd_set wf;
        fd_set ef;
        FD_ZERO(&wf);
        FD_ZERO(&ef);
        FD_SET(s, &wf);
        FD_SET(s, &ef);
        timeval tv{};
        tv.tv_sec = timeoutMs / 1000;
        tv.tv_usec = (timeoutMs % 1000) * 1000;
        const int sel = select(0, nullptr, &wf, &ef, &tv);
        if (sel <= 0 || FD_ISSET(s, &ef)) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        int soErr = 0;
        int len = sizeof(soErr);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &len);
        if (soErr != 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    }
    nonBlocking = 0;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    const DWORD recvTimeout = static_cast<DWORD>(std::max(500, timeoutMs));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recvTimeout), sizeof(recvTimeout));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&recvTimeout), sizeof(recvTimeout));
    return s;
}

DeviceSyncHttpResult httpRequest(
    const std::string& host,
    int port,
    const std::string& method,
    const std::string& path,
    const std::string& body,
    int timeoutMs = 2500) {
    DeviceSyncHttpResult out;
    SOCKET s = connectTcp(host, port, std::min(timeoutMs, 1800));
    if (s == INVALID_SOCKET) {
        out.error = "connect failed";
        return out;
    }
    std::string req;
    req.reserve(256 + body.size());
    req += method + " " + path + " HTTP/1.1\r\n";
    req += "Host: " + host + ":" + std::to_string(port) + "\r\n";
    req += "Accept: application/json\r\n";
    req += "Connection: close\r\n";
    if (!body.empty() || method == "POST") {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    req += body;

    size_t sent = 0;
    while (sent < req.size()) {
        const int n = send(s, req.data() + sent, static_cast<int>(req.size() - sent), 0);
        if (n <= 0) {
            out.error = "send failed";
            closeSocket(s);
            return out;
        }
        sent += static_cast<size_t>(n);
    }

    std::string raw;
    char buf[4096];
    const int64_t deadline = steadyNowMs() + timeoutMs + 1500;
    bool complete = false;
    while (!complete && steadyNowMs() < deadline) {
        const int n = recv(s, buf, sizeof(buf), 0);
        if (n > 0) {
            raw.append(buf, static_cast<size_t>(n));
            if (raw.size() > 2 * 1024 * 1024) {
                break;
            }
            const size_t headerEnd = raw.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                const std::string headers = raw.substr(0, headerEnd);
                const size_t clPos = headers.find("Content-Length:");
                if (clPos == std::string::npos) {
                    const size_t clPosLower = headers.find("content-length:");
                    if (clPosLower == std::string::npos) {
                        complete = true;
                    }
                }
            }
        } else if (n == 0) {
            break;
        } else {
            const int err = WSAGetLastError();
            if (err == WSAETIMEDOUT || err == WSAEWOULDBLOCK) {
                if (!raw.empty()) break;
            } else {
                break;
            }
        }
    }
    closeSocket(s);

    const size_t headerEnd = raw.find("\r\n\r\n");
    if (headerEnd == std::string::npos) {
        out.error = raw.empty() ? "empty response" : "malformed response";
        return out;
    }
    const std::string headers = raw.substr(0, headerEnd);
    out.body = raw.substr(headerEnd + 4);
    // Decode chunked transfer if the server ever decides to use it.
    const size_t lineEnd = headers.find("\r\n");
    const std::string statusLine = headers.substr(0, lineEnd == std::string::npos ? headers.size() : lineEnd);
    const size_t sp1 = statusLine.find(' ');
    if (sp1 != std::string::npos) {
        out.status = std::atoi(statusLine.c_str() + sp1 + 1);
    }
    out.ok = out.status >= 200 && out.status < 300;
    if (!out.ok) {
        out.error = "HTTP " + std::to_string(out.status);
    }
    return out;
}

std::vector<std::string> localBroadcastTargets() {
    std::vector<std::string> targets;
    targets.push_back("255.255.255.255");
    char host[256]{};
    if (gethostname(host, sizeof(host)) == 0) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* res = nullptr;
        if (getaddrinfo(host, nullptr, &hints, &res) == 0) {
            for (addrinfo* p = res; p; p = p->ai_next) {
                auto* sa = reinterpret_cast<sockaddr_in*>(p->ai_addr);
                const uint32_t addr = ntohl(sa->sin_addr.s_addr);
                const unsigned o1 = (addr >> 24) & 0xFF;
                const unsigned o2 = (addr >> 16) & 0xFF;
                const unsigned o3 = (addr >> 8) & 0xFF;
                if (o1 == 127 || (o1 == 169 && o2 == 254) || o1 == 0) {
                    continue;
                }
                const std::string b = std::to_string(o1) + "." + std::to_string(o2) + "." + std::to_string(o3) + ".255";
                if (std::find(targets.begin(), targets.end(), b) == targets.end()) {
                    targets.push_back(b);
                }
            }
            freeaddrinfo(res);
        }
    }
    return targets;
}

}  // namespace

struct DeviceSync::Impl {
    mutable std::mutex mtx;
    std::string ip;
    int port = 0;
    std::string device;
    std::string forcedHost;
    int forcedPort = kDeviceHttpPort;
    int64_t discoveredAtMs = 0;
    int64_t lastGoodMs = 0;
    int64_t stateStampMs = 0;
    bool hasState = false;
    nlohmann::json lastState = nlohmann::json::object();
    DeviceSyncStatus parsed;

    std::atomic<bool> running{false};
    std::thread discoverThread;
    std::thread pollThread;

    void applyStateJsonLocked(const nlohmann::json& j, int64_t now) {
        if (!j.is_object()) return;
        hasState = true;
        lastState = j;
        stateStampMs = now;
        lastGoodMs = now;
        if (j.contains("device") && j["device"].is_string()) {
            const auto d = j["device"].get<std::string>();
            if (!d.empty()) device = d;
        }
        parsed.remotePlaying = j.value("playing", false);
        parsed.state = j.value("state", std::string("idle"));
        const bool hasTrack = j.value("hasTrack", false) && j.contains("track") && j["track"].is_object();
        parsed.remoteHasTrack = hasTrack;
        if (hasTrack) {
            const auto& t = j["track"];
            parsed.trackId = t.value("id", int64_t{0});
            parsed.trackTitle = t.value("title", std::string{});
            parsed.trackArtist = t.value("artistName", std::string{});
        } else {
            parsed.trackId = 0;
            parsed.trackTitle.clear();
            parsed.trackArtist.clear();
        }
        parsed.durationSec = j.value("durationMs", 0.0) / 1000.0;
        parsed.positionSec = j.value("positionMs", 0.0) / 1000.0;
    }

    void discoverLoop() {
        const char* envHost = std::getenv("ASWAIN_DEVICE_HOST");
        const char* envPort = std::getenv("ASWAIN_DEVICE_PORT");
        if (envHost && *envHost) {
            std::scoped_lock lock(mtx);
            forcedHost = envHost;
            forcedPort = (envPort && std::atoi(envPort) > 0) ? std::atoi(envPort) : kDeviceHttpPort;
            ip = forcedHost;
            port = forcedPort;
            if (device.empty()) device = "Android";
        }
        while (running.load(std::memory_order_relaxed)) {
            if (!forcedHost.empty()) {
                // Explicit endpoint for debugging/adb port-forwarding; no broadcast needed.
                for (int i = 0; i < 20 && running.load(); ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                continue;
            }
            if (!ensureWinsock()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1000));
                continue;
            }
            SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (s != INVALID_SOCKET) {
                BOOL bc = TRUE;
                setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bc), sizeof(bc));
                sockaddr_in local{};
                local.sin_family = AF_INET;
                local.sin_addr.s_addr = htonl(INADDR_ANY);
                local.sin_port = 0;
                bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local));

                const std::string payload(kDiscoverPayload);
                for (const auto& target : localBroadcastTargets()) {
                    sockaddr_in dst{};
                    dst.sin_family = AF_INET;
                    dst.sin_port = htons(kDeviceUdpPort);
                    if (inet_pton(AF_INET, target.c_str(), &dst.sin_addr) == 1) {
                        sendto(s, payload.data(), static_cast<int>(payload.size()), 0,
                               reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
                    }
                }

                const int64_t deadline = steadyNowMs() + 700;
                while (running.load() && steadyNowMs() < deadline) {
                    const int64_t remaining = deadline - steadyNowMs();
                    if (remaining <= 0) break;
                    fd_set rf;
                    FD_ZERO(&rf);
                    FD_SET(s, &rf);
                    timeval tv{};
                    tv.tv_sec = static_cast<long>(remaining / 1000);
                    tv.tv_usec = static_cast<long>((remaining % 1000) * 1000);
                    const int sel = select(0, &rf, nullptr, nullptr, &tv);
                    if (sel <= 0) break;
                    sockaddr_in from{};
                    int fromLen = sizeof(from);
                    char buf[1024]{};
                    const int n = recvfrom(s, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
                    if (n <= 0) continue;
                    try {
                        const auto j = nlohmann::json::parse(std::string(buf, static_cast<size_t>(n)));
                        if (!j.is_object() || j.value("app", std::string{}) != "aswain") continue;
                        const int replyPort = j.value("port", 0);
                        if (replyPort <= 0 || replyPort > 65535) continue;
                        char ipBuf[INET_ADDRSTRLEN]{};
                        inet_ntop(AF_INET, &from.sin_addr, ipBuf, sizeof(ipBuf));
                        const std::string replyDevice = j.value("device", std::string("Android"));
                        std::scoped_lock lock(mtx);
                        ip = ipBuf;
                        port = replyPort;
                        device = replyDevice;
                        discoveredAtMs = steadyNowMs();
                        syncLog("discovered " + ip + ":" + std::to_string(port) + " " + device);
                    } catch (...) {
                    }
                }
                closeSocket(s);
            }
            for (int i = 0; i < 12 && running.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }

    void pollLoop() {
        while (running.load(std::memory_order_relaxed)) {
            std::string host;
            int p = 0;
            {
                std::scoped_lock lock(mtx);
                host = ip;
                p = port;
            }
            if (!host.empty() && p > 0) {
                auto res = httpRequest(host, p, "GET", "/aswain/state", {}, 2200);
                const int64_t now = steadyNowMs();
                bool ok = false;
                if (res.ok) {
                    try {
                        const auto j = nlohmann::json::parse(res.body);
                        if (j.is_object()) {
                            std::scoped_lock lock(mtx);
                            if (ip == host && port == p) {
                                applyStateJsonLocked(j, now);
                                ok = true;
                                syncLog("poll ok ip=" + host + " playing=" + (parsed.remotePlaying ? "1" : "0") +
                                        " state=" + parsed.state + " trackId=" + std::to_string(parsed.trackId) +
                                        " posMs=" + std::to_string(static_cast<long long>(parsed.positionSec * 1000.0)));
                            }
                        }
                    } catch (...) {
                    }
                }
                if (!ok) {
                    std::scoped_lock lock(mtx);
                    if (ip == host && port == p && lastGoodMs > 0 && (now - lastGoodMs) > 6000) {
                        // Keep the last known metadata but mark offline via lastGoodMs age.
                    }
                }
            }
            for (int i = 0; i < 12 && running.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }
};

DeviceSync::DeviceSync() : impl_(std::make_unique<Impl>()) {}

DeviceSync::~DeviceSync() {
    stop();
}

void DeviceSync::start() {
    if (impl_->running.exchange(true)) return;
    impl_->discoverThread = std::thread([this]() { impl_->discoverLoop(); });
    impl_->pollThread = std::thread([this]() { impl_->pollLoop(); });
}

void DeviceSync::stop() {
    if (!impl_->running.exchange(false)) return;
    if (impl_->discoverThread.joinable()) impl_->discoverThread.join();
    if (impl_->pollThread.joinable()) impl_->pollThread.join();
}

DeviceSyncStatus DeviceSync::status() const {
    std::scoped_lock lock(impl_->mtx);
    DeviceSyncStatus out = impl_->parsed;
    out.device = impl_->device;
    out.ip = impl_->ip;
    out.port = impl_->port;
    const int64_t now = steadyNowMs();
    const bool freshGood = impl_->lastGoodMs > 0 && (now - impl_->lastGoodMs) < 7500;
    const bool freshDiscovery = impl_->discoveredAtMs > 0 && (now - impl_->discoveredAtMs) < 8000;
    out.online = !impl_->ip.empty() && impl_->port > 0 && (freshGood || (freshDiscovery && impl_->forcedHost.empty()));
    if (!impl_->hasState) {
        out.remotePlaying = false;
        out.remoteHasTrack = false;
    }
    if (out.remotePlaying) {
        // Extrapolate the position between 1.2 s polls so a takeover starts where the phone really is.
        out.positionSec += static_cast<double>(std::max<int64_t>(0, now - impl_->stateStampMs)) / 1000.0;
        if (out.durationSec > 0.5) {
            out.positionSec = std::min(out.positionSec, std::max(0.0, out.durationSec - 0.2));
        }
    }
    out.positionSec = std::max(0.0, out.positionSec);
    return out;
}

nlohmann::json DeviceSync::fetchStateJson() {
    std::string host;
    int p = 0;
    {
        std::scoped_lock lock(impl_->mtx);
        host = impl_->ip;
        p = impl_->port;
    }
    if (host.empty() || p <= 0) return nlohmann::json();
    auto res = httpRequest(host, p, "GET", "/aswain/state", {}, 2500);
    syncLog("fetchState -> status=" + std::to_string(res.status) +
            (res.ok ? "" : (" err=" + res.error)) + " host=" + host + ":" + std::to_string(p));
    if (!res.ok) return nlohmann::json();
    try {
        auto j = nlohmann::json::parse(res.body);
        if (!j.is_object()) return nlohmann::json();
        const int64_t now = steadyNowMs();
        std::scoped_lock lock(impl_->mtx);
        if (impl_->ip == host && impl_->port == p) {
            impl_->applyStateJsonLocked(j, now);
        }
        return j;
    } catch (...) {
        return nlohmann::json();
    }
}

DeviceSyncHttpResult DeviceSync::post(const std::string& path, const std::string& body) {
    std::string host;
    int p = 0;
    {
        std::scoped_lock lock(impl_->mtx);
        host = impl_->ip;
        p = impl_->port;
    }
    if (host.empty() || p <= 0) {
        DeviceSyncHttpResult out;
        out.error = "device not found";
        return out;
    }
    auto res = httpRequest(host, p, "POST", path, body, 3000);
    syncLog("post " + path + " -> status=" + std::to_string(res.status) +
            (res.ok ? "" : (" err=" + res.error)) +
            " body=" + res.body.substr(0, 240));
    if (res.ok) {
        try {
            auto j = nlohmann::json::parse(res.body);
            if (j.is_object() && j.contains("playing") && j.contains("track")) {
                const int64_t now = steadyNowMs();
                std::scoped_lock lock(impl_->mtx);
                if (impl_->ip == host && impl_->port == p) {
                    impl_->applyStateJsonLocked(j, now);
                }
            }
        } catch (...) {
        }
    }
    return res;
}

}  // namespace our::platform
