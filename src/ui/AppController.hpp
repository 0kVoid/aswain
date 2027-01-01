#pragma once

#include "audio/AudioEngine.hpp"
#include "core/DiskCache.hpp"
#include "core/PlaybackQueue.hpp"
#include "core/Settings.hpp"
#include "platform/DiscordRpc.hpp"
#include "platform/Hotkeys.hpp"
#include "platform/PlatformPaths.hpp"
#include "soundcloud/RuBypassProxy.hpp"
#include "soundcloud/SessionStore.hpp"
#include "soundcloud/SoundCloudClient.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace our::ui {

struct SmtcTrackInfo {
    std::string title;
    std::string artist;
    std::string artworkUrl;
};

struct PlaybackContext {
    std::string kind;  // "mix", "playlist", "album", "station", ""
    int64_t id = 0;
    std::string urn;
    std::string title;
    std::string permalinkUrl;
};

struct PendingLikeVerification {
    int64_t trackId = 0;
    bool like = true;
    std::string url;
    std::string oauthToken;
};

class AppController {
public:
    using EmitEnvelopeFn = std::function<void(std::string&& envelopeJson)>;
    using OpenAuthFn = std::function<void(std::string_view url)>;
    using ClearCookiesFn = std::function<void()>;
    using OpenExternalFn = std::function<void(std::string_view url)>;
    using MediaKeysToggleFn = std::function<void(bool enabled)>;
    using SmtcTrackFn = std::function<void(const SmtcTrackInfo& info)>;
    using SmtcStateFn = std::function<void(bool playing, bool paused, double posSec, double durSec)>;
    using WindowCmdFn = std::function<void(std::string_view cmd)>;
    using CopyTextFn = std::function<void(std::string_view text)>;
    using CustomHotkeysFn = std::function<void(const platform::CustomHotkeyBindings& bindings)>;
    using UpdateAuthCookiesFn = std::function<void(std::string_view token, std::string_view refreshToken)>;
    using BrowserApiFn = std::function<void(
        const std::string& url,
        const std::string& method,
        const std::string& oauthToken,
        const std::string& body,
        std::function<void(
            int statusCode,
            const std::string& error,
            const std::string& challengeUrl,
            const std::string& responseBody)> done)>;

    AppController();
    ~AppController();

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    void setCallbacks(
        EmitEnvelopeFn emitEnvelope,
        OpenAuthFn openAuth,
        ClearCookiesFn clearCookies,
        OpenExternalFn openExternal,
        MediaKeysToggleFn mediaKeysToggle = {},
        SmtcTrackFn smtcTrack = {},
        SmtcStateFn smtcState = {},
        BrowserApiFn browserApi = {},
        WindowCmdFn windowCmd = {},
        CopyTextFn copyText = {},
        CustomHotkeysFn customHotkeys = {},
        UpdateAuthCookiesFn updateAuthCookies = {});

    void handleWebMessage(std::string_view rawJson);
    void onAuthSuccess(const std::string& oauthToken, const std::string& clientId, const std::string& refreshToken = {});
    void onProfileAuthCookies(const std::string& oauthToken, const std::string& refreshToken);
    void onAuthCancelled();
    void onMediaAction(platform::MediaAction action);
    void onNavAction(std::string_view direction);
    void onWindowMaximizedChanged(bool maximized);
    void onWindowVisibilityChanged(bool visible);
    void onMiniModeChanged(bool miniMode);
    void saveWindowSize(int width, int height);

    [[nodiscard]] std::optional<PendingLikeVerification> peekPendingVerifyLike() const;
    void onVerifyLikeCompleted(int64_t trackId, bool like, int statusCode, const std::string& err);
    void onVerifyLikeCancelled();

    [[nodiscard]] core::AppSettings settings() const;
    [[nodiscard]] const platform::AppPaths& paths() const noexcept { return paths_; }
    [[nodiscard]] soundcloud::RuBypassProxy& bypassProxy() noexcept { return bypassProxy_; }
    [[nodiscard]] std::string currentOAuthToken() const { return scClient_.oauthToken(); }
    [[nodiscard]] std::string currentRefreshToken() const { return scClient_.refreshToken(); }

private:
    void postTask(std::function<void()> task);
    void workerLoop();
    void progressLoop();

