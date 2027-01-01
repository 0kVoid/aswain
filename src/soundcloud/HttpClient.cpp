#include "soundcloud/HttpClient.hpp"

#include "soundcloud/RuBypassProxy.hpp"

#include <Windows.h>
#include <winhttp.h>

#include <cctype>
#include <cstdio>
#include <iomanip>
#include <sstream>

namespace our::soundcloud {

namespace {

constexpr wchar_t kUserAgent[] =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    L"(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";

std::wstring utf8ToWide(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wideToUtf8Local(std::wstring_view w) {
    if (w.empty()) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string formatWinError(DWORD err) {
    return "WinHTTP error " + std::to_string(err);
}

bool isRetryableDirectNetworkError(DWORD err) noexcept {
    return err == ERROR_WINHTTP_TIMEOUT ||
           err == ERROR_WINHTTP_NAME_NOT_RESOLVED ||
           err == ERROR_WINHTTP_CANNOT_CONNECT ||
           err == ERROR_WINHTTP_CONNECTION_ERROR ||
           err == ERROR_WINHTTP_SECURE_FAILURE;
}

struct HandleGuard {
    HINTERNET h = nullptr;
    explicit HandleGuard(HINTERNET handle = nullptr) : h(handle) {}
    ~HandleGuard() {
        if (h) {
            WinHttpCloseHandle(h);
        }
    }
    HandleGuard(const HandleGuard&) = delete;
    HandleGuard& operator=(const HandleGuard&) = delete;
    operator HINTERNET() const noexcept { return h; }
};

struct ParsedUrl {
    bool valid = false;
    bool isHttps = true;
    std::wstring host;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    std::wstring pathAndQuery;
};

ParsedUrl parseUrl(std::string_view url) {
    ParsedUrl result;
    const std::wstring wUrl = utf8ToWide(url);
    if (wUrl.empty()) {
        return result;
    }
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &uc)) {
        return result;
    }
    result.isHttps = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    result.port = uc.nPort;
    if (uc.lpszHostName && uc.dwHostNameLength > 0) {
        result.host.assign(uc.lpszHostName, uc.dwHostNameLength);
    }
    if (uc.lpszUrlPath && uc.dwUrlPathLength > 0) {
        result.pathAndQuery.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    } else {
        result.pathAndQuery = L"/";
    }
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength > 0) {
        result.pathAndQuery.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    result.valid = !result.host.empty();
    return result;
}

std::wstring buildHeaderBlock(const std::map<std::string, std::string>& headers) {
    std::wstring headerBlock;
    for (const auto& [k, v] : headers) {
        if (!v.empty()) {
            headerBlock += utf8ToWide(k) + L": " + utf8ToWide(v) + L"\r\n";
        }
    }
    return headerBlock;
}

}  // namespace

HttpClient::HttpClient() {
    HINTERNET session = WinHttpOpen(
        kUserAgent,
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!session) {
        session = WinHttpOpen(
            kUserAgent,
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (session) {
        WinHttpSetTimeouts(session, 5000, 6000, 8000, 12000);
        DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(session, WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof(decompression));
    }
    hSession_ = session;
}

HttpClient::~HttpClient() {
    if (hProxySession_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(hProxySession_));
        hProxySession_ = nullptr;
    }
    if (hSession_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(hSession_));
        hSession_ = nullptr;
    }
}

void HttpClient::attachBypassProxy(RuBypassProxy* proxy) {
    std::scoped_lock lock(proxyMutex_);
    proxy_ = proxy;
}

void HttpClient::ensureProxySession() const {
    std::scoped_lock lock(proxyMutex_);
    if (!proxy_ || !proxy_->isRunning()) {
        return;
    }
    const uint16_t p = proxy_->port();
    if (hProxySession_ && proxySessionPort_ == p) {
        return;
    }
    if (hProxySession_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(hProxySession_));
        hProxySession_ = nullptr;
    }
    const std::wstring proxyStr = L"http=127.0.0.1:" + std::to_wstring(p) +
                                  L";https=127.0.0.1:" + std::to_wstring(p);
    HINTERNET sess = WinHttpOpen(
        kUserAgent,
        WINHTTP_ACCESS_TYPE_NAMED_PROXY,
        proxyStr.c_str(),
        L"localhost;127.0.0.1",
        0);
    if (sess) {
        WinHttpSetTimeouts(sess, 6000, 8000, 10000, 15000);
        DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_ALL;
        WinHttpSetOption(sess, WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof(decompression));
    }
    hProxySession_ = sess;
    proxySessionPort_ = p;
}

