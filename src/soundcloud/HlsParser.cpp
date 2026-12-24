#include "soundcloud/HlsParser.hpp"

#include <charconv>
#include <cstdlib>
#include <sstream>

namespace our::soundcloud {

namespace {

std::string_view trimView(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string extractQuotedUri(std::string_view line) {
    const auto keyPos = line.find("URI=\"");
    if (keyPos == std::string_view::npos) {
        return {};
    }
    const auto start = keyPos + 5;
    const auto end = line.find('"', start);
    if (end == std::string_view::npos) {
        return {};
    }
    return std::string(line.substr(start, end - start));
}

double parseDuration(std::string_view line) {
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) {
        return 0.0;
    }
    auto numStr = line.substr(colon + 1);
    const auto comma = numStr.find(',');
    if (comma != std::string_view::npos) {
        numStr = numStr.substr(0, comma);
    }
    numStr = trimView(numStr);
    std::string tmp(numStr);
    char* endPtr = nullptr;
    const double val = std::strtod(tmp.c_str(), &endPtr);
    return (endPtr != tmp.c_str() && val > 0.0) ? val : 0.0;
}

}  // namespace

std::string resolveRelativeUrl(std::string_view baseUrl, std::string_view ref) {
    if (ref.empty()) {
        return {};
    }
    if (ref.rfind("http://", 0) == 0 || ref.rfind("https://", 0) == 0) {
        return std::string(ref);
    }
    if (baseUrl.empty()) {
        return std::string(ref);
    }
    if (ref.rfind("//", 0) == 0) {
        const auto schemeEnd = baseUrl.find("://");
        if (schemeEnd != std::string_view::npos) {
            return std::string(baseUrl.substr(0, schemeEnd + 1)) + std::string(ref);
        }
        return "https:" + std::string(ref);
    }
    const auto schemeEnd = baseUrl.find("://");
    const auto pathStart = (schemeEnd != std::string_view::npos)
                               ? baseUrl.find('/', schemeEnd + 3)
                               : baseUrl.find('/');
    if (ref.front() == '/') {
        if (pathStart != std::string_view::npos) {
            return std::string(baseUrl.substr(0, pathStart)) + std::string(ref);
        }
        return std::string(baseUrl) + std::string(ref);
    }
    const auto queryPos = baseUrl.find('?');
    const auto cleanBase = (queryPos != std::string_view::npos) ? baseUrl.substr(0, queryPos) : baseUrl;
    const auto lastSlash = cleanBase.rfind('/');
    if (lastSlash != std::string_view::npos && (schemeEnd == std::string_view::npos || lastSlash > schemeEnd + 2)) {
        return std::string(cleanBase.substr(0, lastSlash + 1)) + std::string(ref);
    }
    return std::string(cleanBase) + "/" + std::string(ref);
}

HlsPlaylist parseM3u8(std::string_view m3u8Text, std::string_view baseUrl) {
    HlsPlaylist playlist;
    double pendingDuration = 0.0;
    bool expectVariantUri = false;
    double runningStart = 0.0;

    size_t pos = 0;
    while (pos < m3u8Text.size()) {
        size_t next = m3u8Text.find('\n', pos);
        if (next == std::string_view::npos) {
            next = m3u8Text.size();
        }
        std::string_view line = trimView(m3u8Text.substr(pos, next - pos));
        pos = next + 1;

        if (line.empty()) {
            continue;
        }
        if (line.front() == '#') {
            if (line.rfind("#EXT-X-MAP:", 0) == 0) {
                const auto uri = extractQuotedUri(line);
                if (!uri.empty()) {
                    playlist.initMapUrl = resolveRelativeUrl(baseUrl, uri);
                }
            } else if (line.rfind("#EXTINF:", 0) == 0) {
                pendingDuration = parseDuration(line);
            } else if (line.rfind("#EXT-X-STREAM-INF:", 0) == 0) {
                playlist.isMasterPlaylist = true;
                expectVariantUri = true;
            }
            continue;
        }

        if (expectVariantUri) {
            if (playlist.variantUrl.empty()) {
                playlist.variantUrl = resolveRelativeUrl(baseUrl, line);
            }
            expectVariantUri = false;
            continue;
        }

        HlsSegment seg;
        seg.url = resolveRelativeUrl(baseUrl, line);
        seg.startSec = runningStart;
        seg.durationSec = pendingDuration > 0.0 ? pendingDuration : 10.0;
        runningStart += seg.durationSec;
        playlist.segments.push_back(std::move(seg));
        pendingDuration = 0.0;
    }

    playlist.totalDurationSec = runningStart;
    return playlist;
}

}  // namespace our::soundcloud
