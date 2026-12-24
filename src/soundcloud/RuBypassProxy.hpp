#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace our::soundcloud {

enum class NetworkMode {
    Auto,
    Bypass,
    Direct,
    CustomProxy,
};

[[nodiscard]] NetworkMode networkModeFromString(std::string_view s);
[[nodiscard]] std::string networkModeToString(NetworkMode mode);

struct NetworkStatus {
    std::string mode = "auto";      // Configured mode
    bool bypassActive = false;      // Whether anti-DPI DoH + SNI split is currently engaged
    bool customProxyActive = false;
    bool checked = false;
    bool soundcloudOk = false;
    bool apiOk = false;
    bool cdnOk = false;
    int latencyMs = 0;
    std::string summary;
};

class RuBypassProxy {
public:
    using StatusCallback = std::function<void(const NetworkStatus&)>;

    RuBypassProxy();
    ~RuBypassProxy();

    RuBypassProxy(const RuBypassProxy&) = delete;
    RuBypassProxy& operator=(const RuBypassProxy&) = delete;

    bool start();
    void stop();

    [[nodiscard]] uint16_t port() const noexcept { return listenPort_.load(); }
    [[nodiscard]] bool isRunning() const noexcept { return running_.load() && listenPort_.load() != 0; }

    void setStatusCallback(StatusCallback cb);
    void configure(NetworkMode mode, std::string customProxy);

    // True when HttpClient should route through our local loopback proxy.
    [[nodiscard]] bool shouldUseProxyForHttp() const noexcept;
    [[nodiscard]] bool isBypassActive() const noexcept { return bypassActive_.load(); }
    [[nodiscard]] NetworkMode mode() const noexcept { return mode_.load(); }
    [[nodiscard]] std::string customProxy() const;
    [[nodiscard]] NetworkStatus status() const;

    // Called when a direct WinHTTP connection/TLS call hits DPI reset/DNS failure/timeout.
    void notifyDirectNetworkFailure(std::string_view host, uint32_t winHttpError);

    // Probes Direct vs Local Bypass connectivity against SoundCloud hosts.
    NetworkStatus runConnectivityCheck();

    // Resolves IPv4 addresses using DNS-over-HTTPS (8.8.8.8 / 1.1.1.1), falling back to system DNS.
    [[nodiscard]] std::vector<std::string> resolveIpv4DoH(std::string_view host);

    // Pure TLS ClientHello SNI offset finder (exposed cleanly for unit testing).
    [[nodiscard]] static size_t findTlsSniSplitOffset(const uint8_t* data, size_t len);

    [[nodiscard]] static bool isSoundCloudDomain(std::string_view host);

private:
    struct DnsCacheEntry {
        std::vector<std::string> ipv4s;
        int64_t expiresEpochSec = 0;
    };

    void acceptLoop();
    void handleClientSocket(uintptr_t clientSockRaw);
    uintptr_t connectTargetSocket(std::string_view host, uint16_t port, bool useBypass);
    uintptr_t connectViaCustomProxy(std::string_view host, uint16_t port);
    void relayTunnel(uintptr_t clientSockRaw, uintptr_t remoteSockRaw, std::string_view host, uint16_t port, bool applySplit);

    std::vector<std::string> queryDoHEndpoint(std::string_view endpointUrl, std::string_view host);
    bool probeUrl(std::string_view url, bool useLocalProxy, int timeoutMs, int* outStatus = nullptr);
    void emitStatusUpdate();

    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    std::atomic<uint16_t> listenPort_{0};
    std::atomic<uintptr_t> listenSock_{~uintptr_t{0}};
    std::atomic<int> activeWorkers_{0};

    std::atomic<NetworkMode> mode_{NetworkMode::Auto};
    std::atomic<bool> bypassActive_{false};
    mutable std::mutex configMutex_;
    std::string customProxy_;
    NetworkStatus lastStatus_;

    StatusCallback statusCb_;
    mutable std::mutex cbMutex_;

    std::mutex sockTrackMutex_;
    std::unordered_set<uintptr_t> openSockets_;

    std::mutex dnsMutex_;
    std::unordered_map<std::string, DnsCacheEntry> dnsCache_;

    void* dohSession_ = nullptr;  // WINHTTP_ACCESS_TYPE_NO_PROXY session for DoH + direct probes
    void* acceptThreadStorage_ = nullptr;
};

}  // namespace our::soundcloud
