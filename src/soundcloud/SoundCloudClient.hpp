#pragma once

#include "core/DiskCache.hpp"
#include "core/Models.hpp"
#include "soundcloud/HttpClient.hpp"
#include "soundcloud/SessionStore.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace our::soundcloud {

class RuBypassProxy;

struct DiscoverData {
    std::vector<core::MixSection> mixSections;
    std::vector<core::Track> chartTracks;
    bool fromCache = false;
    std::string error;
};

struct UserDetailData {
    core::User user;
    std::vector<core::Track> tracks;
    std::vector<core::Playlist> playlists;
    std::string error;
};

struct ResolvedStream {
    std::string url;
    std::string protocol;  // "progressive", "hls", or "file"
    std::string mimeType;
    bool isSnipped = false;
    std::string error;
};

struct UrlResolveResult {
    std::string kind;  // "track", "playlist", "user"
    std::optional<core::Track> track;
    std::optional<core::Playlist> playlist;
    std::optional<UserDetailData> userDetail;
    std::string error;
};

struct WaveBatch {
    std::vector<core::Track> tracks;
    std::string basis;  // "likes_history", "following", "mixes", "charts"
    std::vector<std::string> tasteArtists;
    std::vector<std::string> tasteGenres;
    std::string error;
};

struct TrackMixBuildResult {
    std::vector<core::Track> seeds;
    std::vector<core::Track> tracks;
    std::string resolvedQuery;
    std::string error;
};

enum class RefreshResult {
    Success,
    NoRefreshToken,
    InvalidGrant,
    TransientError,
};

class SoundCloudClient {
public:
    SoundCloudClient(core::DiskCache& cache, SessionStore& sessionStore, RuBypassProxy* bypassProxy = nullptr);

    void setSession(std::string oauthToken, std::string clientId = {}, std::string refreshToken = {});
    void clearSession();
    [[nodiscard]] bool hasAuthToken() const;
    [[nodiscard]] std::string oauthToken() const;
    [[nodiscard]] std::string clientId() const;
    [[nodiscard]] std::string refreshToken() const;
    [[nodiscard]] bool hasRefreshToken() const;
    [[nodiscard]] RefreshResult refreshSession(std::string_view failedToken = {});
    bool adoptRefreshToken(const std::string& oauthToken, const std::string& refreshToken);
    void setAuthRefreshedCallback(std::function<void(const std::string&, const std::string&)> cb);

    [[nodiscard]] bool ensureClientId(bool forceRefresh = false);

    [[nodiscard]] std::optional<core::User> fetchMe(std::string* outError = nullptr);
    [[nodiscard]] DiscoverData fetchDiscover(bool forceRefresh = false);
    [[nodiscard]] core::FeedCollection fetchStream(
        std::string_view nextHref = {},
        std::string* outError = nullptr,
        bool forceRefresh = false);
    [[nodiscard]] TasteProfileSnapshot currentTasteProfile() const;
    [[nodiscard]] bool isTasteRefreshDue(int64_t maxAgeSec = kTasteRefreshIntervalSec) const;
    TasteProfileSnapshot refreshTasteProfile(bool forceRefresh = false);
    static constexpr int64_t kTasteRefreshIntervalSec = 12 * 3600;

    static void interleaveDiverseTracks(
        const std::vector<std::vector<core::Track>>& buckets,
        std::unordered_set<int64_t>& pickedIds,
        size_t targetTotal,
        std::vector<core::Track>& outTracks,
        size_t maxPerArtist = 2);

    struct ScoredCandidateInput {
        core::Track track;
        int coOccurrence = 1;
        double sourceBonus = 20.0;
    };

    [[nodiscard]] static std::vector<core::Track> rankSimilarCandidates(
        const std::vector<std::pair<core::Track, double>>& weightedSeeds,
        std::vector<ScoredCandidateInput> candidates,
        const std::unordered_set<int64_t>& excludeIds,
        const std::unordered_set<std::string>& excludeSongKeys,
        size_t targetCount,
        size_t maxPerArtist = 2,
        double jitterAmplitude = 0.0,
        size_t artistCooldown = 4,
        double seedArtistAdjust = -10.0,
        size_t maxSeedArtistTracks = 2);

    [[nodiscard]] WaveBatch fetchWaveBatch(
        const std::vector<int64_t>& excludeIds,
        int64_t seedTrackId = 0,
        std::string* outError = nullptr,
        bool forceRefresh = false,
        const std::string& waveMode = "taste");
    [[nodiscard]] core::FeedCollection fetchLikes(std::string_view nextHref = {}, std::string* outError = nullptr);
    [[nodiscard]] std::vector<core::Playlist> fetchLibraryPlaylists(std::string* outError = nullptr);
    [[nodiscard]] std::vector<core::Track> fetchPlayHistory(std::string* outError = nullptr);
    [[nodiscard]] std::vector<core::Playlist> fetchRecentMixes(std::string* outError = nullptr);

