#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace our::soundcloud {

class RuBypassProxy;

struct HttpResponse {
    int statusCode = 0;
    std::string body;
    std::string error;

    [[nodiscard]] bool ok() const noexcept {
        return error.empty() && statusCode >= 200 && statusCode < 300;
    }
};

struct HttpBinaryResponse {
    int statusCode = 0;
    std::vector<uint8_t> data;
    std::string error;

    [[nodiscard]] bool ok() const noexcept {
        return error.empty() && statusCode >= 200 && statusCode < 300;
    }
};

class HttpClient {
public:
    HttpClient();
    ~HttpClient();

    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;

    [[nodiscard]] HttpResponse request(
        std::string_view method,
        std::string_view url,
        const std::map<std::string, std::string>& headers = {},
        std::string_view body = {},
        const std::atomic<bool>* cancelFlag = nullptr) const;

    [[nodiscard]] HttpResponse get(
        std::string_view url,
        const std::map<std::string, std::string>& headers = {},
        const std::atomic<bool>* cancelFlag = nullptr) const;

    [[nodiscard]] HttpBinaryResponse getBinary(
        std::string_view url,
        const std::map<std::string, std::string>& headers = {},
        const std::atomic<bool>* cancelFlag = nullptr) const;

    // Streams chunks to callback; stops early if callback returns false or cancelFlag is set.
    [[nodiscard]] int streamBinary(
        std::string_view url,
        const std::map<std::string, std::string>& headers,
        const std::function<bool(const uint8_t*, size_t, int64_t contentLength)>& onChunk,
        const std::atomic<bool>* cancelFlag = nullptr,
        std::string* outError = nullptr) const;

    [[nodiscard]] static std::string urlEncode(std::string_view value);

    void attachBypassProxy(RuBypassProxy* proxy);

private:
    void* selectSession(bool& outUsingProxy) const;
    void ensureProxySession() const;

    void* hSession_ = nullptr;
    mutable std::mutex proxyMutex_;
    mutable void* hProxySession_ = nullptr;
    mutable uint16_t proxySessionPort_ = 0;
    RuBypassProxy* proxy_ = nullptr;
};

}  // namespace our::soundcloud