void* HttpClient::selectSession(bool& outUsingProxy) const {
    outUsingProxy = false;
    RuBypassProxy* p = nullptr;
    {
        std::scoped_lock lock(proxyMutex_);
        p = proxy_;
    }
    if (p && p->shouldUseProxyForHttp()) {
        ensureProxySession();
        std::scoped_lock lock(proxyMutex_);
        if (hProxySession_) {
            outUsingProxy = true;
            return hProxySession_;
        }
    }
    return hSession_;
}

std::string HttpClient::urlEncode(std::string_view value) {
    std::ostringstream oss;
    oss << std::hex << std::uppercase;
    for (unsigned char c : value) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            oss << static_cast<char>(c);
        } else {
            oss << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(c);
        }
    }
    return oss.str();
}

HttpResponse HttpClient::request(
    std::string_view method,
    std::string_view url,
    const std::map<std::string, std::string>& headers,
    std::string_view body,
    const std::atomic<bool>* cancelFlag) const {
    const ParsedUrl parsed = parseUrl(url);
    if (!parsed.valid) {
        HttpResponse errResp;
        errResp.error = "Invalid URL";
        return errResp;
    }

    auto executeWithSession = [&](void* sessionHandle, DWORD& outWinErr) -> HttpResponse {
        HttpResponse resp;
        outWinErr = 0;
        if (!sessionHandle) {
            resp.error = "WinHTTP session unavailable";
            return resp;
        }
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            resp.error = "Cancelled";
            return resp;
        }

        HandleGuard hConnect(WinHttpConnect(
            static_cast<HINTERNET>(sessionHandle),
            parsed.host.c_str(),
            parsed.port,
            0));
        if (!hConnect) {
            outWinErr = GetLastError();
            resp.error = formatWinError(outWinErr);
            return resp;
        }

        const std::wstring wMethod = utf8ToWide(method);
        const DWORD flags = (parsed.isHttps ? WINHTTP_FLAG_SECURE : 0) |
                            (method == "GET" ? WINHTTP_FLAG_REFRESH : 0);
        HandleGuard hRequest(WinHttpOpenRequest(
            hConnect,
            wMethod.c_str(),
            parsed.pathAndQuery.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            flags));
        if (!hRequest) {
            outWinErr = GetLastError();
            resp.error = formatWinError(outWinErr);
            return resp;
        }

        const std::wstring headerBlock = buildHeaderBlock(headers);
        if (!headerBlock.empty()) {
            WinHttpAddRequestHeaders(
                hRequest,
                headerBlock.c_str(),
                static_cast<DWORD>(headerBlock.size()),
                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        }

        LPVOID bodyPtr = body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data());
        const DWORD bodyLen = static_cast<DWORD>(body.size());
        if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, bodyPtr, bodyLen, bodyLen, 0)) {
            outWinErr = GetLastError();
            resp.error = formatWinError(outWinErr);
            return resp;
        }
        if (!WinHttpReceiveResponse(hRequest, nullptr)) {
            outWinErr = GetLastError();
            resp.error = formatWinError(outWinErr);
            return resp;
        }

        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status,
            &statusSize,
            WINHTTP_NO_HEADER_INDEX);
        resp.statusCode = static_cast<int>(status);

        char buffer[16384];
        for (;;) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                resp.error = "Cancelled";
                return resp;
            }
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
                outWinErr = GetLastError();
                resp.error = formatWinError(outWinErr);
                return resp;
            }
            if (avail == 0) {
                break;
            }
            DWORD toRead = avail > sizeof(buffer) ? static_cast<DWORD>(sizeof(buffer)) : avail;
            DWORD readBytes = 0;
            if (!WinHttpReadData(hRequest, buffer, toRead, &readBytes)) {
                outWinErr = GetLastError();
                resp.error = formatWinError(outWinErr);
                return resp;
            }
            if (readBytes == 0) {
                break;
            }
            resp.body.append(buffer, readBytes);
        }
        return resp;
    };

    bool usingProxy = false;
    void* sess = selectSession(usingProxy);
    DWORD winErr = 0;
    HttpResponse resp = executeWithSession(sess, winErr);

    if (!usingProxy && winErr != 0 && isRetryableDirectNetworkError(winErr)) {
        RuBypassProxy* p = nullptr;
        {
            std::scoped_lock lock(proxyMutex_);
            p = proxy_;
        }
        if (p) {
            p->notifyDirectNetworkFailure(wideToUtf8Local(parsed.host), winErr);
            if (p->shouldUseProxyForHttp()) {
                bool retryProxy = false;
                void* pSess = selectSession(retryProxy);
                if (retryProxy && pSess) {
                    DWORD retryErr = 0;
                    resp = executeWithSession(pSess, retryErr);
                }
            }
        }
    }
    return resp;
}

