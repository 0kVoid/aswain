#pragma once

#include "core/Models.hpp"
#include "core/PlaybackQueue.hpp"

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace our::soundcloud {

struct SessionData {
    std::string oauthToken;
    std::string clientId;
    std::string refreshToken;
};

struct SavedAccountData {
    int64_t userId = 0;
    std::string username;
    std::string avatarUrl;
    std::string permalinkUrl;
    std::string oauthToken;
    std::string clientId;
    std::string refreshToken;
    int64_t lastUsedSec = 0;
};

struct PersistedQueueData {
    std::vector<core::Track> tracks;
    int currentIndex = -1;
    bool shuffle = false;
    core::RepeatMode repeat = core::RepeatMode::Off;
    double positionSec = 0.0;
    std::string contextKind;
    int64_t contextId = 0;
    std::string contextUrn;
    std::string contextTitle;
    std::string contextPermalinkUrl;
};

struct StatTrackEntry {
    core::Track track;
    int64_t playCount = 0;
    int64_t lastPlayedSec = 0;
};

struct StatArtistEntry {
    int64_t artistId = 0;
    std::string artistName;
    std::string avatarUrl;
    int64_t playCount = 0;
    int64_t durationMs = 0;
};

struct StatMixEntry {
    std::string key;
    int64_t id = 0;
    std::string urn;
    std::string title;
    std::string artworkUrl;
    bool isAlbum = false;
    bool isMix = false;
    int64_t playCount = 0;
};

struct PlayStatsSummary {
    int64_t totalPlays = 0;
    int64_t totalDurationMs = 0;
    size_t uniqueTracks = 0;
    size_t uniqueArtists = 0;
    std::vector<StatTrackEntry> topTracks;
    std::vector<StatArtistEntry> topArtists;
    std::vector<StatMixEntry> topMixes;
};

struct OfflineTrackEntry {
    core::Track track;
    std::string localPath;
    std::string format;  // "mp3" or "m4a"
    int64_t sizeBytes = 0;
    int64_t savedAtSec = 0;
};

struct SavedPlaybackState {
    std::vector<core::Track> tracks;
    int currentIndex = -1;
    double positionSec = 0.0;
    bool shuffle = false;
    std::string repeatMode = "off";
    std::string ctxKind;
    int64_t ctxId = 0;
    std::string ctxUrn;
    std::string ctxTitle;
    std::string ctxPermalinkUrl;
};

struct CustomMixEntry {
    std::string id;
    std::string title;
    std::string query;
    std::vector<core::Track> seeds;
    std::vector<core::Track> tracks;
    std::string artworkUrl;
    int64_t createdAtSec = 0;
    bool saved = false;
};

struct CustomMixLibraryData {
    std::vector<CustomMixEntry> savedMixes;
    std::vector<CustomMixEntry> mixHistory;
};

struct TasteProfileSnapshot {
    int64_t updatedAtSec = 0;
    std::vector<int64_t> seedTrackIds;
    std::vector<int64_t> artistIds;
    std::vector<std::string> artistNames;
    std::vector<std::string> genres;
};

class SessionStore {
public:
    SessionStore(
        std::filesystem::path sessionFile,
        std::filesystem::path historyFile,
        std::filesystem::path recentMixesFile = {},
        std::filesystem::path queueFile = {},
        std::filesystem::path statsFile = {},
        std::filesystem::path offlineIndexFile = {},
        std::filesystem::path wavePrefsFile = {},
        std::filesystem::path playbackStateFile = {},
        std::filesystem::path customMixesFile = {},
        std::filesystem::path accountsFile = {});

    [[nodiscard]] SessionData loadSession() const;
    bool saveSession(const SessionData& session) const;
    void clearSession() const;

    [[nodiscard]] std::vector<core::Track> loadLocalHistory() const;
    void recordLocalPlay(const core::Track& track);

    [[nodiscard]] std::vector<core::Playlist> loadLocalMixes() const;
    void recordLocalMix(const core::Playlist& mix);

    void clearLocalHistory() const;

    [[nodiscard]] PersistedQueueData loadQueue() const;
    void saveQueue(const PersistedQueueData& data) const;

    [[nodiscard]] PlayStatsSummary loadStats() const;
    void recordStatPlay(const core::Track& track);
    void recordStatMixPlay(const core::Playlist& mix);
    void clearStats() const;

    [[nodiscard]] std::vector<OfflineTrackEntry> loadOfflineTracks() const;
    [[nodiscard]] std::optional<OfflineTrackEntry> findOfflineTrack(int64_t trackId) const;
    void saveOfflineTrack(const OfflineTrackEntry& entry) const;
    bool removeOfflineTrack(int64_t trackId) const;

    [[nodiscard]] std::vector<int64_t> loadDislikedTrackIds() const;
    void setTrackDisliked(int64_t trackId, bool disliked);
    void clearDislikedTrackIds();

    [[nodiscard]] TasteProfileSnapshot loadTasteProfile() const;
    bool saveTasteProfile(const TasteProfileSnapshot& snapshot) const;
    [[nodiscard]] bool isTasteRefreshDue(int64_t ttlSec = 43200, int64_t nowSec = 0) const;

    [[nodiscard]] SavedPlaybackState loadPlaybackState() const;
    bool savePlaybackState(const SavedPlaybackState& state) const;
    void clearPlaybackState() const;

    [[nodiscard]] CustomMixLibraryData loadCustomMixes() const;
    void recordCustomMixHistory(const CustomMixEntry& entry);
    bool saveCustomMix(const CustomMixEntry& entry);
    bool removeSavedCustomMix(std::string_view id);
    bool removeCustomMixHistoryItem(std::string_view id);
    void clearCustomMixHistory();

    [[nodiscard]] std::vector<SavedAccountData> loadAccounts() const;
    bool upsertAccount(const SavedAccountData& account) const;
    bool removeAccount(int64_t userId) const;

private:
    mutable std::mutex mutex_;
    std::filesystem::path sessionFile_;
    std::filesystem::path historyFile_;
    std::filesystem::path recentMixesFile_;
    std::filesystem::path queueFile_;
    std::filesystem::path statsFile_;
    std::filesystem::path offlineIndexFile_;
    std::filesystem::path wavePrefsFile_;
    std::filesystem::path playbackStateFile_;
    std::filesystem::path customMixesFile_;
    std::filesystem::path accountsFile_;
};

}  // namespace our::soundcloud
