#include "soundcloud/RuBypassProxy.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <thread>

namespace our::soundcloud {

namespace {

constexpr wchar_t kBypassUa[] =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    L"(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

std::wstring utf8ToWideLocal(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool hostMatchesSuffix(std::string_view lowerHost, std::string_view suffix) {
    if (lowerHost == suffix) return true;
    if (lowerHost.size() > suffix.size() + 1) {
        const size_t pos = lowerHost.size() - suffix.size();
        return lowerHost[pos - 1] == '.' && lowerHost.substr(pos) == suffix;
    }
    return false;
}

std::string urlEncodeSimple(std::string_view s) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0x0F]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

int64_t nowEpochSec() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool sendAll(SOCKET s, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const int n = ::send(s, data + sent, static_cast<int>(len - sent), 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool connectWithTimeout(SOCKET s, const sockaddr* addr, int addrLen, int timeoutMs) {
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    const int rc = ::connect(s, addr, addrLen);
    bool ok = (rc == 0);
    if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set wfds, efds;
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        FD_SET(s, &wfds);
        FD_SET(s, &efds);
        timeval tv{};
        tv.tv_sec = timeoutMs / 1000;
        tv.tv_usec = (timeoutMs % 1000) * 1000;
        if (::select(0, nullptr, &wfds, &efds, &tv) > 0 && FD_ISSET(s, &wfds) && !FD_ISSET(s, &efds)) {
            int soErr = 0;
            int soLen = sizeof(soErr);
            if (::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soLen) == 0 && soErr == 0) {
                ok = true;
            }
        }
    }
    u_long blocking = 0;
    ioctlsocket(s, FIONBIO, &blocking);
    return ok;
}

std::pair<std::string, uint16_t> parseHostPort(std::string_view hp, uint16_t defaultPort) {
    std::string s(hp);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (const auto schemePos = s.find("://"); schemePos != std::string::npos) {
        s = s.substr(schemePos + 3);
    }
    if (const auto slashPos = s.find('/'); slashPos != std::string::npos) {
        s = s.substr(0, slashPos);
    }
    if (!s.empty() && s.front() == '[') {
        const auto close = s.find(']');
        if (close != std::string::npos) {
            std::string h = s.substr(1, close - 1);
            uint16_t p = defaultPort;
            if (close + 1 < s.size() && s[close + 1] == ':') {
                const int parsed = std::atoi(s.substr(close + 2).c_str());
                if (parsed > 0 && parsed <= 65535) p = static_cast<uint16_t>(parsed);
            }
            return {h, p};
        }
    }
    const auto colon = s.rfind(':');
    if (colon != std::string::npos) {
        const int parsed = std::atoi(s.substr(colon + 1).c_str());
        if (parsed > 0 && parsed <= 65535) {
            return {s.substr(0, colon), static_cast<uint16_t>(parsed)};
        }
    }
    return {s, defaultPort};
}

}  // namespace

NetworkMode networkModeFromString(std::string_view s) {
    if (s == "bypass") return NetworkMode::Bypass;
    if (s == "direct") return NetworkMode::Direct;
    if (s == "custom") return NetworkMode::CustomProxy;
    return NetworkMode::Auto;
}

std::string networkModeToString(NetworkMode mode) {
    switch (mode) {
        case NetworkMode::Bypass: return "bypass";
        case NetworkMode::Direct: return "direct";
        case NetworkMode::CustomProxy: return "custom";
        default: return "auto";
    }
}

RuBypassProxy::RuBypassProxy() {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    HINTERNET doh = WinHttpOpen(
        kBypassUa,
        WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (doh) {
        WinHttpSetTimeouts(doh, 3000, 3500, 4000, 5000);
        DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(doh, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));
    }
    dohSession_ = doh;
    lastStatus_.mode = "auto";
}

RuBypassProxy::~RuBypassProxy() {
    stop();
    if (dohSession_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(dohSession_));
        dohSession_ = nullptr;
    }
    WSACleanup();
}

