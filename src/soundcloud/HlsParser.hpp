#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace our::soundcloud {

struct HlsSegment {
    std::string url;
    double startSec = 0.0;
    double durationSec = 0.0;
};

struct HlsPlaylist {
    std::string initMapUrl;
    std::vector<HlsSegment> segments;
    double totalDurationSec = 0.0;
    bool isMasterPlaylist = false;
    std::string variantUrl;
};

[[nodiscard]] HlsPlaylist parseM3u8(std::string_view m3u8Text, std::string_view baseUrl = {});
[[nodiscard]] std::string resolveRelativeUrl(std::string_view baseUrl, std::string_view ref);

}  // namespace our::soundcloud