    void handleBootstrap();
    void handleDiscover(bool forceRefresh);
    void handleStream(const std::string& nextHref, bool forceRefresh = false);
    void handleLoadWave(
        bool append,
        int64_t seedTrackId,
        bool forceRefresh = false,
        const std::vector<int64_t>& uiExcludeIds = {},
        const std::string& waveMode = "taste");
    void handleStartWave(int64_t seedTrackId, const std::string& waveMode = "taste");
    void maybeRefillWaveQueue();
    void handleLikes(const std::string& nextHref);
    void handleLibrary();
    void handleHistory();
    void handleRecentMixes();
    void handleClearHistory();
    void handlePlaylist(int64_t id, const std::string& urn, const std::string& permalinkUrl = {});
    void handlePlayPlaylist(int64_t id, const std::string& urn, const std::string& permalinkUrl = {});
    void handleArtist(int64_t userId);
    void handleStartStation(int64_t trackId);
    void handleLoadRelated(int64_t trackId);
    void handleLoadTrackExtras(int64_t trackId);
    void handleLoadComments(int64_t trackId, const std::string& nextHref);
    void handleSearch(const std::string& query, const std::string& category, const std::string& nextHref);
    void handleSearchSuggestions(const std::string& query);
    void handleResolveUrl(const std::string& url);
    void handleToggleLike(int64_t trackId, bool like);
    void handleToggleFollow(int64_t artistId, bool follow);
    void handleToggleRepost(int64_t trackId, bool repost);
    void handleDislikeTrack(int64_t trackId, bool disliked);
    void handleClearDisliked();
    void handlePostComment(int64_t trackId, const std::string& body, int64_t timestampMs);
    void handleDeleteComment(int64_t trackId, int64_t commentId);
    void handleCreatePlaylist(const std::string& title, bool isPublic, int64_t initialTrackId);
    void handleModifyPlaylistTrack(int64_t playlistId, int64_t trackId, bool add);
    void handleDeletePlaylist(int64_t playlistId);
    void handleSaveOffline(int64_t trackId);
    void handleRemoveOffline(int64_t trackId);
    void handleLoadOffline();
    void handleExportTrack(int64_t trackId);
    void handleLoadStats();
    void handleClearStats();
    void handleSearchMixCandidates(const std::string& query);
    void handleGenerateCustomMix(
        const std::string& query,
        const std::vector<int64_t>& seedTrackIds,
        const std::string& customTitle,
        bool autoPlay,
        const std::vector<int64_t>& excludeTrackIds = {},
        bool shuffleOrder = false);
    void handleSaveCustomMix(const std::string& id, const std::string& customTitle);
    void handleDeleteSavedCustomMix(const std::string& id);
    void handleDeleteCustomMixHistory(const std::string& id);
    void handleClearCustomMixHistory();
    void handlePlayCustomMix(const std::string& id, size_t startIndex, bool shuffle);
    void emitCustomMixesState();
    void syncTasteAndEmit(bool forceRefresh);
    void emitTasteProfileState(const soundcloud::TasteProfileSnapshot& snap);
    void ensureBackgroundTasteSyncScheduled();
    void handleUpdateSettings(const nlohmann::json& payload);
    void handleSetAudioDsp(const nlohmann::json& payload);
    void handleReportUiContext(const nlohmann::json& payload);
#ifdef SOUNDLINE_ENABLE_DJ_MIX
    void handleDjLoadDeck(int deckIdx, const nlohmann::json& trackObj, int64_t trackId, bool autoPlay);
#endif

    void executeBrowserWrite(
        const std::string& url,
        const std::string& method,
        const std::string& body,
        std::function<void(const std::string& responseBody)> onSuccess,
        std::function<void(int statusCode, const std::string& error)> onError);
    void persistPlaybackState();
    void restorePlaybackState();
    void playCurrentInQueue();
    void playTrackObject(const core::Track& track, bool preferCrossfade = false);
    void persistQueueState();
    void updateExternalIntegrations(const audio::PlaybackProgress& p);
    void pushDiscordPresenceLocked(const std::optional<core::Track>& tr, audio::PlaybackState state, double posSec, double durSec);
    void emitNetworkStatus(const soundcloud::NetworkStatus& st);
    void checkForUpdates(bool manual);
    void downloadUpdate();
    void installUpdate();
    void emitQueueState();
    void emitAuthState();
    void emitAccountsState();
    void restoreSavedAccountIdentity();
    void verifySavedSession();
    void scheduleAuthRetry();
    void syncCurrentAccountToStore(const core::User& user);
    void handleAuthRefreshed(const std::string& oauthToken, const std::string& refreshToken);
    void handleSwitchAccount(int64_t userId);
    void handleAddAccount();
    void handleRemoveAccount(int64_t userId);
    void applyTrackLikedState(int64_t trackId, bool like);
    void applyTrackRepostedState(int64_t trackId, bool repost);
    void applyTrackOfflineState(int64_t trackId, bool offline);
    void emitToast(std::string_view level, std::string_view message, std::string_view actionUrl = {});
    void emit(std::string_view eventName, const nlohmann::json& payload);