bool RuBypassProxy::start() {
    if (running_.load()) {
        return true;
    }

    SOCKET ls = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;  // Ephemeral port

    if (::bind(ls, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        ::closesocket(ls);
        return false;
    }
    if (::listen(ls, 64) == SOCKET_ERROR) {
        ::closesocket(ls);
        return false;
    }

    sockaddr_in assigned{};
    int len = sizeof(assigned);
    if (::getsockname(ls, reinterpret_cast<sockaddr*>(&assigned), &len) == SOCKET_ERROR) {
        ::closesocket(ls);
        return false;
    }

    listenSock_.store(static_cast<uintptr_t>(ls));
    listenPort_.store(ntohs(assigned.sin_port));
    stopRequested_.store(false);
    running_.store(true);

    auto* thr = new std::thread([this]() { acceptLoop(); });
    acceptThreadStorage_ = thr;
    return true;
}

void RuBypassProxy::stop() {
    stopRequested_.store(true);
    running_.store(false);

    const uintptr_t ls = listenSock_.exchange(static_cast<uintptr_t>(INVALID_SOCKET));
    if (ls != static_cast<uintptr_t>(INVALID_SOCKET)) {
        ::closesocket(static_cast<SOCKET>(ls));
    }

    {
        std::scoped_lock lock(sockTrackMutex_);
        for (uintptr_t raw : openSockets_) {
            ::shutdown(static_cast<SOCKET>(raw), SD_BOTH);
            ::closesocket(static_cast<SOCKET>(raw));
        }
    }

    if (acceptThreadStorage_) {
        auto* thr = static_cast<std::thread*>(acceptThreadStorage_);
        if (thr->joinable()) {
            thr->join();
        }
        delete thr;
        acceptThreadStorage_ = nullptr;
    }

    for (int i = 0; i < 200 && activeWorkers_.load() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void RuBypassProxy::setStatusCallback(StatusCallback cb) {
    std::scoped_lock lock(cbMutex_);
    statusCb_ = std::move(cb);
}

void RuBypassProxy::configure(NetworkMode mode, std::string customProxy) {
    mode_.store(mode);
    {
        std::scoped_lock lock(configMutex_);
        customProxy_ = std::move(customProxy);
        lastStatus_.mode = networkModeToString(mode);
        lastStatus_.customProxyActive = (mode == NetworkMode::CustomProxy && !customProxy_.empty());
    }

    if (mode == NetworkMode::Bypass) {
        bypassActive_.store(true);
    } else if (mode == NetworkMode::Direct || mode == NetworkMode::CustomProxy) {
        bypassActive_.store(false);
    }

    {
        std::scoped_lock lock(configMutex_);
        lastStatus_.bypassActive = bypassActive_.load();
    }
    emitStatusUpdate();
}

bool RuBypassProxy::shouldUseProxyForHttp() const noexcept {
    if (!isRunning()) return false;
    const auto m = mode_.load();
    if (m == NetworkMode::Direct) return false;
    if (m == NetworkMode::Bypass || m == NetworkMode::CustomProxy) return true;
    return bypassActive_.load();
}

std::string RuBypassProxy::customProxy() const {
    std::scoped_lock lock(configMutex_);
    return customProxy_;
}

NetworkStatus RuBypassProxy::status() const {
    std::scoped_lock lock(configMutex_);
    return lastStatus_;
}

void RuBypassProxy::emitStatusUpdate() {
    StatusCallback cb;
    NetworkStatus snap;
    {
        std::scoped_lock lock(cbMutex_);
        cb = statusCb_;
    }
    if (cb) {
        {
            std::scoped_lock lock(configMutex_);
            lastStatus_.bypassActive = bypassActive_.load();
            snap = lastStatus_;
        }
        cb(snap);
    }
}

void RuBypassProxy::notifyDirectNetworkFailure(std::string_view host, uint32_t /*winHttpError*/) {
    if (mode_.load() != NetworkMode::Auto) {
        return;
    }
    if (!isSoundCloudDomain(host)) {
        return;
    }
    const bool wasActive = bypassActive_.exchange(true);
    if (!wasActive) {
        {
            std::scoped_lock lock(configMutex_);
            lastStatus_.bypassActive = true;
            lastStatus_.summary = "RU Auto-Bypass enabled (DoH + SNI Split)";
        }
        emitStatusUpdate();
    }
}

bool RuBypassProxy::isSoundCloudDomain(std::string_view host) {
    const std::string h = toLowerAscii(host);
    return hostMatchesSuffix(h, "soundcloud.com") ||
           hostMatchesSuffix(h, "sndcdn.com") ||
           hostMatchesSuffix(h, "soundcloud.cloud") ||
           hostMatchesSuffix(h, "cloudfront.net") ||
           hostMatchesSuffix(h, "datadome.co") ||
           hostMatchesSuffix(h, "captcha-delivery.com");
}

size_t RuBypassProxy::findTlsSniSplitOffset(const uint8_t* data, size_t len) {
    // TLS record header: [0x16 ContentType][0x03, 0x01..0x04 Version][2-byte Length]
    if (!data || len < 44 || data[0] != 0x16 || data[5] != 0x01) {
        return len > 24 ? 12 : (len > 4 ? 2 : 0);
    }
    size_t pos = 5;  // start of Handshake
    pos += 4;        // handshake type(1) + length(3)
    pos += 2 + 32;   // client version(2) + random(32)
    if (pos >= len) return 12;
    const size_t sidLen = data[pos];
    pos += 1 + sidLen;
    if (pos + 2 > len) return 12;
    const size_t csLen = (static_cast<size_t>(data[pos]) << 8) | data[pos + 1];
    pos += 2 + csLen;
    if (pos + 1 > len) return 12;
    const size_t compLen = data[pos];
    pos += 1 + compLen;
    if (pos + 2 > len) return 12;
    const size_t extEnd = std::min(len, pos + 2 + ((static_cast<size_t>(data[pos]) << 8) | data[pos + 1]));
    pos += 2;
    while (pos + 4 <= extEnd) {
        const uint16_t extType = (static_cast<uint16_t>(data[pos]) << 8) | data[pos + 1];
        const uint16_t extLen = (static_cast<uint16_t>(data[pos + 2]) << 8) | data[pos + 3];
        pos += 4;
        if (extType == 0x0000 && pos + 5 <= extEnd && pos + extLen <= extEnd) {
            // server_name list -> return middle of the SNI hostname
            const size_t nameStart = pos + 5;
            const size_t nameLen = (pos + extLen > nameStart) ? (pos + extLen - nameStart) : 0;
            if (nameLen >= 4) {
                return nameStart + nameLen / 2;
            }
            return std::min(len - 1, pos + 3);
        }
        pos += extLen;
    }
    return len > 40 ? 20 : len / 2;
}

std::vector<std::string> RuBypassProxy::queryDoHEndpoint(std::string_view endpointUrl, std::string_view host) {
    std::vector<std::string> ips;
    if (!dohSession_) {
        return ips;
    }
    const std::wstring wUrl = utf8ToWideLocal(endpointUrl);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &uc)) {
        return ips;
    }
    std::wstring dohHost(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    path += L"?name=" + utf8ToWideLocal(urlEncodeSimple(host)) + L"&type=A";

    HINTERNET hConn = WinHttpConnect(static_cast<HINTERNET>(dohSession_), dohHost.c_str(), uc.nPort, 0);
    if (!hConn) return ips;

    HINTERNET hReq = WinHttpOpenRequest(
        hConn,
        L"GET",
        path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        return ips;
    }

    const wchar_t* hdr = L"Accept: application/dns-json\r\n";
    WinHttpAddRequestHeaders(hReq, hdr, static_cast<DWORD>(wcslen(hdr)), WINHTTP_ADDREQ_FLAG_ADD);

    std::string body;
    if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hReq, nullptr)) {
        char buf[8192];
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
            DWORD rd = 0;
            const DWORD want = avail > sizeof(buf) ? static_cast<DWORD>(sizeof(buf)) : avail;
            if (!WinHttpReadData(hReq, buf, want, &rd) || rd == 0) break;
            body.append(buf, rd);
        }
    }
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);

    try {
        const auto j = nlohmann::json::parse(body);
        if (j.is_object() && j.contains("Answer") && j["Answer"].is_array()) {
            for (const auto& ans : j["Answer"]) {
                if (ans.is_object() && ans.value("type", 0) == 1) {
                    const std::string ip = ans.value("data", "");
                    in_addr test{};
                    if (!ip.empty() && ::inet_pton(AF_INET, ip.c_str(), &test) == 1) {
                        ips.push_back(ip);
                    }
                }
            }
        }
    } catch (...) {
    }
    return ips;
}