    [[nodiscard]] std::optional<core::Track> fetchTrackDetail(
        int64_t trackId,
        const std::atomic<bool>* cancelFlag = nullptr);
    [[nodiscard]] std::optional<core::Playlist> fetchPlaylistDetail(
        int64_t playlistId,
        std::string_view urn = {},
        std::string* outError = nullptr,
        std::string_view permalinkHint = {});
    [[nodiscard]] UserDetailData fetchUserDetail(int64_t userId);
    [[nodiscard]] std::vector<core::Track> fetchRelatedTracks(int64_t trackId, std::string* outError = nullptr);
    [[nodiscard]] TrackMixBuildResult buildTrackStyleMix(
        const std::vector<int64_t>& seedTrackIds,
        std::string_view query,
        size_t targetCount = 28,
        const std::vector<int64_t>& excludeTrackIds = {},
        bool shuffleOrder = false);
    [[nodiscard]] core::CommentCollection fetchTrackComments(
        int64_t trackId,
        std::string_view nextHref = {},
        std::string* outError = nullptr);

    [[nodiscard]] core::FeedCollection search(
        std::string_view query,
        std::string_view category,  // "tracks", "playlists", "users", "albums"
        std::string_view nextHref = {},
        std::string* outError = nullptr);

    [[nodiscard]] std::vector<std::string> searchSuggestions(
        std::string_view query,
        size_t limit = 8,
        std::string* outError = nullptr);

    [[nodiscard]] bool setTrackLike(int64_t meUserId, int64_t trackId, bool like, std::string* outError = nullptr);
    [[nodiscard]] bool setArtistFollowed(int64_t artistId, bool follow, std::string* outError = nullptr);
    [[nodiscard]] bool setTrackReposted(int64_t trackId, bool repost, std::string* outError = nullptr);
    [[nodiscard]] std::optional<core::Comment> postTrackComment(
        int64_t trackId,
        std::string_view body,
        int64_t timestampMs,
        std::string* outError = nullptr);
    [[nodiscard]] bool deleteTrackComment(int64_t commentId, std::string* outError = nullptr);
    [[nodiscard]] std::optional<core::Playlist> createPlaylist(
        std::string_view title,
        bool isPublic,
        const std::vector<int64_t>& trackIds = {},
        std::string* outError = nullptr);
    [[nodiscard]] std::optional<core::Playlist> updatePlaylistTracks(
        int64_t playlistId,
        const std::vector<int64_t>& trackIds,
        std::string* outError = nullptr);
    [[nodiscard]] bool deletePlaylist(int64_t playlistId, std::string* outError = nullptr);

    [[nodiscard]] ResolvedStream resolveStream(
        const core::Track& track,
        const std::atomic<bool>* cancelFlag = nullptr,
        bool allowLocalOffline = true);
    [[nodiscard]] core::WaveformData fetchWaveform(
        std::string_view waveformUrl,
        const std::atomic<bool>* cancelFlag = nullptr,
        int targetBars = 120);

    [[nodiscard]] UrlResolveResult resolveUrl(std::string_view inputUrl);
    [[nodiscard]] std::vector<int64_t> fetchPlaylistTrackIds(int64_t playlistId, std::string* outError = nullptr);

    [[nodiscard]] bool downloadTrackToFile(
        const core::Track& track,
        const std::filesystem::path& targetPathNoExt,
        std::filesystem::path& outSavedPath,
        std::string& outFormat,
        std::string& outError);

    void recordPlay(const core::Track& track, std::string_view contextUrn = {});
    void recordMixPlay(const core::Playlist& mix);
    void clearLocalHistory();
    void clearPlayHistory();

    void refreshLikedIds();
    void refreshFollowedIds();
    void refreshFollowedArtistIds();
    void refreshRepostedIds();
    void refreshRepostedTrackIds();
    void refreshOfflineIds();

    void markTrackLikedLocal(int64_t trackId, bool like);
    void markArtistFollowedLocal(int64_t userId, bool followed);
    void markTrackRepostedLocal(int64_t trackId, bool reposted);
    void markTrackOfflineLocal(int64_t trackId, bool offline);