    struct LyricsRequest {
        int64_t trackId = 0;
        std::string title;
        std::string artist;
        std::string url;
        double durationSec = 0.0;
    };
    void handleLoadLyrics(const nlohmann::json& payload);
    void handleNudgeLyrics(double seconds);
    void handleRetryLyrics();
    void handleSetLyricsFollow(bool follow);
    void fetchLyrics(LyricsRequest req, std::string key, uint64_t ticket);
    nlohmann::json composeLyricsPayloadLocked(const LyricsRequest& req, const std::string& key) const;

    platform::AppPaths paths_;
    core::SettingsStore settingsStore_;
    core::DiskCache cache_;
    soundcloud::SessionStore sessionStore_;
    soundcloud::RuBypassProxy bypassProxy_;
    soundcloud::SoundCloudClient scClient_;
    core::PlaybackQueue queue_;
    audio::AudioEngine audio_;
    platform::DiscordRpc discord_;

    mutable std::mutex settingsMutex_;
    core::AppSettings settings_;

    mutable std::mutex userMutex_;
    std::optional<core::User> currentUser_;

    mutable std::mutex activeTrackMutex_;
    std::optional<core::Track> activeTrack_;
    PlaybackContext activeContext_;
    std::string uiViewId_ = "discover";
    std::string uiViewDetails_;
    std::string uiViewState_;
    std::string waveMode_ = "taste";
    int64_t sessionStartEpochSec_ = 0;
    audio::PlaybackState lastExtState_ = audio::PlaybackState::Idle;
    int64_t lastExtTrackId_ = 0;
    int64_t pendingRestoreTrackId_ = 0;
    double pendingRestorePosSec_ = 0.0;

    std::atomic<uint64_t> playGeneration_{0};
    std::atomic<bool> streamCancelFlag_{false};
    std::atomic<bool> shuttingDown_{false};
    std::atomic<bool> uiInNowView_{false};
    std::atomic<bool> uiWindowVisible_{true};
#ifdef SOUNDLINE_ENABLE_DJ_MIX
    std::atomic<bool> uiInDjView_{false};
    std::array<std::atomic<uint64_t>, 2> djLoadGen_{0, 0};
#endif
    std::atomic<bool> waveRefillBusy_{false};
    std::atomic<bool> tasteSyncBusy_{false};
    std::atomic<bool> authVerifyBusy_{false};
    std::atomic<bool> profileCookiesChecked_{false};
    std::atomic<bool> bootstrapDone_{false};
    std::atomic<bool> updateCheckStarted_{false};
    std::atomic<bool> updateDownloading_{false};
    std::mutex updateMutex_;
    std::string updateDownloadUrl_;
    std::string updateDownloadVersion_;
    std::atomic<int64_t> updateDownloadSize_{0};
    std::atomic<bool> authRetryPending_{false};
    std::atomic<int64_t> authRetryAtMs_{0};
    std::atomic<int> authRetryAttempt_{0};
    std::atomic<int> consecutiveTrackErrors_{0};
    std::atomic<uint64_t> lastHandledErrorGen_{0};
    std::atomic<int64_t> lastTastePeriodicCheckSec_{0};
    std::mutex playbackTransitionMutex_;

    mutable std::mutex waveMutex_;
    std::unordered_set<int64_t> waveSeenIds_;
    std::deque<int64_t> waveRecentHistory_;

    EmitEnvelopeFn emitEnvelope_;
    OpenAuthFn openAuth_;
    ClearCookiesFn clearCookies_;
    OpenExternalFn openExternal_;
    MediaKeysToggleFn mediaKeysToggle_;
    SmtcTrackFn smtcTrack_;
    SmtcStateFn smtcState_;
    BrowserApiFn browserApi_;
    WindowCmdFn windowCmd_;
    CopyTextFn copyText_;
    CustomHotkeysFn customHotkeys_;
    UpdateAuthCookiesFn updateAuthCookies_;
    std::mutex cbMutex_;

    mutable std::mutex verifyMutex_;
    std::optional<PendingLikeVerification> pendingVerifyLike_;

    mutable std::mutex lyricsMutex_;
    std::optional<LyricsRequest> lyricsRequest_;
    std::string lyricsKey_;
    nlohmann::json lyricsBase_ = nlohmann::json{{"state", "idle"}};
    std::unordered_map<std::string, nlohmann::json> lyricsCache_;
    std::deque<std::string> lyricsCacheOrder_;
    std::unordered_map<std::string, double> lyricsOffsets_;
    uint64_t lyricsGeneration_ = 0;
    bool lyricsFollow_ = true;

    std::mutex taskMutex_;
    std::condition_variable taskCv_;
    std::deque<std::function<void()>> tasks_;
    std::vector<std::thread> workers_;
    std::thread progressThread_;
};

}  // namespace our::ui