std::vector<std::string> RuBypassProxy::resolveIpv4DoH(std::string_view host) {
    const std::string key = toLowerAscii(host);
    if (key.empty()) return {};

    // Already IPv4?
    in_addr directAddr{};
    if (::inet_pton(AF_INET, key.c_str(), &directAddr) == 1) {
        return {key};
    }

    const int64_t now = nowEpochSec();
    {
        std::scoped_lock lock(dnsMutex_);
        auto it = dnsCache_.find(key);
        if (it != dnsCache_.end() && it->second.expiresEpochSec > now && !it->second.ipv4s.empty()) {
            return it->second.ipv4s;
        }
    }

    auto ips = queryDoHEndpoint("https://8.8.8.8/resolve", key);
    if (ips.empty()) {
        ips = queryDoHEndpoint("https://1.1.1.1/dns-query", key);
    }
    if (ips.empty()) {
        // System DNS fallback
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (::getaddrinfo(key.c_str(), nullptr, &hints, &res) == 0 && res) {
            for (addrinfo* p = res; p; p = p->ai_next) {
                if (p->ai_family == AF_INET && p->ai_addr) {
                    char buf[64]{};
                    auto* sin = reinterpret_cast<sockaddr_in*>(p->ai_addr);
                    if (::inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
                        ips.emplace_back(buf);
                    }
                }
            }
            ::freeaddrinfo(res);
        }
    }

    if (!ips.empty()) {
        std::scoped_lock lock(dnsMutex_);
        dnsCache_[key] = DnsCacheEntry{ips, now + 300};
    }
    return ips;
}

