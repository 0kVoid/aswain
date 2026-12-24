#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace our::core {

struct Transcoding {
    std::string url;
    std::string protocol;  // "progressive" or "hls"
    std::string mimeType;  // e.g. "audio/mpeg", "audio/mp4; codecs=\"mp4a.40.2\""
    std::string preset;    // e.g. "mp3_0_1", "aac_96k", "abr_sq"
    std::string quality;   // "sq" or "hq"
    bool snipped = false;
};

struct User {
    int64_t id = 0;
    std::string username;
    std::string permalinkUrl;
    std::string avatarUrl;
    std::string city;
    std::string country;
    std::string description;
    int64_t followersCount = 0;
    int64_t followingsCount = 0;
    int64_t trackCount = 0;
    int64_t playlistCount = 0;
    int64_t likesCount = 0;
    bool verified = false;
    bool followed = false;
};

struct Track {
    int64_t id = 0;
    std::string urn;
    std::string title;
    std::string artistName;
    int64_t artistId = 0;
    std::string artistAvatarUrl;
    std::string genre;
    std::string description;
    std::string tagList;
    std::string artworkUrl;
    std::string waveformUrl;
    std::string permalinkUrl;
    int64_t durationMs = 0;
    int64_t fullDurationMs = 0;
    int64_t playbackCount = 0;
    int64_t likesCount = 0;
    int64_t repostsCount = 0;
    int64_t commentCount = 0;
    std::string createdAt;
    std::string policy;  // ALLOW, SNIP, MONETIZE, BLOCK
    std::string trackAuthorization;
    std::string repostedBy;
    bool liked = false;
    bool reposted = false;
    bool offlineCached = false;
    bool isSnipped = false;
    std::vector<Transcoding> transcodings;

    [[nodiscard]] bool isStub() const noexcept {
        return title.empty() && transcodings.empty();
    }

    [[nodiscard]] bool isPlayable() const noexcept {
        return policy != "BLOCK" && !transcodings.empty();
    }
};

struct Comment {
    int64_t id = 0;
    std::string body;
    std::string createdAt;
    int64_t timestampMs = -1;
    int64_t userId = 0;
    std::string username;
    std::string avatarUrl;
};

struct CommentCollection {
    std::vector<Comment> comments;
    std::string nextHref;
};

struct Playlist {
    int64_t id = 0;
    std::string urn;
    std::string title;
    std::string shortTitle;
    std::string description;
    std::string artworkUrl;
    std::string permalinkUrl;
    std::string creatorName;
    int64_t creatorId = 0;
    std::string trackingFeatureName;
    bool isAlbum = false;
    bool isMix = false;
    bool isPublic = true;
    int trackCount = 0;
    int64_t durationMs = 0;
    std::vector<Track> tracks;
    std::vector<int64_t> stubTrackIds;
};

struct MixSection {
    std::string urn;
    std::string title;
    std::string subtitle;
    std::vector<Playlist> items;
};

struct FeedCollection {
    std::vector<Track> tracks;
    std::vector<Playlist> playlists;
    std::vector<User> users;
    std::string nextHref;
};

struct WaveformData {
    int width = 0;
    int height = 0;
    std::vector<float> samples;  // Normalized 0.0f .. 1.0f
};

[[nodiscard]] inline std::string upgradeArtworkUrl(std::string_view url, std::string_view sizeToken = "t500x500") {
    if (url.empty()) {
        return {};
    }
    std::string out(url);
    const auto pos = out.rfind("-large.");
    if (pos != std::string::npos) {
        out.replace(pos, 7, "-" + std::string(sizeToken) + ".");
    }
    return out;
}

}  // namespace our::core