HttpResponse HttpClient::get(
    std::string_view url,
    const std::map<std::string, std::string>& headers,
    const std::atomic<bool>* cancelFlag) const {
    return request("GET", url, headers, {}, cancelFlag);
}

HttpBinaryResponse HttpClient::getBinary(
    std::string_view url,
    const std::map<std::string, std::string>& headers,
    const std::atomic<bool>* cancelFlag) const {
    HttpBinaryResponse out;
    std::string err;
    out.statusCode = streamBinary(
        url,
        headers,
        [&out](const uint8_t* ptr, size_t len, int64_t totalLen) {
            if (totalLen > 0 && out.data.empty()) {
                out.data.reserve(static_cast<size_t>(totalLen));
            }
            out.data.insert(out.data.end(), ptr, ptr + len);
            return true;
        },
        cancelFlag,
        &err);
    out.error = std::move(err);
    return out;
}

int HttpClient::streamBinary(
    std::string_view url,
    const std::map<std::string, std::string>& headers,
    const std::function<bool(const uint8_t*, size_t, int64_t)>& onChunk,
    const std::atomic<bool>* cancelFlag,
    std::string* outError) const {
    const ParsedUrl parsed = parseUrl(url);
    if (!parsed.valid) {
        if (outError) *outError = "Invalid URL";
        return 0;
    }

    auto streamWithSession = [&](void* sessionHandle, DWORD& outWinErr, bool& outStartedBody) -> int {
        outWinErr = 0;
        outStartedBody = false;
        if (!sessionHandle) {
            if (outError) *outError = "WinHTTP session unavailable";
            return 0;
        }

        HandleGuard hConnect(WinHttpConnect(
            static_cast<HINTERNET>(sessionHandle),
            parsed.host.c_str(),
            parsed.port,
            0));
        if (!hConnect) {
            outWinErr = GetLastError();
            if (outError) *outError = formatWinError(outWinErr);
            return 0;
        }

        const DWORD flags = parsed.isHttps ? WINHTTP_FLAG_SECURE : 0;
        HandleGuard hRequest(WinHttpOpenRequest(
            hConnect,
            L"GET",
            parsed.pathAndQuery.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            flags));
        if (!hRequest) {
            outWinErr = GetLastError();
            if (outError) *outError = formatWinError(outWinErr);
            return 0;
        }

        const std::wstring headerBlock = buildHeaderBlock(headers);
        if (!headerBlock.empty()) {
            WinHttpAddRequestHeaders(
                hRequest,
                headerBlock.c_str(),
                static_cast<DWORD>(headerBlock.size()),
                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        }

        if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            outWinErr = GetLastError();
            if (outError) *outError = formatWinError(outWinErr);
            return 0;
        }
        if (!WinHttpReceiveResponse(hRequest, nullptr)) {
            outWinErr = GetLastError();
            if (outError) *outError = formatWinError(outWinErr);
            return 0;
        }

        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &status,
            &statusSize,
            WINHTTP_NO_HEADER_INDEX);

        int64_t contentLength = -1;
        wchar_t lenBuf[64]{};
        DWORD lenBufBytes = sizeof(lenBuf);
        if (WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_CONTENT_LENGTH,
                WINHTTP_HEADER_NAME_BY_INDEX,
                lenBuf,
                &lenBufBytes,
                WINHTTP_NO_HEADER_INDEX)) {
            contentLength = _wtoi64(lenBuf);
        }

        if (status >= 300 && status < 400) {
            wchar_t locationBuf[2048]{};
            DWORD locationSize = sizeof(locationBuf);
            if (WinHttpQueryHeaders(
                    hRequest,
                    WINHTTP_QUERY_LOCATION,
                    WINHTTP_HEADER_NAME_BY_INDEX,
                    locationBuf,
                    &locationSize,
                    WINHTTP_NO_HEADER_INDEX)) {
                std::wstring location(locationBuf, locationSize / sizeof(wchar_t));
                while (!location.empty() && location.back() == L'\0') location.pop_back();
                const std::string newUrl = wideToUtf8Local(location);
                if (newUrl.rfind("http://", 0) == 0 || newUrl.rfind("https://", 0) == 0) {
                    thread_local int redirectDepth = 0;
                    if (redirectDepth >= 5) {
                        if (outError) *outError = "Too many redirects";
                        return static_cast<int>(status);
                    }
                    ++redirectDepth;
                    const int finalStatus = streamBinary(newUrl, headers, onChunk, cancelFlag, outError);
                    --redirectDepth;
                    return finalStatus;
                }
            }
        }

        if (status < 200 || status >= 300) {
            if (outError) *outError = "HTTP status " + std::to_string(status);
            return static_cast<int>(status);
        }

        uint8_t buffer[32768];
        for (;;) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                if (outError) *outError = "Cancelled";
                return static_cast<int>(status);
            }
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
                outWinErr = GetLastError();
                if (outError) *outError = formatWinError(outWinErr);
                return static_cast<int>(status);
            }
            if (avail == 0) {
                break;
            }
            DWORD toRead = avail > sizeof(buffer) ? static_cast<DWORD>(sizeof(buffer)) : avail;
            DWORD readBytes = 0;
            if (!WinHttpReadData(hRequest, buffer, toRead, &readBytes)) {
                outWinErr = GetLastError();
                if (outError) *outError = formatWinError(outWinErr);
                return static_cast<int>(status);
            }
            if (readBytes == 0) {
                break;
            }
            outStartedBody = true;
            if (onChunk && !onChunk(buffer, readBytes, contentLength)) {
                break;
            }
        }
        if (outError) outError->clear();
        return static_cast<int>(status);
    };

    bool usingProxy = false;
    void* sess = selectSession(usingProxy);
    DWORD winErr = 0;
    bool startedBody = false;
    int status = streamWithSession(sess, winErr, startedBody);

    if (!usingProxy && !startedBody && winErr != 0 && isRetryableDirectNetworkError(winErr)) {
        RuBypassProxy* p = nullptr;
        {
            std::scoped_lock lock(proxyMutex_);
            p = proxy_;
        }
        if (p) {
            p->notifyDirectNetworkFailure(wideToUtf8Local(parsed.host), winErr);
            if (p->shouldUseProxyForHttp()) {
                bool retryProxy = false;
                void* pSess = selectSession(retryProxy);
                if (retryProxy && pSess) {
                    DWORD retryErr = 0;
                    bool retryBody = false;
                    status = streamWithSession(pSess, retryErr, retryBody);
                }
            }
        }
    }
    return status;
}

}  // namespace our::soundcloud