bool RuBypassProxy::probeUrl(std::string_view url, bool useLocalProxy, int timeoutMs, int* outStatus) {
    if (outStatus) *outStatus = 0;
    std::wstring proxyName;
    DWORD accessType = WINHTTP_ACCESS_TYPE_NO_PROXY;
    if (useLocalProxy && isRunning()) {
        proxyName = L"http=127.0.0.1:" + std::to_wstring(port()) + L";https=127.0.0.1:" + std::to_wstring(port());
        accessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
    }

    HINTERNET hSess = WinHttpOpen(
        kBypassUa,
        accessType,
        proxyName.empty() ? WINHTTP_NO_PROXY_NAME : proxyName.c_str(),
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSess) return false;

    WinHttpSetTimeouts(hSess, timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    const std::wstring wUrl = utf8ToWideLocal(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &uc)) {
        WinHttpCloseHandle(hSess);
        return false;
    }

    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path = (uc.lpszUrlPath && uc.dwUrlPathLength > 0)
                             ? std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength)
                             : L"/";
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }

    bool ok = false;
    if (HINTERNET hConn = WinHttpConnect(hSess, host.c_str(), uc.nPort, 0)) {
        const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        if (HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags)) {
            if (WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hReq, nullptr)) {
                DWORD status = 0;
                DWORD sz = sizeof(status);
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                if (outStatus) *outStatus = static_cast<int>(status);
                ok = (status > 0 && status < 500);
            }
            WinHttpCloseHandle(hReq);
        }
        WinHttpCloseHandle(hConn);
    }
    WinHttpCloseHandle(hSess);
    return ok;
}