    [[nodiscard]] std::string buildApiWriteUrl(std::string_view path);
    [[nodiscard]] std::string buildLikeUrl(int64_t meUserId, int64_t trackId);
    [[nodiscard]] std::string buildFollowUrl(int64_t targetUserId);
    [[nodiscard]] std::string buildRepostUrl(int64_t trackId);
    [[nodiscard]] std::string buildCreatePlaylistUrl();
    [[nodiscard]] std::string buildPlaylistUrl(int64_t playlistId);
    [[nodiscard]] std::string buildPlaylistUpdateUrl(int64_t playlistId);
    [[nodiscard]] std::string buildPostCommentUrl(int64_t trackId);
    [[nodiscard]] std::string buildDeleteCommentUrl(int64_t commentId);
    void invalidatePlaylistCache(int64_t playlistId, std::string_view urn = {});

    [[nodiscard]] bool httpApiWrite(
        std::string_view method,
        std::string_view url,
        std::string_view jsonBody,
        std::string* outResponseBody = nullptr,
        std::string* outError = nullptr);

    [[nodiscard]] bool isTrackLikedLocal(int64_t trackId) const;
    [[nodiscard]] bool isArtistFollowedLocal(int64_t userId) const;
    [[nodiscard]] bool isTrackRepostedLocal(int64_t trackId) const;
    [[nodiscard]] bool isTrackOfflineLocal(int64_t trackId) const;
    [[nodiscard]] std::vector<int64_t> likedTrackIdsSnapshot() const;
    [[nodiscard]] std::vector<int64_t> repostedTrackIdsSnapshot() const;
    [[nodiscard]] std::vector<int64_t> followedArtistIdsSnapshot() const;

    [[nodiscard]] bool isTrackDisliked(int64_t trackId) const;
    void setTrackDisliked(int64_t trackId, bool disliked);
    void clearDislikedTracks();
    [[nodiscard]] size_t dislikedTracksCount() const;
    [[nodiscard]] std::vector<int64_t> dislikedTrackIdsSnapshot() const;

    [[nodiscard]] bool sendJsonRequest(
        const std::string& method,
        const std::string& url,
        const std::string& body,
        std::string* outBody = nullptr,
        std::string* outError = nullptr);

    [[nodiscard]] std::optional<core::Track> getCachedTrack(int64_t trackId) const;
    [[nodiscard]] std::optional<core::Playlist> getCachedPlaylist(int64_t playlistId, std::string_view urn = {}) const;
    [[nodiscard]] const HttpClient& http() const noexcept { return http_; }
    [[nodiscard]] HttpClient& httpMut() noexcept { return http_; }
    [[nodiscard]] SessionStore& sessionStoreMut() noexcept { return sessionStore_; }

private:
    HttpResponse apiGet(std::string_view pathOrUrl, bool allowClientIdRetry = true, const std::atomic<bool>* cancelFlag = nullptr);
    std::map<std::string, std::string> buildApiHeaders(bool includeAuth = true) const;
    std::string appendClientId(std::string_view url) const;
    std::string buildActionUrl(std::string_view endpointPath);
    std::optional<std::unordered_set<int64_t>> fetchPaginatedIds(std::string_view initialEndpoint);
    void persistSession();
    bool ensureFreshToken();
    bool isRefreshDead();

    std::vector<core::Track> hydrateTrackIds(const std::vector<int64_t>& ids);
    void applyLikedFlags(std::vector<core::Track>& tracks) const;
    void applyLikedFlags(core::Playlist& playlist) const;
    void cacheTracks(const std::vector<core::Track>& tracks);
    void cachePlaylists(const std::vector<core::Playlist>& playlists);
    void cachePlaylist(const core::Playlist& pl);

    core::DiskCache& cache_;
    SessionStore& sessionStore_;
    HttpClient http_;

    mutable std::mutex authMutex_;
    std::string oauthToken_;
    std::string clientId_;
    std::string refreshToken_;
    std::string deadRefreshToken_;
    int64_t tokenExpiresAtSec_ = 0;
    std::string appVersion_;
    std::atomic<int64_t> meUserId_{0};
    std::mutex refreshMutex_;
    std::mutex authCbMutex_;
    std::function<void(const std::string&, const std::string&)> authRefreshedCb_;

    mutable std::mutex likesMutex_;
    std::unordered_set<int64_t> likedTrackIds_;
    std::unordered_set<int64_t> repostedTrackIds_;
    std::unordered_set<int64_t> followedArtistIds_;
    std::unordered_set<int64_t> offlineTrackIds_;
    std::atomic<bool> likedIdsLoaded_{false};
    std::atomic<bool> repostedIdsLoaded_{false};
    std::atomic<bool> followedIdsLoaded_{false};

    mutable std::mutex trackCacheMutex_;
    std::unordered_map<int64_t, core::Track> trackCache_;
    std::unordered_map<std::string, core::Playlist> playlistCache_;
};

}  // namespace our::soundcloud