NetworkStatus RuBypassProxy::runConnectivityCheck() {
    const auto t0 = std::chrono::steady_clock::now();
    const NetworkMode m = mode_.load();

    NetworkStatus res;
    res.mode = networkModeToString(m);
    res.customProxyActive = (m == NetworkMode::CustomProxy && !customProxy().empty());
    res.checked = true;

    auto runSuite = [this](bool viaProxy, NetworkStatus& out) {
        int s1 = 0, s2 = 0, s3 = 0;
        out.soundcloudOk = probeUrl("https://soundcloud.com/robots.txt", viaProxy, 3500, &s1);
        out.apiOk = probeUrl("https://api-v2.soundcloud.com/charts?kind=trending&genre=soundcloud%3Agenres%3Aall-music&limit=1", viaProxy, 4000, &s2);
        out.cdnOk = probeUrl("https://a-v2.sndcdn.com/", viaProxy, 3500, &s3) || (s3 > 0);
        return out.soundcloudOk && out.apiOk;
    };

    if (m == NetworkMode::Direct) {
        bypassActive_.store(false);
        runSuite(false, res);
    } else if (m == NetworkMode::Bypass) {
        bypassActive_.store(true);
        runSuite(true, res);
    } else if (m == NetworkMode::CustomProxy) {
        bypassActive_.store(false);
        runSuite(true, res);
    } else {
        // Auto: try Direct first (fast path); if blocked/reset, engage bypass automatically and verify
        if (!runSuite(false, res)) {
            bypassActive_.store(true);
            runSuite(true, res);
        } else {
            bypassActive_.store(false);
        }
    }

    res.bypassActive = bypassActive_.load();
    const auto t1 = std::chrono::steady_clock::now();
    res.latencyMs = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count());

    if (res.customProxyActive) {
        res.summary = (res.soundcloudOk && res.apiOk) ? "Custom proxy OK" : "Custom proxy unreachable";
    } else if (res.bypassActive) {
        res.summary = (res.soundcloudOk && res.apiOk) ? "RU Auto-Bypass (DoH + SNI Split)" : "Bypass active (check ISP/proxy)";
    } else {
        res.summary = (res.soundcloudOk && res.apiOk) ? "Direct connection OK" : "Direct connection blocked";
    }

    {
        std::scoped_lock lock(configMutex_);
        lastStatus_ = res;
    }
    emitStatusUpdate();
    return res;
}

void RuBypassProxy::acceptLoop() {
    while (!stopRequested_.load()) {
        const uintptr_t lsRaw = listenSock_.load();
        if (lsRaw == static_cast<uintptr_t>(INVALID_SOCKET)) {
            break;
        }
        SOCKET cs = ::accept(static_cast<SOCKET>(lsRaw), nullptr, nullptr);
        if (cs == INVALID_SOCKET) {
            if (stopRequested_.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        activeWorkers_.fetch_add(1);
        std::thread([this, sockRaw = static_cast<uintptr_t>(cs)]() {
            handleClientSocket(sockRaw);
            activeWorkers_.fetch_sub(1);
        }).detach();
    }
}

uintptr_t RuBypassProxy::connectViaCustomProxy(std::string_view host, uint16_t port) {
    const auto [pHost, pPort] = parseHostPort(customProxy(), 8080);
    if (pHost.empty()) {
        return static_cast<uintptr_t>(INVALID_SOCKET);
    }

    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    const std::string portStr = std::to_string(pPort);
    addrinfo* res = nullptr;
    if (::getaddrinfo(pHost.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return static_cast<uintptr_t>(INVALID_SOCKET);
    }

    SOCKET rs = INVALID_SOCKET;
    for (addrinfo* p = res; p; p = p->ai_next) {
        rs = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (rs == INVALID_SOCKET) continue;
        if (connectWithTimeout(rs, p->ai_addr, static_cast<int>(p->ai_addrlen), 3000)) {
            DWORD tv = 5000;
            ::setsockopt(rs, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
            ::setsockopt(rs, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
            break;
        }
        ::closesocket(rs);
        rs = INVALID_SOCKET;
    }
    ::freeaddrinfo(res);
    if (rs == INVALID_SOCKET) {
        return static_cast<uintptr_t>(INVALID_SOCKET);
    }

    const std::string req =
        "CONNECT " + std::string(host) + ":" + std::to_string(port) + " HTTP/1.1\r\n" +
        "Host: " + std::string(host) + ":" + std::to_string(port) + "\r\n\r\n";
    if (!sendAll(rs, req.data(), req.size())) {
        ::closesocket(rs);
        return static_cast<uintptr_t>(INVALID_SOCKET);
    }

    char reply[1024]{};
    const int rd = ::recv(rs, reply, sizeof(reply) - 1, 0);
    if (rd <= 0 || std::string_view(reply, static_cast<size_t>(rd)).find(" 200 ") == std::string_view::npos) {
        ::closesocket(rs);
        return static_cast<uintptr_t>(INVALID_SOCKET);
    }
    DWORD noTimeout = 0;
    ::setsockopt(rs, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));
    ::setsockopt(rs, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&noTimeout), sizeof(noTimeout));
    return static_cast<uintptr_t>(rs);
}

uintptr_t RuBypassProxy::connectTargetSocket(std::string_view host, uint16_t port, bool useBypass) {
    if (mode_.load() == NetworkMode::CustomProxy && !customProxy().empty()) {
        return connectViaCustomProxy(host, port);
    }

    std::vector<std::string> candidateIps;
    if (useBypass) {
        candidateIps = resolveIpv4DoH(host);
    }

    for (const auto& ip : candidateIps) {
        SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) continue;
        sockaddr_in sin{};
        sin.sin_family = AF_INET;
        sin.sin_port = htons(port);
        ::inet_pton(AF_INET, ip.c_str(), &sin.sin_addr);
        BOOL nodelay = TRUE;
        ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        if (connectWithTimeout(s, reinterpret_cast<const sockaddr*>(&sin), sizeof(sin), 2500)) {
            return static_cast<uintptr_t>(s);
        }
        ::closesocket(s);
    }

    // Standard system DNS fallback
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    const std::string portStr = std::to_string(port);
    addrinfo* res = nullptr;
    if (::getaddrinfo(std::string(host).c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        return static_cast<uintptr_t>(INVALID_SOCKET);
    }

    SOCKET s = INVALID_SOCKET;
    for (addrinfo* p = res; p; p = p->ai_next) {
        s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        BOOL nodelay = TRUE;
        ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        if (connectWithTimeout(s, p->ai_addr, static_cast<int>(p->ai_addrlen), 3000)) {
            break;
        }
        ::closesocket(s);
        s = INVALID_SOCKET;
    }
    ::freeaddrinfo(res);
    return static_cast<uintptr_t>(s);
}

void RuBypassProxy::handleClientSocket(uintptr_t clientSockRaw) {
    SOCKET clientSock = static_cast<SOCKET>(clientSockRaw);
    auto untrack = [this](SOCKET s) {
        if (s != INVALID_SOCKET) {
            {
                std::scoped_lock lock(sockTrackMutex_);
                openSockets_.erase(static_cast<uintptr_t>(s));
            }
            ::closesocket(s);
        }
    };
    {
        std::scoped_lock lock(sockTrackMutex_);
        openSockets_.insert(clientSockRaw);
    }

    std::string reqBuf;
    reqBuf.reserve(1024);
    char tmp[1024];
    for (;;) {
        const int rd = ::recv(clientSock, tmp, sizeof(tmp), 0);
        if (rd <= 0) {
            untrack(clientSock);
            return;
        }
        reqBuf.append(tmp, static_cast<size_t>(rd));
        if (reqBuf.find("\r\n\r\n") != std::string::npos || reqBuf.size() > 16384) {
            break;
        }
    }

    const auto hdrEnd = reqBuf.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) {
        untrack(clientSock);
        return;
    }

    const auto lineEnd = reqBuf.find("\r\n");
    const std::string_view firstLine(reqBuf.data(), lineEnd);
    const auto sp1 = firstLine.find(' ');
    const auto sp2 = (sp1 != std::string_view::npos) ? firstLine.find(' ', sp1 + 1) : std::string_view::npos;
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
        untrack(clientSock);
        return;
    }

    const std::string_view method = firstLine.substr(0, sp1);
    const std::string_view target = firstLine.substr(sp1 + 1, sp2 - sp1 - 1);

    std::string host;
    uint16_t port = 443;
    if (method == "CONNECT") {
        std::tie(host, port) = parseHostPort(target, 443);
    } else {
        std::tie(host, port) = parseHostPort(target, 80);
    }

    if (host.empty()) {
        untrack(clientSock);
        return;
    }

    const NetworkMode m = mode_.load();
    const bool useBypass = (m == NetworkMode::Bypass) ||
                           (m == NetworkMode::Auto && bypassActive_.load() && isSoundCloudDomain(host));

    const uintptr_t remoteRaw = connectTargetSocket(host, port, useBypass);
    if (remoteRaw == static_cast<uintptr_t>(INVALID_SOCKET)) {
        static constexpr char kErr[] = "HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n";
        sendAll(clientSock, kErr, sizeof(kErr) - 1);
        untrack(clientSock);
        return;
    }

    SOCKET remoteSock = static_cast<SOCKET>(remoteRaw);
    {
        std::scoped_lock lock(sockTrackMutex_);
        openSockets_.insert(remoteRaw);
    }

    if (method == "CONNECT") {
        static constexpr char kOk[] = "HTTP/1.1 200 Connection Established\r\n\r\n";
        if (!sendAll(clientSock, kOk, sizeof(kOk) - 1)) {
            untrack(remoteSock);
            untrack(clientSock);
            return;
        }
        const bool applySplit = useBypass && port == 443 && isSoundCloudDomain(host);
        relayTunnel(clientSockRaw, remoteRaw, host, port, applySplit);
    } else {
        // Plain HTTP proxy forward
        if (sendAll(remoteSock, reqBuf.data(), reqBuf.size())) {
            relayTunnel(clientSockRaw, remoteRaw, host, port, false);
        }
    }

    untrack(remoteSock);
    untrack(clientSock);
}

void RuBypassProxy::relayTunnel(
    uintptr_t clientSockRaw,
    uintptr_t remoteSockRaw,
    std::string_view /*host*/,
    uint16_t /*port*/,
    bool applySplit) {
    SOCKET clientSock = static_cast<SOCKET>(clientSockRaw);
    SOCKET remoteSock = static_cast<SOCKET>(remoteSockRaw);

    bool firstClientChunk = true;
    char buf[32768];

    while (!stopRequested_.load()) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(clientSock, &rfds);
        FD_SET(remoteSock, &rfds);

        timeval tv{};
        tv.tv_sec = 1;
        tv.tv_usec = 0;

        const int ready = ::select(0, &rfds, nullptr, nullptr, &tv);
        if (ready < 0) {
            break;
        }
        if (ready == 0) {
            continue;
        }

        if (FD_ISSET(clientSock, &rfds)) {
            const int n = ::recv(clientSock, buf, sizeof(buf), 0);
            if (n <= 0) {
                break;
            }
            if (firstClientChunk && applySplit) {
                firstClientChunk = false;
                const auto* bytes = reinterpret_cast<const uint8_t*>(buf);
                const size_t len = static_cast<size_t>(n);
                if (len >= 12 && bytes[0] == 0x16) {
                    const size_t sniSplit = std::clamp(findTlsSniSplitOffset(bytes, len), size_t{3}, len - 1);
                    const size_t split1 = 2;
                    if (!sendAll(remoteSock, buf, split1)) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    if (sniSplit > split1) {
                        if (!sendAll(remoteSock, buf + split1, sniSplit - split1)) break;
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                    const size_t tailOff = std::max(split1, sniSplit);
                    if (tailOff < len) {
                        if (!sendAll(remoteSock, buf + tailOff, len - tailOff)) break;
                    }
                } else {
                    if (!sendAll(remoteSock, buf, static_cast<size_t>(n))) break;
                }
            } else {
                firstClientChunk = false;
                if (!sendAll(remoteSock, buf, static_cast<size_t>(n))) {
                    break;
                }
            }
        }

        if (FD_ISSET(remoteSock, &rfds)) {
            const int n = ::recv(remoteSock, buf, sizeof(buf), 0);
            if (n <= 0) {
                break;
            }
            if (!sendAll(clientSock, buf, static_cast<size_t>(n))) {
                break;
            }
        }
    }
}

}  // namespace our::soundcloud
